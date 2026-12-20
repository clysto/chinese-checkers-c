// The engine and all mutable game state live in this one Worker.
// Yield to the event loop after each slice. The board acknowledges only the
// current request, so a move, undo or reset can supersede an in-flight slice.
let request = 0
let engine
let player = 0 // 0 = red, 1 = green. A handicap lets either colour start.

function reportError(error) {
  worker.postMessage({ error: String(error) })
}

function sendBoard(ply) {
  if (ply < 0) throw new Error('走棋失败')
  const status = engine.status()
  const pieces = []
  const targets = {}
  for (let src = 0; src < 81; src++) {
    pieces.push(engine.piece(src))
    if (status !== player || pieces[src] !== player + 1) continue
    targets[src] = []
    for (let dst = 0; dst < 81; dst++) {
      if (engine.legal(src, dst)) targets[src].push(dst)
    }
  }
  worker.postMessage({ request, player, pieces, targets, ply, status, last: engine.last_move(),
    firstAt: engine.first_at(), openingTurns: engine.opening_turns() })
}

function step() {
  const foreground = engine.status() === 1 - player
  const depth = engine.search_step(foreground ? 140 : 65)
  if (depth >= 0) {
    worker.postMessage({ request, step: true, depth })
  } else if (foreground) {
    advance(engine.reply(player))
  }
}

function advance(ply) {
  sendBoard(ply)
  if (engine.status() >= 2 || engine.first_at() || engine.opening_turns() > 1) return
  if (!engine.begin_search(player)) throw new Error('无法启动搜索')
  step()
}

function handle(message) {
  try {
    if (message.type === 'finish') {
      if (message.request === request && engine.first_at() && engine.status() === 1 - player) {
        advance(engine.finish_move(player))
      }
      return
    }
    if (message.type === 'step') {
      if (message.request === request && !engine.first_at() && engine.status() < 2) step()
      return
    }
    request = message.request
    if (message.type === 'reset') {
      player = message.player === 1 ? 1 : 0
      const seed = 1 + Math.floor(Math.random() * 0x3fffffff)
      advance(engine.reset(seed, message.seconds, player, message.handicap))
    } else if (message.type === 'undo') {
      advance(engine.undo(player))
    } else if (message.type === 'play' && engine.status() === player) {
      advance(engine.play(message.src, message.dst))
    }
  } catch (error) {
    reportError(error)
  }
}

// Only JS files are packaged under workers/. WASM paths start at package root.
if (typeof WXWebAssembly === 'undefined') {
  reportError('请使用支持 Worker WASM 的微信版本')
} else {
  WXWebAssembly.instantiate('checkers.wasm', {
    env: { now_ms: () => Date.now() },
    // No other threads can contend for initialization in this instance.
    wasi_snapshot_preview1: { sched_yield: () => 0 }
  }).then(({ instance }) => {
    engine = instance.exports
    engine._initialize()
    worker.onMessage(handle)
    worker.postMessage({ ready: true })
  }).catch(reportError)
}
