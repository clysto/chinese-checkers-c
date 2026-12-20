// Run the built Worker with Node's WebAssembly implementation, without wx.
const assert = require('node:assert/strict')
const fs = require('node:fs')
const path = require('node:path')
const vm = require('node:vm')
const root = process.argv[2] ? path.resolve(process.argv[2]) : path.join(__dirname, '../build-wechat')
const read = name => fs.readFileSync(path.join(root, name))

// Start the packaged game with a mock screen and replay real Worker snapshots.
function testNewGame(initial, opening, green, human, ai, practice, animated, cache, platform) {
  const labels = new Map()
  let time = 0, frame = null
  const clock = animated ? {
    Date: { now: () => time },
    requestAnimationFrame(fn) {
      assert.equal(frame, null, 'only one frame may be pending')
      frame = fn
      return 1
    }
  } : {}
  function advance(ms) {
    time += ms
    if (!frame) return
    const fn = frame
    frame = null
    fn()
  }
  function settle() {
    advance(40)
    advance(120) // A delayed Worker reset can start the page transition here.
    advance(220)
    assert.equal(frame, null, 'a still board should stop requesting frames')
  }
  let lastMoveRings = 0, pageShifts = 0
  let resize, surfaceWrites = 0, backdrops = 0, readbacks = 0
  let pixelWidth, pixelHeight, pixelRatio = 3, headerIcon
  const shadows = []
  const ctx = {
    save() {}, restore() {}, clip() {}, closePath() {},
    translate(x, y) { if (x === 0 && y > 0 && y <= 10) pageShifts++ },
    createLinearGradient: () => ({ addColorStop() {} }),
    createRadialGradient: () => ({ addColorStop() {} }),
    drawImage(image, sx, sy, sw, sh, x, y, w, h) {
      if (sx === 0 && sy > 0 && sw === 360 && sh === 700) pageShifts++
      if (image.name === 'icon.png') headerIcon = [sx, sy, sw, sh]
      if (image.name === 'home.png' && sx >= 324) shadows.push([sx, sy, sw, sh, w, h])
    },
    scale() {}, beginPath() {}, arc() {}, arcTo() {}, moveTo() {}, lineTo() {}, fill() {},
    stroke() { if (this.strokeStyle === '#db7920') lastMoveRings++ },
    rect() {},
    fillRect(x, y) {
      if (!x && !y) {
        labels.clear()
        headerIcon = null
        shadows.length = 0
        lastMoveRings = 0
      }
    },
    measureText(text) { return { width: text.length * 13 } },
    fillText(text, x, y) {
      assert(!/[·]|回合|金色落点/.test(text))
      labels.set(text, [x, y, this.font])
    }
  }
  const sent = []
  const timers = []
  const sounds = []
  const clips = new Set()
  let active, start, move, end, cancel, show, settings
  const hideHandlers = []
  const hide = () => hideHandlers.forEach(fn => fn())
  function touch({ touches }) {
    start({ touches })
    advance(50)
    end({ changedTouches: touches })
    settle()
  }
  const storage = new Map()
  const wx = {
    createCanvas: () => ({
      getContext: () => ctx,
      set width(value) { pixelWidth = value; surfaceWrites++ },
      set height(value) { pixelHeight = value; surfaceWrites++ }
    }),
    createImage: () => ({
      set src(name) {
        this.name = name
        this.width = name === 'home.png' ? 768 : 144
        this.onload()
      }
    }),
    getDeviceInfo: platform && (() => ({ platform })),
    getWindowInfo: () => ({ windowWidth: 360, windowHeight: 700, pixelRatio, statusBarHeight: 24 }),
    getMenuButtonBoundingClientRect: () => ({ left: 270, bottom: 64, height: 32 }),
    onWindowResize(fn) { resize = fn },
    onTouchStart(fn) { start = fn },
    onTouchMove(fn) { move = fn },
    onTouchEnd(fn) { end = fn },
    onTouchCancel(fn) { cancel = fn },
    getStorageSync(key) { return storage.get(key) },
    setStorageSync(key, value) {
      storage.set(key, structuredClone(value))
      if (key === 'pocketCheckers.settings') settings = storage.get(key)
    },
    onHide(fn) { hideHandlers.push(fn) },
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
        onMessage(fn) { this.deliver = msg => { fn(msg); settle() } },
        postMessage(msg) { sent.push(structuredClone(msg)) },
        terminate() { active = null }
      }
      return active
    }
  }
  if (cache) wx.createOffscreenCanvas = ({ width, height }) => {
    const target = {
      ...ctx,
      fillText() {},
      fillRect() { backdrops++ },
      drawImage(source) {
        if (source.getContext?.('2d') === ctx) readbacks++
        if (cache === 'fail') throw new Error('offscreen composition unavailable')
      }
    }
    return { width, height, getContext: () => target }
  }
  const sound = {}, art = {}, motion = {}, mod = {}
  vm.runInNewContext(read('game/motion.js').toString(), { module: motion, wx, ...clock })
  vm.runInNewContext(read('game/board-art.js').toString(), { module: art, wx })
  vm.runInNewContext(read('game/sound.js').toString(), { module: sound, wx })
  vm.runInNewContext(read('game/board.js').toString(), {
    module: mod, wx,
    setTimeout(fn, ms) { timers.push(Object.assign(fn, { delay: ms })) },
    require(name) {
      if (name === './board-art') return art.exports
      if (name === './motion') return motion.exports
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
  const shadow = [324, 744, 432, 144, 360, 120]
  assert.deepEqual(shadows, [shadow, shadow], 'both buttons use the baked shadow with or without offscreen support')
  assert.deepEqual([pixelWidth, pixelHeight], [1080, 2100])
  resize()
  assert.equal(surfaceWrites, 2, 'a duplicate resize must not clear the screen')
  pixelRatio = 2
  resize()
  assert.deepEqual([pixelWidth, pixelHeight], [720, 1400])
  pixelRatio = 3
  resize()
  assert.deepEqual([pixelWidth, pixelHeight], [1080, 2100])
  const tap = (label, click = true) => {
    assert(labels.has(label), label)
    const before = sounds.length
    const [clientX, clientY] = labels.get(label)
    touch({ touches: [{ clientX, clientY }] })
    const clicks = sounds.slice(before).filter(src => src === 'sounds/select.mp3')
    assert.equal(clicks.length, click && !settings?.muted ? 1 : 0, 'click sound for ' + label)
  }
  active.deliver({ ready: true })
  assert.deepEqual(sent.shift(), { type: 'reset', player: 0, seconds: 5, request: 1 })
  active.deliver({ ...initial, request: 1 })
  assert(labels.has('收官练习') && !labels.has('新对局'))
  const [clientX, clientY] = labels.get('人机对局')
  const touches = [{ clientX, clientY }]
  start({ touches })
  if (animated) assert(frame)
  assert(!labels.has('新对局'))
  move({ touches: [{ clientX: 0, clientY: 0 }] })
  end({ changedTouches: touches })
  start({ touches })
  cancel()
  end({ changedTouches: touches })
  settle()
  assert(!labels.has('新对局'))
  assert.equal(sounds.length, 0, 'dragging away or cancelling must be silent')
  start({ touches })
  end({ changedTouches: touches })
  if (animated) {
    // A second tap during the modal entrance must not start a match.
    const [x, y] = labels.get('执红先手')
    const second = [{ clientX: x, clientY: y }]
    start({ touches: second })
    end({ changedTouches: second })
    assert.equal(settings, undefined)
  }
  settle()
  for (const label of ['新对局', '5 秒', '8 秒', '10 秒', '音效', '音乐', '电脑让先']) assert(labels.has(label))
  assert.deepEqual(sounds.splice(0), ['sounds/select.mp3'])
  if (cache) assert.equal(backdrops, 1, 'reuse the background or fall back once')
  const starts = () => [...labels.keys()].filter(s => /^(不让|让\d先)$/.test(s))
  assert.deepEqual(starts(), [])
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
  const homePosition = labels.get('主页')
  const matchIcon = headerIcon, matchTitle = labels.get('口袋跳棋')
  assert(matchIcon && matchTitle)
  assert.deepEqual(sent.shift(), { type: 'step', request: 1 })
  tap('重开')
  tap('10 秒')
  tap('电脑让先')
  tap('让2先')
  const beforeClose = backdrops
  tap('取消')
  if (cache === 'ok') assert.equal(backdrops - beforeClose, 1, 'reuse the scene throughout dismissal')
  assert.equal(settings.seconds, 5)
  assert.equal(sent.length, 0)
  tap('重开')
  assert.deepEqual(starts(), [])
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
  assert.equal(lastMoveRings, 2)
  active.deliver({ ...ai, request: 6 })
  active.deliver({ ...ai, request: 6 })
  tap('悔棋', false) // The accepted undo has its own sound.
  assert.deepEqual(sent.shift(), { type: 'undo', request: 7 })
  active.deliver({ ...initial, request: 7 })
  assert.deepEqual(sounds.splice(0), ['sounds/select.mp3', 'sounds/move.mp3',
    'sounds/reply.mp3', 'sounds/undo.mp3'])
  for (const [status, firstAt, gap, label] of [
    [2, 5, 4, '你领先电脑 4 步'], [3, 6, 4, '你落后电脑 4 步'],
    [4, 0, 0, '相同局面出现三次'], [4, 9, 0, '双方同轮到达']
  ]) {
    active.deliver({ ...initial, ply: 9, firstAt, request: 7 })
    const result = { ...human, status, ply: 10, firstAt, gap, request: 7 }
    active.deliver(result)
    assert(labels.has(label))
    if (status === 4 && firstAt) {
      tap('再来一局')
      tap('取消')
    }
    tap('查看棋盘')
    if (status === 4 && firstAt) assert(labels.has('双方同轮到达，和棋'))
    active.deliver(result)
    assert(labels.has('重开'))
    active.deliver({ ...initial, request: 7 })
  }
  assert.deepEqual(sounds.splice(0).filter(src => src !== 'sounds/select.mp3'),
    ['sounds/win.mp3', 'sounds/loss.mp3', 'sounds/draw.mp3', 'sounds/draw.mp3'])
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
  assert.deepEqual(sounds.splice(0), ['sounds/select.mp3'])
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
  tap('人机对局')
  tap('音乐')
  assert.equal(clips.size, 1)
  tap('音乐')
  assert.equal(clips.size, 0)
  tap('进阶')
  tap('执绿后手')
  assert.deepEqual(sent.shift(), { type: 'reset', player: 1, seconds: 8, request: 2 })
  assert.equal(clips.size, 0)
  active.deliver({ ...green, request: 2 })
  const lastGreen = { ...green, firstAt: 87, ply: 87, gap: 0, request: 2 }
  active.deliver(lastGreen)
  assert(labels.has('请走绿棋'))
  assert(!labels.has('电脑先到，请继续走棋'))
  active.deliver({ ...lastGreen, ply: 88 })
  assert(labels.has('电脑先到，请继续走棋'))
  active.deliver(lastGreen)
  assert(labels.has('请走绿棋'))
  active.deliver({ ...lastGreen, ply: 88, status: 4 })
  assert(labels.has('和棋') && labels.has('双方同轮到达'))
  assert(!labels.has('电脑先到，请继续走棋'))
  tap('查看棋盘')
  tap('重开')
  const toggle = { clientX: 301, clientY: labels.get('电脑让先')[1] }
  touch({ touches: [toggle] })
  assert.deepEqual(starts(), ['让1先', '让2先', '让3先'])
  assert(labels.has('你先连走 2 步'))
  assert(!labels.has('执绿后手'))
  tap('让2先')
  assert(labels.has('你先连走 3 步'))
  tap('让3先')
  assert(labels.has('你先连走 4 步'))
  assert(!labels.has('执绿') && !labels.has('执绿后手'))
  touch({ touches: [toggle] })
  assert.deepEqual(starts(), [])
  assert(labels.has('执红先手') && labels.has('执绿后手'))
  tap('电脑让先')
  assert(labels.has('你先连走 4 步'))
  tap('执红开始')
  assert.deepEqual(sent.shift(), { type: 'reset', player: 0, seconds: 8, handicap: 3, request: 3 })
  active.deliver({ ...initial, ply: 0, openingTurns: 4, request: 3 })
  assert(labels.has('开局连走  剩 4 步'))
  const finishing = { ...initial, status: 1, firstAt: 88, ply: 88, gap: 0, request: 3 }
  active.deliver(finishing)
  assert(labels.has('AI 思考中…'))
  assert(!labels.has('你先到，电脑收官中'))
  timers.shift()()
  assert.deepEqual(sent.shift(), { type: 'finish', request: 3 })
  active.deliver({ ...finishing, ply: 89 })
  assert(labels.has('你先到，电脑收官中'))
  timers.shift()()
  assert.deepEqual(sent.shift(), { type: 'finish', request: 3 })
  active.deliver({ ...finishing, ply: 90, gap: 1 })
  assert(labels.has('电脑已补走 1 步'))
  tap('悔棋', false)
  assert.deepEqual(sent.shift(), { type: 'undo', request: 4 })
  timers.shift()()
  assert.equal(sent.length, 0)
  active.deliver({ ...finishing, request: 4 })
  tap('重开')
  assert(labels.has('你先连走 4 步'))
  tap('电脑让先')
  tap('执红先手')
  assert.deepEqual(sent.shift(), { type: 'reset', player: 0, seconds: 8, request: 5 })
  timers.shift()()
  assert.equal(sent.length, 0)
  active.deliver({ ...initial, request: 5 })
  tap('主页')
  assert.equal(sent.shift().type, 'reset')
  active.deliver({ ...initial, request: 6 })
  const [entryX, entryY] = labels.get('收官练习')
  tap('收官练习')
  for (const label of ['简单', '普通', '困难']) assert(labels.has(label))
  assert(![...labels.keys()].some(s => /\d\s*步/.test(s)))
  if (animated) {
    const [x, y] = labels.get('取消')
    const dismiss = [{ clientX: x, clientY: y }]
    start({ touches: dismiss })
    end({ changedTouches: dismiss })
    advance(90)
    assert(frame, 'dismissal is still animating')
    // Press and drag away during the closing frames. The home controls
    // must receive the gesture instead of firing immediately on touch down.
    start({ touches: [{ clientX: entryX, clientY: entryY }] })
    move({ touches: [{ clientX: 0, clientY: 0 }] })
    end({ changedTouches: [{ clientX: 0, clientY: 0 }] })
    settle()
    assert(labels.has('人机对局') && !labels.has('取消'))
  } else tap('取消')
  assert.equal(sent.length, 0)
  tap('收官练习')
  const beforePractice = pageShifts
  tap('困难')
  assert.deepEqual(sent.shift(), { type: 'puzzle', goal: 6, seed: null, request: 7 })
  active.deliver({ ...practice.start, request: 7 })
  if (animated) assert(pageShifts > beforePractice, 'entering practice still transitions')
  const hasSteps = n => labels.has('已走') && labels.has(String(n)) && labels.has('步')
  assert.deepEqual([...labels.keys()], ['主页', '口袋跳棋', '困难', '已走', '0', '步', '重做'])
  assert.deepEqual(labels.get('主页'), homePosition)
  assert.deepEqual(headerIcon, matchIcon)
  assert.deepEqual(labels.get('口袋跳棋'), matchTitle)
  const [, rowY, digitFont] = labels.get('0')
  assert.equal(labels.get('困难')[1], rowY)
  assert.match(digitFont, /^bold 22px /)
  for (const word of ['已走', '步']) {
    assert.equal(labels.get(word)[1], rowY)
    assert.match(labels.get(word)[2], /^17px /)
  }
  function checkStepPosition(count) {
    const [digitX, y, font] = labels.get(count)
    assert.equal(y, rowY)
    assert.equal(font, digitFont)
    const prefixEnd = labels.get('已走')[0]
    const suffixStart = labels.get('步')[0]
    const gap = digitX - prefixEnd
    assert(gap > 0)
    assert.equal(suffixStart, digitX + ctx.measureText(count).width + gap)
    const left = prefixEnd - ctx.measureText('已走').width
    const right = suffixStart + ctx.measureText('步').width
    assert.equal((left + right) / 2, 360 / 2, 'center the whole counter on the board')
  }
  checkStepPosition('0')
  assert(![...labels.keys()].some(s => /步收官|将十颗|走错/.test(s)))
  assert(!labels.has('下一题') && !labels.has('悔棋') && !labels.has('AI 难度'))
  assert.equal(storage.get('pocketCheckers.solo6'), practice.start.puzzleSeed)
  active.deliver({ ...practice.detour, request: 7 })
  assert(hasSteps(1) && !labels.has('下一题'))
  assert(![...labels.keys()].some(s => /走错|多走/.test(s)))
  assert.equal(lastMoveRings, 0)
  const note = { clientX: 320, clientY: rowY }
  touch({ touches: [note] })
  assert.deepEqual(settings, { seconds: 8, muted: true, music: true })
  assert.equal(clips.size, 1)
  touch({ touches: [note] })
  assert.deepEqual(settings, { seconds: 8, muted: true, music: false })
  assert.equal(clips.size, 0)
  assert(hasSteps(1) && !sent.length)
  sounds.length = 0
  active.deliver({ ...practice.fail, request: 7 })
  assert(labels.has('不是最优') && !labels.has('下一题'))
  assert(labels.get('不是最优')[1] > labels.get('主页')[1] + 100)
  assert(hasSteps(practice.fail.ply))
  assert(![...labels.keys()].some(s => s.includes('多走')))
  assert.equal(sounds.length, 0) // Effects muted
  assert.equal(lastMoveRings, 0)
  tap('重做')
  assert.deepEqual(sent.shift(), { type: 'puzzle', goal: 6, seed: practice.start.puzzleSeed, request: 8 })
  timers.shift()()
  assert.equal(sent.length, 0)
  active.deliver({ ...practice.start, request: 8 })
  active.deliver({ ...practice.fail, request: 8 })
  tap('主页')
  assert.equal(sent.shift().type, 'reset')
  timers.shift()()
  assert.equal(sent.length, 0)
  active.terminate()
  launch()
  active.deliver({ ready: true })
  assert.equal(sent.shift().type, 'reset')
  active.deliver({ ...initial, request: 1 })
  tap('音效')
  tap('收官练习')
  tap('困难')
  assert.deepEqual(sent.shift(), { type: 'puzzle', goal: 6, seed: practice.start.puzzleSeed, request: 2 })
  active.deliver({ ...practice.start, request: 2 })
  sounds.length = 0
  active.deliver({ ...practice.fail, request: 2 })
  active.deliver({ ...practice.fail, request: 2 })
  const retryPosition = labels.get('不是最优')
  assert(retryPosition)
  assert.equal(timers.length, 1)
  assert.equal(timers[0].delay, 1200)
  assert.equal(sent.length, 0)
  const beforeRetry = pageShifts
  timers.shift()()
  assert.deepEqual(sent.shift(), { type: 'puzzle', goal: 6, seed: practice.start.puzzleSeed, request: 3 })
  active.deliver({ ...practice.start, request: 3 })
  assert.equal(pageShifts, beforeRetry, 'automatic retry must keep the board still')
  assert(hasSteps(0) && !labels.has('不是最优'))
  assert.deepEqual(sounds.splice(0), ['sounds/retry.mp3'])
  active.deliver({ ...practice.solved, request: 3 })
  active.deliver({ ...practice.solved, request: 3 })
  assert.deepEqual(sounds.splice(0), ['sounds/win.mp3'])
  assert.equal(timers.length, 1)
  assert.equal(timers[0].delay, 1200)
  assert.equal(lastMoveRings, 0)
  assert.equal(storage.get('pocketCheckers.solo6'), '')
  assert.deepEqual(labels.get('主页'), homePosition)
  assert(hasSteps(6) && !labels.has('下一题') && !labels.has('收官成功'))
  assert.deepEqual(labels.get('成功'), retryPosition)
  tap('重做', false)
  assert.equal(sent.length, 0, 'a completed puzzle cannot be restarted during the toast')
  const beforeNext = pageShifts
  timers.shift()()
  assert.deepEqual(sent.shift(), { type: 'puzzle', goal: 6, seed: null, request: 4 })
  settle()
  assert(hasSteps(6) && !labels.has('正在准备棋盘…'), 'keep the completed board while waiting')
  active.deliver({ ...practice.next, request: 4 })
  assert.equal(pageShifts, beforeNext, 'automatic advance must keep the board still')
  assert(labels.has('困难') && hasSteps(0) && !labels.has('成功'))
  assert.equal(sounds.length, 0)
  active.deliver({ ...practice.nextMove, request: 4 })
  active.deliver({ ...practice.nextMove, ply: 12, request: 4 })
  checkStepPosition('12')
  const beforeRestart = pageShifts
  tap('重做')
  assert(hasSteps(12), 'keep the previous position visible while waiting for the Worker')
  assert.deepEqual(sent.shift(), { type: 'puzzle', goal: 6, seed: practice.next.puzzleSeed, request: 5 })
  active.deliver({ ...practice.next, request: 5 })
  assert.equal(pageShifts, beforeRestart, 'manual retry must keep the board still')
  assert(hasSteps(0))
  for (const [i, goal] of [4, 5, 4].entries()) {
    tap('主页')
    const reset = sent.shift()
    active.deliver({ ...initial, request: reset.request })
    tap('收官练习')
    const difficulty = goal === 4 ? '简单' : '普通'
    tap(difficulty)
    const msg = sent.shift()
    assert.equal(msg.goal, goal)
    assert.equal(msg.seed, i === 2 ? 14 : null)
    active.deliver({ ...practice.start, puzzleGoal: goal, puzzleSeed: 10 + goal, request: msg.request })
    assert.deepEqual([...labels.keys()], ['主页', '口袋跳棋', difficulty, '已走', '0', '步', '重做'])
    if (i === 2) {
      active.deliver({ ...practice.solved, puzzleGoal: goal, ply: goal, puzzleSeed: 14, request: msg.request })
      assert.equal(storage.get('pocketCheckers.solo4'), '')
      tap('主页')
      const home = sent.shift()
      active.deliver({ ...initial, request: home.request })
      timers.shift()()
      assert.equal(sent.length, 0, 'leaving during success cancels automatic advancement')
      assert(labels.has('人机对局'))
    }
  }
  assert.equal(storage.get('pocketCheckers.solo6'), practice.next.puzzleSeed)
  assert.equal(readbacks, 0, 'never use the display canvas as a texture')
  active.terminate()
}

async function test() {
  assert.equal(JSON.parse(read('game/project.config.json')).compileType, 'game')
  assert.equal(JSON.parse(read('game/game.json')).workers, 'workers')
  assert.equal(JSON.parse(read('game/game.json')).iOSHighPerformance, true)
  assert.deepEqual(read('game/icon.png'), fs.readFileSync(path.join(__dirname, 'branding/icon-144.png')))
  assert.deepEqual(read('game/home.png'), fs.readFileSync(path.join(__dirname, 'branding/home.png')))
  for (const name of ['select', 'move', 'reply', 'undo', 'win', 'loss', 'retry', 'draw', 'garden']) {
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
  for (const [src, targets] of Object.entries(initial.targets)) {
    const expected = Array.from({ length: 81 }, (_, i) => i).filter(dst => engine.legal(+src, dst))
    assert.deepEqual(targets, expected)
  }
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
  // Both shortest lines in this puzzle share three moves before branching.
  const seed = 2654435769
  const puzzle = message => {
    handle(message)
    assert.equal(messages.length, 1)
    const board = messages.shift()
    assert.ifError(board.error)
    return board
  }
  const lines = [
    [[34,52],[43,61],[44,78],[52,70]],
    [[74,75],[75,67],[58,62],[67,69],[68,77]],
    [[43,51],[42,80],[58,78],[50,52],[51,53],[52,70]],
    [[43,51],[42,80],[58,78],[50,70],[51,52],[52,53]]
  ]
  const start = puzzle({ type: 'puzzle', goal: 6, seed })
  assert.equal(start.status, 1)
  assert.equal(start.pieces.filter(p => p === 2).length, 10)
  assert(!start.pieces.includes(1))
  const src = +Object.keys(start.targets).find(p => +p !== 43 && start.targets[p].length)
  const dst = start.targets[src][0]
  const detour = puzzle({ type: 'play', src, dst })
  assert.equal(detour.status, 1)
  assert(detour.targets[dst].includes(src))
  assert.equal(engine.undo(1), 1)
  puzzle({ type: 'play', src: dst, dst: src })
  let fail
  for (const [src, dst] of lines[2]) {
    fail = puzzle({ type: 'play', src, dst })
    assert.equal(fail.status, fail.ply === 8 ? 2 : 1)
    assert.equal(fail.gap, fail.ply === 8 ? 2 : 0)
  }
  assert.deepEqual(puzzle({ type: 'puzzle', goal: 6, seed: seed + 1 }), start)
  assert.equal(engine.puzzle(seed, 3), -1)
  assert.equal(engine.puzzle(seed, 7), -1)
  let solved, next
  for (const line of lines) {
    handle({ type: 'reset', player: 0 })
    assert.deepEqual(messages.shift(), initial)
    const board = puzzle({ type: 'puzzle', goal: line.length, seed })
    assert.equal(board.puzzleGoal, line.length)
    for (const [src,dst] of line) {
      solved = puzzle({ type: 'play', src, dst })
      assert.equal(solved.status, solved.ply === line.length ? 3 : 1)
    }
    assert.equal(solved.ply, line.length)
    next = puzzle({ type: 'puzzle', goal: line.length })
    assert.notDeepEqual(next.pieces, board.pieces)
  }
  const nextSrc = +Object.keys(next.targets).find(p => next.targets[p].length)
  const nextMove = puzzle({ type: 'play', src: nextSrc, dst: next.targets[nextSrc][0] })
  handle({ type: 'reset', player: 0 })
  assert.deepEqual(messages.shift(), initial)
  for (const [animated, cache, platform] of [
    [false], [true, null, 'android'], [true, 'ok', 'ios'], [true, 'fail', 'ios']
  ]) {
    testNewGame(initial, opening, green, human, ai, { start, detour, fail, solved, next, nextMove }, animated, cache, platform)
  }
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
      assert.equal(start.status, 0)
      assert.equal(start.player, 0)
      assert.equal(start.openingTurns, handicap + 1)
      assert.equal(start.ply, 0)
      assert.equal(messages.length, 0)
      const playOpening = i => {
        const src = 53 + i * 8
        handle({ type: 'play', src, dst: src - 1 })
        const [board, job] = messages.splice(0)
        assert.equal(board.ply, i + 1)
        assert.equal(board.openingTurns, handicap - i)
        assert.equal(board.status, i < handicap ? 0 : 1)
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
      assert.equal(back.status, 0)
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
      assert.equal(board.gap, i - 87)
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
  // Red waits four turns, so Green can finish on the last reply.
  for (const player of [0, 1]) {
    handle({ type: 'reset', player })
    messages.length = 0
    engine.reset(0, 5, player, 0)
    const tie = line.slice(0, 86)
    for (let i = 0; i < 4; ++i) tie.push(i % 2 ? [13,12] : [12,13], line[87 + i])
    tie.push(line[86])
    tie.forEach((move, i) => assert.equal(engine.play(...move), i + 1))
    assert.equal(engine.first_at(), 95)
    assert.equal(engine.status(), 1)
    if (player) handle({ type: 'play', src: 68, dst: 69 })
    else receive({ type: 'finish', request })
    const result = messages.shift()
    assert.equal(result.status, 4)
    assert.equal(result.gap, 0)
    assert.equal(result.firstAt, 95)
    assert.equal(result.ply, 96)
    handle({ type: 'undo' })
    const [back] = messages.splice(0)
    assert.equal(back.status, player)
    assert.equal(back.firstAt, player ? 95 : 0)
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
