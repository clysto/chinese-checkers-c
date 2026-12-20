// Render the game and exchange board updates with the engine Worker.
const createSound = require('./sound')
const art = require('./board-art')
const levels = [
  { name: '标准', seconds: 5 },
  { name: '进阶', seconds: 8 },
  { name: '挑战', seconds: 10 }
]

module.exports = function createBoard(canvas, drawHeader) {
  const ctx = canvas.getContext('2d')
  const sound = createSound()
  const settingsKey = 'pocketCheckers.settings'
  let saved
  try { saved = wx.getStorageSync(settingsKey) } catch (_) {}
  let seconds = levels.some(l => saved && l.seconds === saved.seconds) ? saved.seconds : 5
  let nextSeconds = seconds
  let handicap = 0, nextHandicap = 0
  let resultOpen = false
  let muted = !!(saved && saved.muted)
  let music = saved && typeof saved.music === 'boolean' ? saved.music : !muted
  const ink = '#193f3b'
  const gold = '#d28a2d'
  const red = '#d54639'
  const green = '#138477'
  const labels = ['请走红棋', '请走绿棋', '红方获胜', '绿方获胜', '三次重复，和棋']
  let state, layout, thread
  let request = 0
  let depth = 0
  let selected = -1
  let waiting = true
  let undoPending = false
  let choosing = true
  let firstGame = true

  function saveSettings() {
    try { wx.setStorageSync(settingsKey, { seconds, muted, music }) } catch (_) {}
  }

  function play(name) {
    if (!muted) sound.play(name)
  }

  function toggleSound() {
    muted = !muted
    if (muted) sound.releaseEffects()
    else play('select')
    saveSettings()
    draw()
  }

  function toggleMusic() {
    music = !music
    sound.setMusic(music)
    saveSettings()
    draw()
  }

  function resize(width, height, dpr, top, bottom) {
    canvas.width = Math.round(width * dpr)
    canvas.height = Math.round(height * dpr)
    ctx.scale(dpr, dpr)
    const space = height - top - bottom
    const step = Math.max(1, Math.min((width - 32) / 9.3, (space - 126) / 15.4, 56))
    const cx = width / 2
    const cy = top + space / 2 - 6
    const points = art.points.map(p => ({ x: cx + p.x * step, y: cy + p.y * step }))
    const surface = art.createSurface(step, dpr)
    const span = Math.min(width - 40, 420)
    const controls = cy + step * 7.7 + 37
    const unit = (span - 16) / 3
    const header = cy - step * 7.7 - 25
    layout = { width, height, step, cx, cy, points, surface, span, header,
      music: { x: cx + span / 2 - 20, y: header, w: 44, h: 44 },
      sound: { x: cx - unit - 8, y: controls, w: unit, h: 44 },
      undo: { x: cx, y: controls, w: unit, h: 44 },
      restart: { x: cx + unit + 8, y: controls, w: unit, h: 44 } }
    draw()
  }

  function dialogLayout() {
    const { width, cx, cy } = layout
    const w = Math.min(width - 32, 348)
    const h = firstGame ? 334 : 380
    const top = cy - h / 2
    const inner = w - 40
    const left = cx - inner / 2
    const right = cx + inner / 2
    return {
      top, left, right, panel: { x: cx, y: cy, w, h },
      music: { x: right - 118, y: top + 33, w: 74, h: 38 },
      sound: { x: right - 37, y: top + 33, w: 74, h: 38 },
      levels: levels.map((_, i) => ({
        x: cx + (i - 1) * (inner + 8) / 3, y: top + 129, w: (inner - 16) / 3, h: 62
      })),
      starts: [0, 1, 2, 3].map(i => ({
        x: cx + (i - 1.5) * (inner + 6) / 4, y: top + 226, w: (inner - 18) / 4, h: 44
      })),
      sides: [0, 1].map(i => ({
        x: cx + (2 * i - 1) * (inner + 10) / 4, y: top + 290, w: (inner - 10) / 2, h: 46
      })),
      cancel: { x: cx, y: top + 345, w: inner, h: 44 }
    }
  }

  function dot(x, y, r, color) {
    ctx.beginPath()
    ctx.arc(x, y, r, 0, Math.PI * 2)
    ctx.fillStyle = color
    ctx.fill()
  }

  function text(value, x, y, size, color, align, bold) {
    ctx.font = (bold ? 'bold ' : '') + size + 'px "PingFang SC", "Noto Sans SC", sans-serif'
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

  function icon(name, x, y, color, off) {
    ctx.save()
    ctx.translate(x, y)
    ctx.lineWidth = 1.9
    ctx.lineCap = ctx.lineJoin = 'round'
    ctx.strokeStyle = ctx.fillStyle = color
    ctx.beginPath()
    if (name === 'sound') {
      ctx.moveTo(-8, -3)
      ctx.lineTo(-5, -3)
      ctx.lineTo(0, -7)
      ctx.lineTo(0, 7)
      ctx.lineTo(-5, 3)
      ctx.lineTo(-8, 3)
      ctx.fill()
      ctx.beginPath()
      if (off) {
        ctx.moveTo(4, -2.5)
        ctx.lineTo(9, 2.5)
        ctx.moveTo(4, 2.5)
        ctx.lineTo(9, -2.5)
      } else {
        ctx.arc(0, 0, 4.5, -.72, .72)
        ctx.moveTo(8 * Math.cos(.76), -8 * Math.sin(.76))
        ctx.arc(0, 0, 8, -.76, .76)
      }
    } else if (name === 'music') {
      dot(-5, 5, 3, color)
      dot(5, 3, 3, color)
      ctx.beginPath()
      ctx.moveTo(-3, 5)
      ctx.lineTo(-3, -5)
      ctx.lineTo(7, -7)
      ctx.lineTo(7, 3)
      if (off) {
        ctx.moveTo(-8, -8)
        ctx.lineTo(9, 9)
      }
    } else if (name === 'undo') {
      ctx.moveTo(-3, -8)
      ctx.lineTo(-8, -3)
      ctx.lineTo(-3, 2)
      ctx.moveTo(-8, -3)
      ctx.lineTo(2, -3)
      ctx.arc(2, 2, 5, -Math.PI / 2, Math.PI / 2)
      ctx.lineTo(-3, 7)
    } else {
      ctx.arc(0, 0, 7, -Math.PI * .8, Math.PI * .96)
      ctx.moveTo(-7, -8)
      ctx.lineTo(-7, -3)
      ctx.lineTo(-2, -3)
    }
    ctx.stroke()
    ctx.restore()
  }

  function action(box, name, label, off = false) {
    const primary = name === 'restart'
    const color = off ? '#778981' : primary ? '#fff' : ink
    panel(box, box.h / 2, primary ? ink : '#e6e8df')
    const compact = box.h < 44
    icon(name, box.x - (compact ? 17 : 19), box.y, color, off)
    text(label, box.x + 12, box.y, compact ? 14 : 16, color)
  }

  function drawDialog() {
    const d = dialogLayout()
    const { top, left, right } = d
    ctx.fillStyle = 'rgba(13, 39, 36, 0.46)'
    ctx.fillRect(0, 0, layout.width, layout.height)
    panel(d.panel, 22, '#f8f5ed')
    text('新对局', left, top + 33, 22, ink, 'left', true)
    action(d.music, 'music', '音乐', !music)
    action(d.sound, 'sound', '音效', muted)
    text('AI 难度', left, top + 76, 16, ink, 'left', true)
    text('每步思考上限', right, top + 76, 13, '#62736e', 'right')
    levels.forEach((level, i) => {
      const box = d.levels[i]
      const active = nextSeconds === level.seconds
      panel(box, 13, active ? ink : '#e6e8df')
      text(level.name, box.x, box.y - 10, 16, active ? '#fff' : ink, 'center', true)
      text(level.seconds + ' 秒', box.x, box.y + 12, 14, active ? '#c5ebe0' : '#526b64')
    })
    text('电脑让先', left, top + 183, 16, ink, 'left', true)
    text(nextHandicap ? '你先连走 ' + (nextHandicap + 1) + ' 步' : '红方先走',
      right, top + 183, 13, '#62736e', 'right')
    d.starts.forEach((box, i) => {
      const active = i === nextHandicap
      panel(box, 12, active ? ink : '#e6e8df')
      text(i ? '让' + i + '先' : '不让', box.x, box.y, 15, active ? '#fff' : ink, 'center', active)
    })
    button(d.sides[0], nextHandicap ? '执红' : '执红先手', red, '#fff')
    button(d.sides[1], nextHandicap ? '执绿' : '执绿后手', green, '#fff')
    if (!firstGame) text('取消', d.cancel.x, d.cancel.y, 16, '#526b64')
  }

  function canUndo() {
    return !waiting && state.ply > (!handicap && state.player === 1 ? 1 : 0)
  }

  function resultLayout() {
    const { width, cx, cy } = layout
    const w = Math.min(width - 32, 324)
    const space = (w - 50) / 2
    return {
      panel: { x: cx, y: cy, w, h: 194 },
      view: { x: cx - (space + 10) / 2, y: cy + 52, w: space, h: 44 },
      again: { x: cx + (space + 10) / 2, y: cy + 52, w: space, h: 44 }
    }
  }

  function drawResult() {
    const { width, height, cx, cy } = layout
    const d = resultLayout()
    const draw = state.status === 4
    const won = state.status === 2 + state.player
    const steps = state.ply - state.firstAt
    ctx.fillStyle = 'rgba(13, 39, 36, 0.46)'
    ctx.fillRect(0, 0, width, height)
    panel(d.panel, 22, '#f8f5ed')
    text(draw ? '和棋' : won ? '你赢了' : '电脑获胜', cx, cy - 51, 24, ink, 'center', true)
    text(draw ? '相同局面出现三次' : (won ? '你领先电脑 ' : '你落后电脑 ') + steps + ' 步',
      cx, cy - 8, 18, '#526b64')
    button(d.view, '查看棋盘', '#e6e8df', ink)
    button(d.again, '再来一局', ink, '#fff')
  }

  function openNewGame() {
    nextSeconds = seconds
    nextHandicap = handicap
    choosing = true
    draw()
  }

  // Rotate both drawing and hit testing so the player is always at the bottom.
  function squareAt(i) {
    return state.player === 1 ? 80 - i : i
  }

  function draw() {
    if (!layout) return
    const { width, height, cx, cy, span, header } = layout
    ctx.fillStyle = '#f8f5ed'
    ctx.fillRect(0, 0, width, height)
    if (drawHeader) drawHeader(ctx)
    if (!state || state.error) {
      text(state ? '引擎加载或运行失败' : '正在准备棋盘…', cx, cy, 18, ink)
      if (state) text('请查看开发者工具控制台', cx, cy + 32, 14, '#64756f')
      return
    }
    const { player, status } = state
    if (!firstGame) {
      const left = cx - span / 2
      dot(left + 7, header, 6, status === 4 ? gold : status % 2 ? green : red)
      let hint = labels[status]
      if (status === 1 - player) hint = depth ? 'AI 思考中  第 ' + depth + ' 层' : 'AI 思考中…'
      if (state.openingTurns) hint = '开局连走  剩 ' + state.openingTurns + ' 步'
      if (state.firstAt) {
        const steps = state.ply - state.firstAt
        if (status >= 2) hint = (status === 2 + player ? '你赢了 ' : '你输了 ') + steps + ' 步'
        else if (!steps) hint = status === player ? '电脑先到，请继续走棋' : '你先到，电脑收官中'
        else hint = (status === player ? '你' : '电脑') + '已补走 ' + steps + ' 步'
      }
      text(hint, left + 22, header, 17, ink, 'left')
      const { x, y } = layout.music
      dot(x, y, 18, '#e6e8df')
      icon('music', x, y, music ? ink : '#778981', !music)
    }

    art.drawBoard(ctx, layout, state, selected)
    if (!firstGame) {
      action(layout.sound, 'sound', '音效', muted)
      action(layout.undo, 'undo', '悔棋', !canUndo())
      action(layout.restart, 'restart', '重开')
    }
    if (choosing) drawDialog()
    else if (resultOpen) drawResult()
  }

  function send(message) {
    waiting = true
    undoPending = message.type === 'undo'
    selected = -1
    thread.postMessage({ ...message, request: ++request })
  }

  function tap(x, y) {
    if (!layout || !state || state.error) return
    const { points, step, restart, undo } = layout
    if (choosing) {
      const d = dialogLayout()
      if (contains(d.music, x, y)) return toggleMusic()
      if (contains(d.sound, x, y)) return toggleSound()
      const level = d.levels.findIndex(box => contains(box, x, y))
      const start = d.starts.findIndex(box => contains(box, x, y))
      const side = d.sides.findIndex(box => contains(box, x, y))
      if (level >= 0) {
        nextSeconds = levels[level].seconds
        play('select')
      } else if (start >= 0) {
        nextHandicap = start
        play('select')
      } else if (side >= 0) {
        const ready = firstGame && side === 0 && seconds === nextSeconds && !nextHandicap
        firstGame = false
        choosing = false
        resultOpen = false
        seconds = nextSeconds
        handicap = nextHandicap
        sound.setMusic(music)
        saveSettings()
        play('select')
        // The initial board was prepared with the saved difficulty.
        if (ready) {
          draw()
          return
        }
        return newGame(side)
      } else if (!firstGame && (contains(d.cancel, x, y) || !contains(d.panel, x, y))) {
        choosing = false
      }
      draw()
      return
    }
    if (resultOpen) {
      const d = resultLayout()
      if (contains(d.again, x, y)) return openNewGame()
      if (contains(d.view, x, y) || !contains(d.panel, x, y)) {
        resultOpen = false
        draw()
      }
      return
    }
    if (contains(layout.music, x, y)) return toggleMusic()
    if (contains(layout.sound, x, y)) return toggleSound()
    if (contains(restart, x, y)) return openNewGame()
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
    if (selected >= 0) play('select')
    draw()
  }

  function receive(message) {
    if (!message.error && message.request !== request) return
    if (message.step) {
      if (state && state.status === 1 - state.player && message.depth > depth) {
        depth = message.depth
        draw()
      }
      thread.postMessage({ type: 'step', request })
      return
    }
    depth = 0
    if (message.error) console.error(message.error)
    // Use accepted snapshots, not taps or redraws, to sound completed moves.
    if (undoPending && state && !message.error && message.ply < state.ply) {
      play('undo')
    } else if (state && !message.error && message.ply === state.ply + 1) {
      if (message.status === 4) play('draw')
      else if (message.status >= 2) play(message.status - 2 === message.player ? 'win' : 'loss')
      else play(state.status === message.player ? 'move' : 'reply')
    }
    undoPending = false
    if (message.status < 2) resultOpen = false
    else if (!message.error && (!state || state.status < 2)) resultOpen = true
    state = message
    waiting = !!message.error
    draw()
    // Pace the AI's remaining moves. Undo, reset and close invalidate the
    // old snapshot even when the new Worker has the same board position.
    if (message.firstAt && message.status === 1 - message.player) {
      setTimeout(() => {
        if (thread && state === message && message.request === request) {
          thread.postMessage({ type: 'finish', request })
        }
      }, 480)
    }
  }

  function closeWorker() {
    const old = thread
    thread = null
    if (old) old.terminate()
  }

  function newGame(player) {
    const reset = { type: 'reset', player, seconds }
    if (handicap) reset.handicap = handicap
    if (thread && !waiting) {
      send(reset)
      draw()
      return
    }
    // Replace a worker that has not yet acknowledged the last command.
    closeWorker()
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

  function close() {
    closeWorker()
    sound.setMusic(false)
    sound.releaseEffects()
  }

  newGame(0)
  return { resize, tap, close, redraw: draw }
}
