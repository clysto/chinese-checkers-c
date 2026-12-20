// Run the built Worker with Node's WebAssembly implementation, without wx.
const assert = require('node:assert/strict')
const fs = require('node:fs')
const path = require('node:path')
const vm = require('node:vm')
const root = process.argv[2] ? path.resolve(process.argv[2]) : path.join(__dirname, '../build-wechat')
const read = name => fs.readFileSync(path.join(root, name))

// Start the packaged game with a mock screen and replay real Worker snapshots.
function testNewGame(initial, opening, green, human, ai) {
  const labels = new Map()
  const ctx = {
    save() {}, restore() {}, translate() {}, clip() {}, closePath() {},
    createLinearGradient: () => ({ addColorStop() {} }),
    createRadialGradient: () => ({ addColorStop() {} }),
    scale() {}, beginPath() {}, arc() {}, arcTo() {}, moveTo() {}, lineTo() {}, fill() {}, stroke() {},
    fillRect() { labels.clear() },
    fillText(text, x, y) {
      assert(!/[·]|回合|金色落点/.test(text))
      labels.set(text, [x, y])
    }
  }
  const sent = []
  const timers = []
  const sounds = []
  const clips = new Set()
  let active, touch, hide, show, settings
  const wx = {
    createCanvas: () => ({ getContext: () => ctx }),
    createImage: () => ({}),
    getWindowInfo: () => ({ windowWidth: 360, windowHeight: 700, pixelRatio: 2, statusBarHeight: 24 }),
    getMenuButtonBoundingClientRect: () => ({ left: 270, bottom: 64, height: 32 }),
    onWindowResize() {},
    onTouchStart(fn) { touch = fn },
    getStorageSync() { return settings },
    setStorageSync(key, value) { settings = structuredClone(value) },
    onHide(fn) { hide = fn },
    onShow(fn) { show = fn },
    createInnerAudioContext() {
      const clip = {
        paused: true,
        onError(fn) { this.error = fn },
        play() { sounds.push(this.src); this.paused = false },
        pause() { this.paused = true },
        stop() { this.paused = true },
        destroy() { clips.delete(this) }
      }
      clips.add(clip)
      return clip
    },
    createWorker(name) {
      assert.equal(name, 'workers/engine.js')
      assert(!active)
      active = {
        onMessage(fn) { this.deliver = fn },
        postMessage(msg) { sent.push(structuredClone(msg)) },
        terminate() { active = null }
      }
      return active
    }
  }
  const sound = {}, art = {}, mod = {}
  vm.runInNewContext(read('game/board-art.js').toString(), { module: art, wx })
  vm.runInNewContext(read('game/sound.js').toString(), { module: sound, wx })
  vm.runInNewContext(read('game/board.js').toString(), {
    module: mod, wx,
    setTimeout(fn) { timers.push(fn) },
    require(name) {
      if (name === './board-art') return art.exports
      assert.equal(name, './sound')
      return sound.exports
    }
  })
  const launch = () => vm.runInNewContext(read('game/game.js').toString(), {
    wx,
    require(name) {
      assert.equal(name, './board')
      return mod.exports
    }
  })
  launch()
  assert(labels.has('口袋跳棋'))
  const tap = label => {
    assert(labels.has(label), label)
    const [clientX, clientY] = labels.get(label)
    touch({ touches: [{ clientX, clientY }] })
  }
  active.deliver({ ready: true })
  assert.deepEqual(sent.shift(), { type: 'reset', player: 0, seconds: 5, request: 1 })
  active.deliver({ ...initial, request: 1 })
  for (const label of ['新对局', '5 秒', '8 秒', '10 秒', '音效', '音乐']) assert(labels.has(label))
  assert(!labels.has('取消'))
  tap('执红先手')
  assert.deepEqual(settings, { seconds: 5, muted: false, music: true })
  assert.deepEqual(sounds.splice(0), ['sounds/garden.mp3', 'sounds/select.mp3'])
  const music = [...clips].find(clip => clip.loop)
  assert(music.volume > 0 && music.volume < 1)
  assert(![...labels.keys()].some(text => text.includes('秒')))
  const buttons = ['音效', '悔棋', '重开'].map(label => labels.get(label)[0])
  assert(Math.abs((buttons[1] - buttons[0]) - (buttons[2] - buttons[1])) < .01)
  active.deliver({ request: 1, step: true, depth: 0 })
  assert(labels.has('请走红棋'))
  assert.deepEqual(sent.shift(), { type: 'step', request: 1 })
  tap('重开')
  tap('10 秒')
  tap('取消')
  assert.equal(settings.seconds, 5)
  assert.equal(sent.length, 0)
  tap('重开')
  tap('8 秒')
  tap('执绿后手')
  assert.equal(settings.seconds, 8)
  assert.deepEqual(sent.shift(), { type: 'reset', player: 1, seconds: 8, request: 2 })
  active.deliver({ ...opening, request: 2 })
  active.deliver({ request: 2, step: true, depth: 7 })
  assert(labels.has('AI 思考中  第 7 层'))
  assert.deepEqual(sent.shift(), { type: 'step', request: 2 })
  tap('重开')
  tap('挑战')
  tap('执红先手')
  assert.deepEqual(sent.shift(), { type: 'reset', player: 0, seconds: 10, request: 3 })
  active.deliver({ ...initial, request: 3 })
  active.deliver({ ...green, request: 2 })
  active.deliver({ request: 2, step: true, depth: 10 })
  assert.equal(sent.length, 0)
  assert(labels.has('请走红棋'))
  // Replace a worker whose reset has not yet been acknowledged.
  const old = active
  tap('重开')
  tap('执绿后手')
  assert.deepEqual(sent.shift(), { type: 'reset', player: 1, seconds: 10, request: 4 })
  tap('重开')
  tap('执红先手')
  assert.notEqual(active, old)
  active.deliver({ ready: true })
  assert.deepEqual(sent.shift(), { type: 'reset', player: 0, seconds: 10, request: 5 })
  active.deliver({ ...initial, request: 5 })
  old.deliver({ ...green, request: 4 })
  assert(labels.has('请走红棋'))
  assert(sounds.every(src => src === 'sounds/select.mp3'))
  sounds.length = 0
  // On the 360 x 700 screen, tap the red piece on 53 and its target 44.
  touch({ touches: [{ clientX: 230, clientY: 519 }] })
  touch({ touches: [{ clientX: 246, clientY: 491 }] })
  assert.deepEqual(sent.shift(), { type: 'play', src: 53, dst: 44, request: 6 })
  active.deliver({ ...human, request: 6 })
  active.deliver({ ...ai, request: 6 })
  active.deliver({ ...ai, request: 6 })
  tap('悔棋')
  assert.deepEqual(sent.shift(), { type: 'undo', request: 7 })
  active.deliver({ ...initial, request: 7 })
  assert.deepEqual(sounds.splice(0), ['sounds/select.mp3', 'sounds/move.mp3',
    'sounds/reply.mp3', 'sounds/undo.mp3'])
  for (const status of [2, 3, 4]) {
    const firstAt = status === 4 ? 0 : 5
    active.deliver({ ...initial, ply: 9, firstAt, request: 7 })
    const result = { ...human, status, ply: 10, firstAt, request: 7 }
    active.deliver(result)
    assert(labels.has(['你领先电脑 5 步', '你落后电脑 5 步', '和棋'][status - 2]))
    tap('查看棋盘')
    active.deliver(result)
    assert(labels.has('重开'))
    active.deliver({ ...initial, request: 7 })
  }
  assert.deepEqual(sounds.splice(0), ['sounds/win.mp3', 'sounds/loss.mp3', 'sounds/draw.mp3'])
  tap('音效')
  assert.deepEqual([...clips], [music])
  assert(!music.paused)
  tap('重开')
  tap('标准')
  tap('取消')
  assert.deepEqual(settings, { seconds: 10, muted: true, music: true })
  assert.equal(sounds.length, 0)
  tap('音效')
  assert.deepEqual(sounds.splice(0), ['sounds/select.mp3'])
  hide()
  assert.deepEqual([...clips], [music])
  assert(music.paused)
  active.deliver({ ...human, request: 7 })
  assert.equal(sounds.length, 0)
  show()
  show()
  assert(!music.paused)
  assert.deepEqual(sounds.splice(0), ['sounds/garden.mp3'])
  // The music note in the status row is independent from the effects button.
  touch({ touches: [{ clientX: 320, clientY: 96 }] })
  assert(!clips.has(music))
  assert.deepEqual(settings, { seconds: 10, muted: false, music: false })
  active.deliver({ ...ai, request: 7 })
  assert.deepEqual(sounds, ['sounds/reply.mp3'])
  for (const clip of clips) clip.error()
  assert.equal(clips.size, 0)
  tap('音效')
  active.terminate()

  // On the next launch both preferences apply before the first touch.
  launch()
  active.deliver({ ready: true })
  assert.deepEqual(sent.shift(), { type: 'reset', player: 0, seconds: 10, request: 1 })
  active.deliver({ ...initial, request: 1 })
  tap('音乐')
  assert.equal(clips.size, 1)
  tap('音乐')
  assert.equal(clips.size, 0)
  tap('进阶')
  tap('执绿后手')
  assert.deepEqual(sent.shift(), { type: 'reset', player: 1, seconds: 8, request: 2 })
  assert.equal(clips.size, 0)
  active.deliver({ ...green, request: 2 })
  tap('重开')
  tap('让3先')
  assert(labels.has('你先连走 4 步'))
  tap('执绿')
  assert.deepEqual(sent.shift(), { type: 'reset', player: 1, seconds: 8, handicap: 3, request: 3 })
  active.deliver({ ...green, ply: 0, openingTurns: 4, request: 3 })
  assert(labels.has('开局连走  剩 4 步'))
  const finishing = { ...initial, player: 1, firstAt: 87, ply: 87, request: 3 }
  active.deliver(finishing)
  assert(labels.has('你先到，电脑收官中'))
  timers.shift()()
  assert.deepEqual(sent.shift(), { type: 'finish', request: 3 })
  active.deliver({ ...finishing, ply: 88 })
  assert(labels.has('电脑已补走 1 步'))
  tap('悔棋')
  assert.deepEqual(sent.shift(), { type: 'undo', request: 4 })
  timers.shift()()
  assert.equal(sent.length, 0)
  active.deliver({ ...finishing, request: 4 })
  tap('重开')
  tap('不让')
  tap('执红先手')
  assert.deepEqual(sent.shift(), { type: 'reset', player: 0, seconds: 8, request: 5 })
  timers.shift()()
  assert.equal(sent.length, 0)
  active.terminate()
}

async function test() {
  assert.equal(JSON.parse(read('game/project.config.json')).compileType, 'game')
  assert.equal(JSON.parse(read('game/game.json')).workers, 'workers')
  assert.deepEqual(read('game/icon.png'), fs.readFileSync(path.join(__dirname, 'branding/icon-144.png')))
  for (const name of ['select', 'move', 'reply', 'undo', 'win', 'loss', 'draw', 'garden']) {
    const asset = 'sounds/' + name + '.mp3'
    assert.deepEqual(read('game/' + asset), fs.readFileSync(path.join(__dirname, asset)))
  }
  let receive, engine, ready
  let request = 0
  let clockOffset = 0
  let simulated
  const handle = message => receive({ ...message, request: ++request })
  const step = id => receive({ type: 'step', request: id })
  const loaded = new Promise(resolve => { ready = resolve })
  const messages = []
  const worker = {
    onMessage(fn) { receive = fn },
    postMessage(data) {
      const { request: id, ...payload } = structuredClone(data)
      if (!data.ready && !data.error) assert.equal(id, request)
      messages.push(payload)
      ready()
    }
  }
  const WXWebAssembly = {
    async instantiate(name, imports) {
      const now = imports.env.now_ms
      imports.env.now_ms = () => simulated === undefined ? now() + clockOffset : simulated++
      const result = await WebAssembly.instantiate(read('game/' + name), imports)
      engine = result.instance.exports
      return result
    }
  }
  vm.runInNewContext(read('game/workers/engine.js').toString(), { WXWebAssembly, worker })
  await loaded
  assert.deepEqual(messages.shift(), { ready: true })
  handle({ type: 'reset', player: 0 })
  const initial = messages.shift()
  assert.ifError(initial.error)
  assert.equal(initial.player, 0)
  assert.equal(initial.pieces.filter(p => p === 1).length, 10)
  assert.equal(initial.pieces.filter(p => p === 2).length, 10)
  assert(initial.targets[53].includes(44))
  assert.equal(engine.play(53 + 256, 44), -1)
  assert.equal(engine.play(27, 36), -1)
  assert.equal(engine.reply(0), -1)

  handle({ type: 'play', src: 53, dst: 44 })
  const [human, ai] = messages.splice(0)
  assert.equal(human.status, 1)
  assert.equal(human.pieces[44], 1)
  assert.equal(ai.status, 0)
  assert.equal(ai.ply, 2)
  assert.equal(human.pieces[Math.floor(ai.last / 81)], 2)
  assert.equal(ai.pieces[ai.last % 81], 2)
  handle({ type: 'undo' })
  assert.deepEqual(messages.shift(), initial)
  handle({ type: 'play', src: 53, dst: 44 })
  assert.deepEqual(messages.splice(0), [human, ai]) // undo retains the game seed
  handle({ type: 'undo' })
  assert.deepEqual(messages.shift(), initial)

  for (let i = 0; i < 2; i++) {
    for (const [src, dst] of [[53, 44], [27, 36], [44, 53], [36, 27]]) {
      assert(engine.play(src, dst) > 0)
    }
  }
  assert.equal(engine.status(), 4)
  assert.equal(engine.play(53, 44), -1)
  handle({ type: 'reset', player: 1 })
  const [opening, green] = messages.splice(0)
  assert.equal(opening.player, 1)
  assert.equal(opening.status, 0)
  assert.deepEqual(opening.targets, {})
  assert.equal(green.ply, 1)
  assert.equal(green.status, 1)
  assert.equal(green.pieces[green.last % 81], 1)
  assert(green.targets[27].includes(36))
  assert(!green.targets[80])
  testNewGame(initial, opening, green, human, ai)
  assert.equal(engine.reply(1), -1)
  handle({ type: 'undo' })
  assert.deepEqual(messages.shift(), green)
  handle({ type: 'play', src: 27, dst: 36 })
  const [greenMove, redReply] = messages.splice(0)
  assert.equal(greenMove.pieces[36], 2)
  assert.equal(redReply.status, 1)
  assert.equal(redReply.ply, 3)
  assert.equal(redReply.pieces[redReply.last % 81], 1)
  handle({ type: 'undo' })
  assert.deepEqual(messages.shift(), green)
  handle({ type: 'reset', player: 0 })
  assert.deepEqual(messages.shift(), initial)
  // Repeat a position once so even an expanded opening book must defer to
  // live search. The third occurrence would instead end the game.
  function prepareSearch() {
    handle({ type: 'play', src: 53, dst: 52 })
    const [move, reply] = messages.splice(0)
    assert.equal(move.ply, 1)
    assert.equal(reply.ply, 2)
    for (const [src, dst] of [[77, 76], [11, 20], [76, 77], [20, 11]]) {
      assert(engine.play(src, dst) > 0)
    }
    return { ...reply, ply: 6, last: 20 * 81 + 11 }
  }
  const beforeRetreat = prepareSearch()
  handle({ type: 'play', src: 52, dst: 53 })
  const [thinking, first] = messages.splice(0)
  assert.equal(thinking.status, 1)
  assert(first.step && first.depth > 0)
  const stale = request
  handle({ type: 'undo' })
  assert.deepEqual(messages.shift(), beforeRetreat)
  assert.deepEqual(messages.shift(), { step: true, depth: 0 })
  step(stale)
  assert.equal(messages.length, 0)
  handle({ type: 'play', src: 52, dst: 53 })
  assert.deepEqual(messages.shift(), thinking)
  let previous = 0
  let updates = 0
  while (messages[0].step) {
    const progress = messages.shift()
    assert(progress.depth >= previous && progress.depth > 0)
    if (progress.depth > previous) updates++
    previous = progress.depth
    step(request)
  }
  assert(updates > 1)
  const answer = messages.shift()
  assert.equal(answer.ply, 8)
  assert.equal(answer.status, 0)
  assert.deepEqual(messages.shift(), { step: true, depth: 0 })
  handle({ type: 'reset', player: 0 })
  assert.deepEqual(messages.shift(), initial)

  // A completed prediction remains private until its exact move is played.
  // Advance the emulated clock so we can exercise the ponder deadline.
  engine.reset(0)
  for (let i = 0; i < 9; ++i) {
    const humanSide = 1 - engine.status()
    assert.equal(engine.begin_search(humanSide), 1)
    assert.equal(engine.search_step(10), -1)
    assert.equal(engine.reply(humanSide), i + 1)
  }
  assert.equal(engine.begin_search(1), 1)
  assert.equal(engine.search_step(100), 0)
  clockOffset += 16000
  assert.equal(engine.search_step(100), -1)
  assert.equal(engine.reply(1), -1)
  assert.equal(engine.play(27, 29), 10)
  assert.equal(engine.begin_search(1), 1)
  assert.equal(engine.search_step(100), -1)
  assert.equal(engine.reply(1), 11)

  // The WASM book must offer both replies to every first move, even the
  // less common ones. None of these lookups should start a timed search.
  let openings = 0
  for (const [src, targets] of Object.entries(initial.targets)) {
    for (const dst of targets) {
      openings++
      const replies = new Set()
      for (let seed = 1; seed <= 128; ++seed) {
        engine.reset(seed)
        assert.equal(engine.play(Number(src), dst), 1)
        assert.equal(engine.begin_search(0), 1)
        assert.equal(engine.search_step(10), -1)
        assert.equal(engine.reply(0), 2)
        replies.add(engine.last_move())
      }
      assert.equal(replies.size, 2)
    }
  }
  assert.equal(openings, 14)

  // These second-move retreats used to fall outside the seed book. Require
  // immediate replies through the third human move, without a search slice.
  for (const player of [0, 1]) {
    engine.reset(0, 5, player, 0)
    let ply = 0
    function bookReply() {
      assert.equal(engine.begin_search(player), 1)
      assert.equal(engine.reply(player), ++ply)
    }
    if (player === 1) bookReply()
    const choices = player === 0
      ? [[53, 52], [52, 53], [77, 76]]
      : [[3, 12], [12, 3], [27, 28]]
    for (const [src, dst] of choices) {
      assert.equal(engine.play(src, dst), ++ply)
      bookReply()
    }
  }

  // Run one slice just before and one just after each foreground deadline.
  // An unsupported level must use the same fallback as a missing setting.
  for (const [seconds, limit] of [[5, 5000], [8, 8000], [10, 10000], [7, 5000]]) {
    simulated = 0
    handle({ type: 'reset', player: 0, seconds })
    assert.deepEqual(messages.shift(), initial)
    prepareSearch()
    const start = simulated
    handle({ type: 'play', src: 52, dst: 53 })
    assert.equal(messages.shift().ply, 7)
    assert(messages.shift().step)
    simulated = start + limit - 250
    step(request)
    assert(messages.shift().step)
    simulated = start + limit + 10
    step(request)
    assert.equal(messages.shift().ply, 8)
    messages.length = 0
  }
  for (const player of [0, 1]) {
    for (const handicap of [1, 2, 3]) {
      handle({ type: 'reset', player, handicap })
      const start = messages.shift()
      assert.equal(start.status, player)
      assert.equal(start.openingTurns, handicap + 1)
      assert.equal(start.ply, 0)
      assert.equal(messages.length, 0)
      const playOpening = i => {
        const p = 53 + i * 8
        const src = player ? 80 - p : p
        handle({ type: 'play', src, dst: src + (player ? 1 : -1) })
        const [board, job] = messages.splice(0)
        assert.equal(board.ply, i + 1)
        assert.equal(board.openingTurns, handicap - i)
        assert.equal(board.status, i < handicap ? player : 1 - player)
        if (i === handicap) assert(job.step && job.depth > 0)
        else if (board.openingTurns > 1) assert.equal(job, undefined)
      }
      playOpening(0)
      handle({ type: 'undo' })
      assert.deepEqual(messages.shift(), start)
      for (let i = 0; i <= handicap; ++i) playOpening(i)
      handle({ type: 'undo' })
      const [back] = messages.splice(0)
      assert.equal(back.openingTurns, 1)
      assert.equal(back.status, player)
      assert.equal(back.ply, handicap)
    }
  }

  // Replay the same legal game from both seats. Red finishes at ply 87,
  // green has five moves left, including jumps that count as one move.
  const line = [
    [53,52], [3,12], [71,51], [1,21], [78,42], [18,22], [61,41], [11,31], [77,59],
    [12,50], [80,58], [0,20], [59,67], [9,29], [79,57], [20,38], [62,61], [2,11],
    [70,48], [27,28], [57,39], [10,32], [67,47], [21,23], [61,57], [19,37], [69,61],
    [22,40], [61,43], [28,30], [52,34], [50,59], [34,50], [31,67], [51,31], [59,60],
    [43,34], [11,12], [34,33], [12,21], [42,20], [38,42], [48,28], [32,52], [58,36],
    [40,76], [57,48], [30,32], [28,19], [76,77], [48,10], [42,78], [33,49], [37,38],
    [39,37], [21,30], [50,12], [30,50], [49,40], [77,79], [41,39], [23,61], [40,22],
    [38,40], [20,2], [32,41], [39,1], [40,76], [36,18], [41,59], [31,9], [50,68],
    [22,13], [29,30], [47,38], [30,31], [18,27], [31,40], [38,0], [40,49], [13,11],
    [52,70], [37,36], [67,71], [36,18], [60,80], [12,3], [76,58], [49,53], [58,62],
    [59,77], [68,69]
  ]
  for (const player of [0, 1]) {
    handle({ type: 'reset', player })
    messages.length = 0
    engine.reset(0, 5, player, 0) // Discard the random book move for green.
    for (let i = 0; i < 86 + player; i++) assert.equal(engine.play(...line[i]), i + 1)
    if (!player) {
      handle({ type: 'play', src: 12, dst: 3 })
      const first = messages.shift()
      assert.equal(first.firstAt, 87)
      assert.equal(first.status, 1)
      receive({ type: 'finish', request: request - 1 })
      assert.equal(messages.length, 0)
    } else {
      assert.equal(engine.finish_move(player), -1)
    }
    for (let i = 87; i < line.length; ++i) {
      const [src, dst] = line[i]
      if (player) handle({ type: 'play', src, dst })
      else receive({ type: 'finish', request })
      const board = messages.shift()
      assert.equal(board.firstAt, 87)
      assert.equal(board.ply, i + 1)
      assert.equal(board.status, i === line.length - 1 ? 2 : 1)
      assert.equal(messages.length, 0)
    }
    assert.equal(engine.finish_move(player), -1)
    handle({ type: 'undo' })
    const [undo] = messages.splice(0)
    assert.equal(undo.ply, player ? 91 : 86)
    assert.equal(undo.firstAt, player ? 87 : 0)
    assert.equal(undo.status, player)
    if (player) assert(undo.targets[68].includes(69))
    else assert(undo.targets[12].includes(3))
  }
  console.log('Handicap, finish and undo OK')
  console.log('Foreground depth updates', updates, 'last depth', previous)
  console.log('Worker OK, WASM bytes', read('game/checkers.wasm').length,
    'linear memory bytes', engine.memory.buffer.byteLength)
}

test().catch(error => {
  console.error(error)
  process.exitCode = 1
})
