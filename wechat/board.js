// Shared by the Mini Program's <canvas type="2d"> and the Mini Game's screen.
module.exports = function createBoard(canvas, drawHeader) {
  const ctx = canvas.getContext('2d')
  const ink = '#193f3b'
  const gold = '#d28a2d'
  const red = '#d54639'
  const green = '#138477'
  const labels = ['请走红棋', '请走绿棋', '红方获胜', '绿方获胜', '三次重复，和棋']
  let state, layout, thread
  let selected = -1
  let waiting = true
  let choosing = false

  function resize(width, height, dpr, top, bottom) {
    canvas.width = Math.round(width * dpr)
    canvas.height = Math.round(height * dpr)
    ctx.scale(dpr, dpr)
    const space = height - top - bottom
    const step = Math.max(1, Math.min((width - 32) / 9.3, (space - 126) / 15.4, 56))
    const cx = width / 2
    const cy = top + space / 2 - 6
    const points = []
    for (let p = 0; p < 81; p++) {
      const row = Math.floor(p / 9)
      const col = p % 9
      points.push({
        x: cx + (col - row) * step / 2,
        y: cy + (col + row - 8) * step * Math.sqrt(3) / 2
      })
    }
    const span = Math.min(width - 40, 420)
    const controls = cy + step * 7.7 + 37
    const dialog = { x: cx, y: cy, w: Math.min(width - 32, 340), h: 184 }
    const inner = dialog.w - 36
    layout = { width, height, step, cx, cy, points, span, dialog,
      header: cy - step * 7.7 - 25,
      undo: { x: cx - span / 4, y: controls, w: span / 2 - 10, h: 42 },
      restart: { x: cx + span / 4, y: controls, w: span / 2 - 10, h: 42 },
      playRed: { x: cx - (inner + 10) / 4, y: cy - 4, w: (inner - 10) / 2, h: 46 },
      playGreen: { x: cx + (inner + 10) / 4, y: cy - 4, w: (inner - 10) / 2, h: 46 },
      cancel: { x: cx, y: cy + 52, w: inner, h: 42 } }
    draw()
  }

  function dot(x, y, r, color) {
    ctx.beginPath()
    ctx.arc(x, y, r, 0, Math.PI * 2)
    ctx.fillStyle = color
    ctx.fill()
  }

  function text(value, x, y, size, color, align) {
    ctx.font = size + 'px "PingFang SC", "Noto Sans SC", sans-serif'
    ctx.fillStyle = color
    ctx.textAlign = align || 'center'
    ctx.textBaseline = 'middle'
    ctx.fillText(value, x, y)
  }

  function contains(box, x, y) {
    return Math.abs(x - box.x) <= box.w / 2 && Math.abs(y - box.y) <= box.h / 2
  }

  function panel({ x, y, w, h }, r, color) {
    const left = x - w / 2, right = x + w / 2, top = y - h / 2, bottom = y + h / 2
    ctx.beginPath()
    ctx.moveTo(left + r, top)
    ctx.arcTo(right, top, right, bottom, r)
    ctx.arcTo(right, bottom, left, bottom, r)
    ctx.arcTo(left, bottom, left, top, r)
    ctx.arcTo(left, top, right, top, r)
    ctx.fillStyle = color
    ctx.fill()
  }

  function button(box, label, background, color) {
    panel(box, box.h / 2, background)
    text(label, box.x, box.y, 16, color)
  }

  function canUndo() {
    return !waiting && state.ply > (state.player === 1 ? 1 : 0)
  }

  // Rotate both drawing and hit testing so the player is always at the bottom.
  function squareAt(i) {
    return state.player === 1 ? 80 - i : i
  }

  function draw() {
    if (!layout) return
    const { width, height, step, cx, cy, points, span, header } = layout
    ctx.fillStyle = '#f8f5ed'
    ctx.fillRect(0, 0, width, height)
    if (drawHeader) drawHeader(ctx)
    if (!state || state.error) {
      text(state ? '引擎加载或运行失败' : '正在准备棋盘…', cx, cy, 18, ink)
      if (state) text('请查看开发者工具控制台', cx, cy + 32, 14, '#64756f')
      return
    }
    const { player, pieces, targets, ply, status, last } = state
    const left = cx - span / 2
    dot(left + 7, header, 6, status === 4 ? gold : status % 2 ? green : red)
    let hint = status === 1 - player ? 'AI 思考中…' : labels[status]
    if (selected >= 0) hint = targets[selected].length ? '选择金色落点' : '这枚棋子无路可走'
    text(hint, left + 22, header, 17, ink, 'left')
    const round = status < 2 ? Math.floor(ply / 2) + 1 : Math.ceil(ply / 2)
    text('第 ' + round + ' 回合', cx + span / 2, header, 14, '#64756f', 'right')

    ctx.beginPath()
    for (let p = 0; p < 81; p++) {
      const { x, y } = points[p]
      // Forward edges of the triangular grid. Each is drawn once.
      for (const d of [1, 9, 8]) {
        if (p + d >= 81 || (d === 1 && p % 9 === 8) || (d === 8 && p % 9 === 0)) continue
        ctx.moveTo(x, y)
        ctx.lineTo(points[p + d].x, points[p + d].y)
      }
    }
    ctx.lineWidth = 1.2
    ctx.strokeStyle = '#b8bfb1'
    ctx.stroke()
    const valid = targets[selected] || []
    for (let i = 0; i < 81; i++) {
      const { x, y } = points[i]
      const p = squareAt(i)
      const r = step * 0.36
      if (selected === p || p === last % 81 || p === Math.floor(last / 81)) {
        dot(x, y, r * 1.32, selected === p ? ink : '#edc67f')
        dot(x, y, r * 1.16, '#f8f5ed')
      }
      if (pieces[p]) {
        const isRed = pieces[p] === 1
        dot(x, y + r * 0.10, r, isRed ? '#922d28' : '#10544d')
        dot(x, y - r * 0.06, r, isRed ? red : green)
        dot(x - r * 0.26, y - r * 0.40, r * 0.19, isRed ? '#ff9f82' : '#82d8bd')
      } else if (valid.includes(p)) {
        dot(x, y, r, '#ffe2a9')
        dot(x, y, r * 0.63, gold)
      } else {
        dot(x, y, r * 0.66, '#a5b2a6')
        dot(x, y + 0.6, r * 0.54, '#fffcf4')
      }
    }
    button(layout.undo, '悔棋', '#e6e8df', canUndo() ? ink : '#939f98')
    button(layout.restart, '重新开始', ink, '#ffffff')
    if (choosing) {
      ctx.fillStyle = 'rgba(13, 39, 36, 0.46)'
      ctx.fillRect(0, 0, width, height)
      panel(layout.dialog, 20, '#f8f5ed')
      text('选择棋色', cx, cy - 59, 20, ink)
      button(layout.playRed, '执红 · 先手', red, '#ffffff')
      button(layout.playGreen, '执绿 · 后手', green, '#ffffff')
      button(layout.cancel, '取消', '#e6e8df', ink)
    }
  }

  function send(message) {
    waiting = true
    selected = -1
    thread.postMessage(message)
  }

  function tap(x, y) {
    if (!layout || !state || state.error) return
    const { points, step, dialog, playRed, playGreen, cancel, restart, undo } = layout
    if (choosing) {
      if (contains(playRed, x, y)) return newGame(0)
      if (contains(playGreen, x, y)) return newGame(1)
      if (contains(cancel, x, y) || !contains(dialog, x, y)) choosing = false
      draw()
      return
    }
    if (contains(restart, x, y)) {
      choosing = true
      draw()
      return
    }
    if (waiting) return
    if (contains(undo, x, y) && canUndo()) return send({ type: 'undo' })
    if (state.status !== state.player) return
    const i = points.findIndex(pt => Math.hypot(x - pt.x, y - pt.y) < step * 0.5)
    const p = i < 0 ? -1 : squareAt(i)
    if (selected >= 0 && state.targets[selected].includes(p)) {
      send({ type: 'play', src: selected, dst: p })
      return
    }
    selected = state.pieces[p] === state.player + 1 && p !== selected ? p : -1
    draw()
  }

  function receive(message) {
    if (message.error) console.error(message.error)
    state = message
    waiting = !!message.error || message.status === 1 - message.player
    draw()
  }

  function close() {
    const old = thread
    thread = null
    if (old) old.terminate()
  }

  function newGame(player) {
    choosing = false
    const reset = { type: 'reset', player }
    if (thread && !waiting) return send(reset)
    // A synchronous WASM search cannot handle a reset until it returns.
    // Only interrupt it once the player has confirmed a new game.
    close()
    state = null
    draw()
    try {
      const current = wx.createWorker('workers/engine.js')
      thread = current
      current.onMessage(message => {
        if (current !== thread) return
        if (message.ready) send(reset)
        else receive(message)
      })
      if (current.onError) current.onError(error => {
        if (current === thread) receive({ error })
      })
    } catch (error) {
      receive({ error })
    }
  }

  newGame(0)
  return { resize, tap, close, redraw: draw }
}
