// Run the built Worker with Node's WebAssembly implementation, without wx.
const assert = require('node:assert/strict')
const fs = require('node:fs')
const path = require('node:path')
const vm = require('node:vm')
const root = process.argv[2] ? path.resolve(process.argv[2]) : path.join(__dirname, '../build-wechat')
const read = name => fs.readFileSync(path.join(root, name))

// Replay real Worker snapshots with control over when an AI reply arrives.
function testColorPicker(initial, opening, green) {
  const labels = new Map()
  const ctx = {
    scale() {}, beginPath() {}, arc() {}, arcTo() {}, moveTo() {}, lineTo() {}, fill() {}, stroke() {},
    fillRect() { labels.clear() },
    fillText(text, x, y) { labels.set(text, [x, y]) }
  }
  const sent = []
  let active
  const wx = {
    createWorker() {
      assert(!active)
      active = {
        onMessage(fn) { this.deliver = fn },
        postMessage(msg) { sent.push(structuredClone(msg)) },
        terminate() { active = null }
      }
      return active
    }
  }
  const mod = {}
  vm.runInNewContext(read('game/board.js').toString(), { module: mod, wx })
  const board = mod.exports({ getContext: () => ctx })
  const tap = label => {
    assert(labels.has(label), label)
    board.tap(...labels.get(label))
  }
  board.resize(360, 700, 2, 0, 0)
  active.deliver({ ready: true })
  assert.deepEqual(sent.shift(), { type: 'reset', player: 0 })
  active.deliver(initial)
  tap('重新开始')
  tap('取消')
  assert.equal(sent.length, 0)
  tap('重新开始')
  tap('执绿 · 后手')
  assert.deepEqual(sent.shift(), { type: 'reset', player: 1 })
  active.deliver(opening)
  const old = active
  tap('重新开始')
  tap('执红 · 先手')
  assert.notEqual(active, old)
  active.deliver({ ready: true })
  assert.deepEqual(sent.shift(), { type: 'reset', player: 0 })
  active.deliver(initial)
  old.deliver(green)
  assert(labels.has('请走红棋'))
  board.close()
}

async function test() {
  assert.equal(JSON.parse(read('miniprogram/app.json')).window.navigationBarTitleText, '口袋跳棋')
  assert.deepEqual(read('game/icon.png'), fs.readFileSync(path.join(__dirname, 'branding/icon-144.png')))
  for (const file of ['checkers.wasm', 'workers/engine.js', 'board.js']) {
    assert.deepEqual(read('game/' + file), read('miniprogram/' + file))
  }
  let handle, engine, ready
  const loaded = new Promise(resolve => { ready = resolve })
  const messages = []
  const worker = {
    onMessage(fn) { handle = fn },
    postMessage(data) {
      messages.push(structuredClone(data))
      ready()
    }
  }
  const WXWebAssembly = {
    async instantiate(name, imports) {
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
  assert.equal(engine.reply(10, 0), -1)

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
  testColorPicker(initial, opening, green)
  assert.equal(engine.reply(10, 1), -1)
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
  console.log('Worker OK, WASM bytes', read('game/checkers.wasm').length,
    'linear memory bytes', engine.memory.buffer.byteLength)
}

test().catch(error => {
  console.error(error)
  process.exitCode = 1
})
