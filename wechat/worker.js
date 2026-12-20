// The engine and all mutable game state live in this one Worker.
// Yield to the event loop after each slice. The board acknowledges only the
// current request, so a move, undo or reset can supersede an in-flight slice.
let request = 0
let engine
let player = 0 // 0 = red, 1 = green. Red always starts.
let puzzleSeed = null
let puzzleGoal
let lastPuzzle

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
    if (status === player && pieces[src] === player + 1) targets[src] = []
  }
  if (status === player) {
    const n = engine.list_moves()
    for (let i = 0; i < n; i++) {
      const move = engine.move_at(i)
      targets[Math.floor(move / 81)].push(move % 81)
    }
  }
  const board = { request, player, pieces, targets, ply, status, last: engine.last_move(),
    firstAt: engine.first_at(), gap: engine.move_gap(), openingTurns: engine.opening_turns() }
  if (puzzleSeed !== null) {
    board.puzzleSeed = puzzleSeed
    board.puzzleGoal = puzzleGoal
  }
  worker.postMessage(board)
}

function startPuzzle(saved, goal) {
  // Until solved, even another start request can only restart this board.
  const canChoose = puzzleSeed === null || engine.status() === 3
  if (canChoose) {
    puzzleGoal = goal
    puzzleSeed = Number.isInteger(saved) ? saved >>> 0 : Math.floor(Math.random() * 0x100000000)
  }
  const fresh = canChoose && !Number.isInteger(saved)
  let key
  for (let attempt = 0; ; ++attempt) {
    if (attempt === 8) throw new Error('无法切换收官局面')
    if (engine.puzzle(puzzleSeed, puzzleGoal) < 0) throw new Error('无法生成收官局面')
    key = ''
    for (let i = 0; i < 81; ++i) if (engine.piece(i)) key += i + ','
    if (!fresh || key !== lastPuzzle) break
    puzzleSeed = (puzzleSeed + 0x9e3779b9) >>> 0
  }
  lastPuzzle = key
  player = engine.player_color()
  sendBoard(0)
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
  if (puzzleSeed !== null || engine.status() >= 2 || engine.first_at() || engine.opening_turns() > 1) return
  if (!engine.begin_search(player)) throw new Error('无法启动搜索')
  step()
}

function handle(message) {
  try {
    if (puzzleSeed !== null && ['step', 'finish', 'undo'].includes(message.type)) return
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
      puzzleSeed = null
      const seed = 1 + Math.floor(Math.random() * 0x3fffffff)
      const ply = engine.reset(seed, message.seconds, message.player, message.handicap)
      player = engine.player_color()
      advance(ply)
    } else if (message.type === 'puzzle') {
      startPuzzle(message.seed, message.goal)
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
