// The engine and all mutable game state live in this one Worker.
const budgetMs = 5000
let engine
let player = 0 // 0 = red, 1 = green. Red always moves first.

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
  worker.postMessage({ player, pieces, targets, ply, status, last: engine.last_move() })
}

function advance(ply) {
  sendBoard(ply)
  if (engine.status() === 1 - player) sendBoard(engine.reply(budgetMs, player))
}

function handle(message) {
  try {
    if (message.type === 'reset') {
      player = message.player === 1 ? 1 : 0
      advance(engine.reset())
    } else if (message.type === 'undo') {
      sendBoard(engine.undo(player))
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
