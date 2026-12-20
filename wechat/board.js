// Render the game and exchange board updates with the engine Worker.
const createSound = require('./sound')
const art = require('./board-art')
const createMotion = require('./motion')
const levels = [
  { name: '标准', seconds: 5 },
  { name: '进阶', seconds: 8 },
  { name: '挑战', seconds: 10 }
]
const puzzleLevels = [
  { name: '简单', moves: 4 },
  { name: '普通', moves: 5 },
  { name: '困难', moves: 6 }
]

function puzzleFeedback(board) {
  if (!board || board.puzzleSeed === undefined) return null
  if (board.status === 3) return 'success'
  if (board.status === 2) return 'retry'
  return null
}

module.exports = function createBoard(canvas, drawHeader) {
  let ctx = canvas.getContext('2d')
  const motion = createMotion(ctx, draw)
  const sound = createSound()
  const settingsKey = 'pocketCheckers.settings'
  const puzzleKey = moves => 'pocketCheckers.solo' + moves
  const pending = {}
  for (const { moves } of puzzleLevels) {
    pending[moves] = null
    try {
      const seed = wx.getStorageSync(puzzleKey(moves))
      if (Number.isInteger(seed)) pending[moves] = seed
    } catch (_) {}
  }
  let saved
  try { saved = wx.getStorageSync(settingsKey) } catch (_) {}
  let seconds = levels.some(l => saved && l.seconds === saved.seconds) ? saved.seconds : 5
  let nextSeconds = seconds
  let handicap = 0, handicapEnabled = false, nextHandicap = 1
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
  let resetting = false
  let undoPending = false
  let screen = 'home'
  let choosing = false
  let firstGame = true
  const artwork = wx.createImage()
  let artReady = false
  artwork.onload = () => {
    artReady = true
    if (screen === 'home' || screen === 'levels') draw()
  }
  artwork.src = 'home.png'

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
    play('select')
    sound.setMusic(music)
    saveSettings()
    draw()
  }

  function resize(width, height, dpr, top, bottom) {
    if (layout && layout.width === width && layout.height === height && layout.dpr === dpr &&
        layout.top === top && layout.space === height - top - bottom) return
    motion.reset()
    const pixelWidth = Math.round(width * dpr), pixelHeight = Math.round(height * dpr)
    if (!layout || canvas.width !== pixelWidth || canvas.height !== pixelHeight || layout.dpr !== dpr) {
      canvas.width = pixelWidth
      canvas.height = pixelHeight
      ctx.scale(dpr, dpr)
    }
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
    layout = { width, height, step, cx, cy, points, surface, span, top, space, dpr,
      home: { x: 50, y: top - 16, w: 86, h: 40 },
      music: { x: cx + span / 2 - 20, y: header, w: 44, h: 44 },
      sound: { x: cx - unit - 8, y: controls, w: unit, h: 44 },
      undo: { x: cx, y: controls, w: unit, h: 44 },
      restart: { x: cx + unit + 8, y: controls, w: unit, h: 44 } }
    draw()
  }

  function dialogLayout() {
    const { width, cx, cy } = layout
    const w = Math.min(width - 32, 348)
    const baseHeight = firstGame ? 288 : 334
    // Expand downwards so the switch stays under the player's finger.
    const top = cy - baseHeight / 2 - 14
    const expansion = motion.toggle(handicapEnabled, top + 212)
    const extra = 58 * expansion
    const h = baseHeight + extra
    const inner = w - 40
    const left = cx - inner / 2
    const right = cx + inner / 2
    const half = (inner - 10) / 2
    const redWidth = half + (inner - half) * Math.max(0, (expansion - .25) / .75)
    const sideY = top + 244 + extra
    const columns = (y, height) => [0, 1, 2].map(i => ({
      x: cx + (i - 1) * (inner + 8) / 3, y: top + y, w: (inner - 16) / 3, h: height
    }))
    return {
      top, left, right, expansion, showCancel: !firstGame, panel: { x: cx, y: top + h / 2, w, h },
      music: { x: right - 118, y: top + 33, w: 74, h: 38 },
      sound: { x: right - 37, y: top + 33, w: 74, h: 38 },
      levels: columns(129, 62),
      toggle: { x: cx, y: top + 190, w: inner, h: 44 },
      starts: expansion ? columns(238, 44) : [],
      sides: [
        { x: left + redWidth / 2, y: sideY, w: redWidth, h: 46 },
        { x: right - half / 2, y: sideY, w: half, h: 46 }
      ],
      cancel: { x: cx, y: top + 299 + extra, w: inner, h: 44 }
    }
  }

  function dot(x, y, r, color) {
    ctx.beginPath()
    ctx.arc(x, y, r, 0, Math.PI * 2)
    ctx.fillStyle = color
    ctx.fill()
  }

  function setFont(size, bold) {
    ctx.font = (bold ? 'bold ' : '') + size + 'px "PingFang SC", "Noto Sans SC", sans-serif'
  }

  function text(value, x, y, size, color, align, bold) {
    setFont(size, bold)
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
    motion.control(box, () => {
      panel(box, box.h / 2, background)
      text(label, box.x, box.y, 16, color)
    })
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
    motion.control(box, () => {
      panel(box, box.h / 2, primary ? ink : '#e6e8df')
      const compact = box.h < 44
      icon(name, box.x - (compact ? 17 : 19), box.y, color, off)
      text(label, box.x + 12, box.y, compact ? 14 : 16, color)
    }, name !== 'undo' || !off)
  }

  function statusRow(note, { level, steps, marker, label }) {
    const { x, y } = note
    const left = layout.cx - layout.span / 2
    if (level) {
      panel({ x: left + 25, y, w: 50, h: 26 }, 13, '#dcece0')
      text(level.name, left + 25, y, 14, '#146f62', 'center', true)
      const count = String(steps)
      setFont(17)
      const prefix = ctx.measureText('已走').width
      const suffix = ctx.measureText('步').width
      setFont(22, true)
      const width = ctx.measureText(count).width
      const countX = layout.cx + (prefix - suffix - width) / 2
      text('已走', countX - 6, y, 17, ink, 'right')
      text(count, countX, y, 22, ink, 'left', true)
      text('步', countX + width + 6, y, 17, ink, 'left')
    } else {
      dot(left + 7, y, 6, marker)
      text(label, left + 22, y, 17, ink, 'left')
    }
    motion.control(note, () => {
      dot(x, y, 18, '#e6e8df')
      icon('music', x, y, music ? ink : '#778981', !music)
    })
  }

  function homeLayout() {
    const { cx, cy, space, span } = layout
    const w = Math.min(span - 16, 304)
    const scale = Math.min(1, space / 570)
    const entry = offset => ({ x: cx, y: cy + offset * scale, w, h: 58 * scale })
    const audio = offset => ({ x: cx + offset, y: cy + 228 * scale, w: 86, h: 40 })
    return { scale, match: entry(62), puzzle: entry(135), music: audio(-49), sound: audio(49) }
  }

  // home.svg contains the blurred shadow of a 304 x 58 button. Keep the
  // rounded ends at their original aspect ratio on narrower buttons and toasts.
  function drawPillShadow({ x, y, w, h }) {
    if (!artReady) return
    const unit = artwork.width / 512
    const scale = h / 58
    const width = w + 56 * scale, height = 120 * scale
    const left = x - width / 2, top = y - height / 2
    const slice = (src, size, offset, span) => ctx.drawImage(artwork,
      (216 + src) * unit, 496 * unit, size * unit, 96 * unit, left + offset, top, span, height)
    if (w === 304 && h === 58) return slice(0, 288, 0, width)
    const cap = 80 * scale
    slice(0, 64, 0, cap)
    slice(64, 160, cap, width - 2 * cap)
    slice(224, 64, width - cap, cap)
  }

  function drawHome(dy) {
    const { cx, cy, width, height } = layout
    const d = homeLayout()
    const bg = ctx.createLinearGradient(0, 0, 0, height)
    bg.addColorStop(0, '#e3f1e6')
    bg.addColorStop(.58, '#fbf6e9')
    bg.addColorStop(1, '#f5eedc')
    ctx.fillStyle = bg
    ctx.fillRect(0, 0, width, height)
    if (dy) ctx.translate(0, dy)
    // Source coordinates follow the viewBox of branding/home.svg.
    const unit = artwork.width / 512
    const w = 264 * d.scale
    if (artReady) ctx.drawImage(artwork, 0, 0, 512 * unit, 480 * unit,
      cx - w / 2, cy - 290 * d.scale, w, w * 480 / 512)
    text('口袋跳棋', cx, cy - 14 * d.scale, 38 * d.scale, ink, 'center', true)
    for (const [box, label, bg, spriteX] of [
      [d.match, '人机对局', ink, 0], [d.puzzle, '收官练习', green, 112]
    ]) motion.control(box, () => {
      drawPillShadow(box)
      panel(box, box.h / 2, bg)
      const x = cx - box.w / 2 + 38, y = box.y, size = box.h * .74
      if (artReady) ctx.drawImage(artwork, spriteX * unit, 496 * unit, 96 * unit, 96 * unit,
        x - size / 2, y - size / 2, size, size)
      text(label, cx, y, 21, '#fff', 'center', true)
      ctx.beginPath()
      ctx.moveTo(cx + box.w / 2 - 34, y - 6)
      ctx.lineTo(cx + box.w / 2 - 28, y)
      ctx.lineTo(cx + box.w / 2 - 34, y + 6)
      ctx.strokeStyle = '#ffffffcc'
      ctx.lineWidth = 2
      ctx.stroke()
    })
    action(d.music, 'music', '音乐', !music)
    action(d.sound, 'sound', '音效', muted)
  }

  function puzzleMenu() {
    const { cx, cy, span } = layout
    const w = Math.min(span + 8, 348)
    return {
      panel: { x: cx, y: cy, w, h: 178 },
      options: puzzleLevels.map((_, i) => ({
        x: cx + (i - 1) * (w - 30) / 3, y: cy + 2, w: (w - 60) / 3, h: 52
      })),
      cancel: { x: cx, y: cy + 57, w: w - 40, h: 44 }
    }
  }

  function drawPuzzleMenu(d) {
    panel(d.panel, 22, '#f8f5ed')
    text('收官练习', d.panel.x, d.panel.y - 55, 22, ink, 'center', true)
    d.options.forEach((box, i) => motion.control(box, () => {
      panel(box, 14, ['#dcece0', green, ink][i])
      text(puzzleLevels[i].name, box.x, box.y, 18, i ? '#fff' : ink, 'center', true)
    }))
    motion.control(d.cancel, () => text('取消', d.cancel.x, d.cancel.y, 16, '#526b64'))
  }

  // Keep every legal landing in view while enlarging the occupied end.
  function puzzleLayout() {
    const { width, cx, dpr, span, space } = layout
    const compact = space < 560
    const music = { ...layout.music, y: layout.top + (compact ? 30 : 36) }
    const top = music.y + music.h / 2 + (compact ? 6 : 8)
    const actionY = layout.top + space - (compact ? 38 : 48)
    const bottom = actionY - (compact ? 40 : 54)
    const h = bottom - top
    let extent = 9
    for (let src = 0; src < 81; ++src) {
      if (!state.pieces[src]) continue
      for (const p of [src, ...(state.targets[src] || [])]) {
        extent = Math.max(extent, 16 - (p % 9) - Math.floor(p / 9))
      }
    }
    const unit = Math.min((width - 6) / 9.5, 64)
    const full = extent > 12 || h >= unit * 15.8
    const step = Math.min(unit, h / (full ? 15.8 : extent * .866 + 2.6))
    const center = top + (full ? h / 2 - .09 * step : step * 7.87)
    if (!layout.puzzle || layout.puzzle.step !== step || layout.puzzle.full !== full) {
      layout.puzzle = { step, cx, cy: center, full, top, music, surface: art.createSurface(step, dpr),
        points: art.points.map(p => ({ x: cx + p.x * step, y: center + p.y * step })),
        bottom, action: { x: cx, y: actionY, w: span, h: 46 } }
    }
    return layout.puzzle
  }

  function drawFeedback(x, y, won) {
    const box = { x, y, w: 176, h: 60 }
    motion.feedback(x, y, () => {
      drawPillShadow(box)
      panel(box, 30, '#fff9ef')
      const mark = x - (won ? 28 : 50)
      dot(mark, y, 16, won ? green : red)
      ctx.beginPath()
      if (won) {
        ctx.moveTo(mark - 7, y)
        ctx.lineTo(mark - 2, y + 5)
        ctx.lineTo(mark + 8, y - 6)
      } else {
        ctx.moveTo(mark - 6, y - 6)
        ctx.lineTo(mark + 6, y + 6)
        ctx.moveTo(mark + 6, y - 6)
        ctx.lineTo(mark - 6, y + 6)
      }
      ctx.lineCap = ctx.lineJoin = 'round'
      ctx.lineWidth = 3
      ctx.strokeStyle = '#fff'
      ctx.stroke()
      text(won ? '成功' : '不是最优', x + 21, y, 22, won ? green : '#aa392c', 'center', true)
    })
  }

  function drawPuzzle() {
    const { width, cx } = layout
    const d = puzzleLayout()
    const won = state.status === 3
    const level = puzzleLevels.find(l => l.moves === state.puzzleGoal)
    statusRow(d.music, { level, steps: state.ply })
    ctx.save()
    ctx.beginPath()
    ctx.rect(0, d.top, width, d.bottom - d.top)
    ctx.clip()
    art.drawBoard(ctx, d, { ...state, last: -1 }, selected)
    if (!d.full) {
      const fade = ctx.createLinearGradient(0, d.bottom - d.step, 0, d.bottom)
      fade.addColorStop(0, 'rgba(248,245,237,0)')
      fade.addColorStop(1, '#f8f5ed')
      ctx.fillStyle = fade
      ctx.fillRect(0, d.bottom - d.step, width, d.step)
    }
    ctx.restore()
    if (puzzleFeedback(state)) drawFeedback(cx, (d.top + d.bottom) / 2, won)
    motion.control(d.action, () => {
      panel(d.action, 15, won ? '#92ada4' : '#146f62')
      icon('restart', cx - 23, d.action.y, '#fff')
      text('重做', cx + 12, d.action.y, 17, '#fff', 'center', true)
    }, !waiting && !won)
  }

  function drawDialog(d) {
    const { top, left, right, expansion } = d
    panel(d.panel, 22, '#f8f5ed')
    text('新对局', left, top + 33, 22, ink, 'left', true)
    action(d.music, 'music', '音乐', !music)
    action(d.sound, 'sound', '音效', muted)
    text('AI 难度', left, top + 76, 16, ink, 'left', true)
    text('每步思考上限', right, top + 76, 13, '#62736e', 'right')
    levels.forEach((level, i) => {
      const box = d.levels[i]
      const active = nextSeconds === level.seconds
      motion.control(box, () => {
        panel(box, 13, active ? ink : '#e6e8df')
        text(level.name, box.x, box.y - 10, 16, active ? '#fff' : ink, 'center', true)
        text(level.seconds + ' 秒', box.x, box.y + 12, 14, active ? '#c5ebe0' : '#526b64')
      })
    })
    const y = d.toggle.y
    motion.control(d.toggle, () => {
      text('电脑让先', left, y, 16, ink, 'left', true)
      const track = { x: right - 23, y, w: 46, h: 26 }
      panel(track, 13, '#b8c3bc')
      ctx.save()
      ctx.globalAlpha *= expansion
      panel(track, 13, green)
      if (expansion) text('你先连走 ' + (nextHandicap + 1) + ' 步', right - 58, y, 13, '#526b64', 'right')
      ctx.restore()
      dot(right - 33 + 20 * expansion, y, 10, '#fff')
    })
    ctx.save()
    ctx.globalAlpha *= expansion * expansion
    ctx.beginPath()
    ctx.rect(left - 2, y + 23, right - left + 4, 58 * expansion)
    ctx.clip()
    d.starts.forEach((box, i) => motion.control(box, () => {
      const active = i + 1 === nextHandicap
      panel(box, 12, active ? ink : '#e6e8df')
      text('让' + (i + 1) + '先', box.x, box.y, 15, active ? '#fff' : ink, 'center', active)
    }))
    ctx.restore()
    button(d.sides[0], expansion > .5 ? '执红开始' : '执红先手', red, '#fff')
    if (expansion < .25) {
      ctx.save()
      ctx.globalAlpha *= 1 - expansion * 4
      button(d.sides[1], '执绿后手', green, '#fff')
      ctx.restore()
    }
    if (d.showCancel) motion.control(d.cancel, () => text('取消', d.cancel.x, d.cancel.y, 16, '#526b64'))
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

  function drawResult(d, result) {
    const { cx, cy } = layout
    const draw = result.status === 4
    const won = result.status === 2 + result.player
    const reason = result.firstAt ? '双方同轮到达' : '相同局面出现三次'
    panel(d.panel, 22, '#f8f5ed')
    text(draw ? '和棋' : won ? '你赢了' : '电脑获胜', cx, cy - 51, 24, ink, 'center', true)
    text(draw ? reason : (won ? '你领先电脑 ' : '你落后电脑 ') + result.gap + ' 步',
      cx, cy - 8, 18, '#526b64')
    button(d.view, '查看棋盘', '#e6e8df', ink)
    button(d.again, '再来一局', ink, '#fff')
  }

  function openNewGame() {
    play('select')
    nextSeconds = seconds
    handicapEnabled = handicap > 0
    nextHandicap = handicap || 1
    choosing = true
    draw()
  }

  function goHome() {
    play('select')
    const prepared = firstGame && screen === 'game' && state && !state.error
    screen = 'home'
    choosing = resultOpen = false
    firstGame = true
    handicap = 0
    selected = -1
    if (!prepared) return newGame(0)
    draw()
  }

  function startPuzzle(goal, automatic = false) {
    sound.setMusic(music)
    if (!automatic) play('select')
    const reset = { type: 'puzzle', goal, seed: pending[goal] }
    // Retries and new puzzles replace the position in place. Keep the current
    // board visible until the Worker sends the next position.
    if (screen === 'puzzle' && thread && !waiting) return send(reset)
    screen = 'puzzle'
    startWorker(reset)
  }

  // Rotate both drawing and hit testing so the player is always at the bottom.
  function squareAt(i) {
    return state.player === 1 ? 80 - i : i
  }

  function draw() {
    if (!layout) return
    const home = screen === 'home' || screen === 'levels'
    if (motion.loading(!home && resetting)) return
    const page = home ? 'home' : screen
    const dialog = screen === 'puzzle' ? puzzleFeedback(state)
      : screen === 'levels' ? 'levels' : choosing ? 'setup' : resultOpen ? 'result' : null
    motion.begin(page, dialog)
    motion.scene(layout, home ? artReady : state, (target, dy) => {
      const display = ctx
      ctx = target
      ctx.save()
      try {
        if (home) drawHome(dy)
        else drawGame(dy)
      } finally {
        ctx.restore()
        ctx = display
      }
    })
    motion.dismiss(layout)
    if (screen === 'levels') {
      const d = puzzleMenu()
      motion.popup(layout, d.panel, () => drawPuzzleMenu(d))
    } else if (!state || state.error) return
    else if (choosing) {
      const d = dialogLayout()
      motion.popup(layout, d.panel, () => drawDialog(d))
    } else if (resultOpen) {
      const d = resultLayout()
      const result = state
      motion.popup(layout, d.panel, () => drawResult(d, result))
    }
  }

  function drawGame(dy) {
    const { width, height, cx, cy } = layout
    ctx.fillStyle = '#f8f5ed'
    ctx.fillRect(0, 0, width, height)
    if (dy) ctx.translate(0, dy)
    if (drawHeader) drawHeader(ctx, paint => motion.control(layout.home, paint))
    if (!state || state.error || (screen === 'puzzle' && state.puzzleSeed === undefined)) {
      text(state && state.error ? '引擎加载或运行失败' : '正在准备棋盘…', cx, cy, 18, ink)
      return
    }
    if (screen === 'puzzle') return drawPuzzle()
    const { player, status } = state
    if (!firstGame) {
      let hint = labels[status]
      if (status === 1 - player) hint = depth ? 'AI 思考中  第 ' + depth + ' 层' : 'AI 思考中…'
      if (state.openingTurns) hint = '开局连走  剩 ' + state.openingTurns + ' 步'
      // Red reaching home still leaves Green's normal turn in this round.
      const greenToReply = status === 1 && state.ply === state.firstAt
      if (state.firstAt && !greenToReply) {
        if (status === 4) hint = '双方同轮到达，和棋'
        else if (status >= 2) hint = (status === 2 + player ? '你赢了 ' : '你输了 ') + state.gap + ' 步'
        else if (!state.gap) hint = status === player ? '电脑先到，请继续走棋' : '你先到，电脑收官中'
        else hint = (status === player ? '你' : '电脑') + '已补走 ' + state.gap + ' 步'
      }
      statusRow(layout.music, { label: hint, marker: status === 4 ? gold : status % 2 ? green : red })
    }

    art.drawBoard(ctx, layout, state, selected)
    if (!firstGame) {
      action(layout.sound, 'sound', '音效', muted)
      action(layout.undo, 'undo', '悔棋', !canUndo())
      action(layout.restart, 'restart', '重开')
    }
  }

  function send(message) {
    waiting = true
    undoPending = message.type === 'undo'
    selected = -1
    thread.postMessage({ ...message, request: ++request })
  }

  function tap(x, y) {
    if (!layout) return
    if (screen === 'levels') {
      const d = puzzleMenu()
      const choice = d.options.findIndex(box => contains(box, x, y))
      if (choice >= 0) return startPuzzle(puzzleLevels[choice].moves)
      if (contains(d.cancel, x, y) || !contains(d.panel, x, y)) {
        play('select')
        screen = 'home'
        draw()
      }
      return
    }
    if (screen === 'home') {
      const d = homeLayout()
      if (contains(d.music, x, y)) return toggleMusic()
      if (contains(d.sound, x, y)) return toggleSound()
      if (contains(d.puzzle, x, y)) {
        play('select')
        screen = 'levels'
        return draw()
      }
      if (contains(d.match, x, y)) {
        screen = 'game'
        openNewGame()
      }
      return
    }
    if (contains(layout.home, x, y)) return goHome()
    if (!state || state.error) return
    if (screen === 'puzzle') {
      if (state.puzzleSeed === undefined) return
      const d = puzzleLayout()
      if (contains(d.music, x, y)) return toggleMusic()
      if (waiting || state.status === 3) return
      if (contains(d.action, x, y)) return startPuzzle(state.puzzleGoal)
      if (state.status === state.player) tapBoard(x, y, d)
      return
    }
    const { restart, undo } = layout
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
      } else if (contains(d.toggle, x, y)) {
        handicapEnabled = !handicapEnabled
        play('select')
      } else if (start >= 0) {
        nextHandicap = start + 1
        play('select')
      } else if (side >= 0) {
        const ready = firstGame && side === 0 && seconds === nextSeconds && !handicapEnabled
        firstGame = false
        choosing = false
        resultOpen = false
        seconds = nextSeconds
        handicap = handicapEnabled ? nextHandicap : 0
        sound.setMusic(music)
        saveSettings()
        play('select')
        // The initial board was prepared with the saved difficulty.
        if (ready) {
          draw()
          return
        }
        return newGame(side)
      } else if (!contains(d.panel, x, y) || (!firstGame && contains(d.cancel, x, y))) {
        if (firstGame) return goHome()
        play('select')
        choosing = false
      }
      draw()
      return
    }
    if (resultOpen) {
      const d = resultLayout()
      if (contains(d.again, x, y)) return openNewGame()
      if (contains(d.view, x, y) || !contains(d.panel, x, y)) {
        play('select')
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
    tapBoard(x, y, layout)
  }

  function tapBoard(x, y, { points, step }) {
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
    resetting = false
    const feedback = screen === 'puzzle' && puzzleFeedback(message)
    if (feedback && puzzleFeedback(state) && state.request === message.request) return
    if (message.error) console.error(message.error)
    if (message.puzzleSeed !== undefined && (message.ply === 0 || message.status === 3)) {
      const goal = message.puzzleGoal
      pending[goal] = message.status === 3 ? null : message.puzzleSeed
      try { wx.setStorageSync(puzzleKey(goal), pending[goal] === null ? '' : pending[goal]) } catch (_) {}
    }
    // Use accepted snapshots, not taps or redraws, to sound completed moves.
    if (feedback) {
      play(feedback === 'success' ? 'win' : 'retry')
      setTimeout(() => {
        // A win cleared this level's seed, so only a retry reuses the board.
        // Ignore an old timer after a manual restart, navigation or shutdown.
        if (thread && screen === 'puzzle' && state === message && request === message.request) {
          startPuzzle(message.puzzleGoal, true)
        }
      }, 1200)
    } else if (undoPending && state && !message.error && message.ply < state.ply) {
      play('undo')
    } else if (state && !message.error && message.ply === state.ply + 1) {
      if (message.status === 4) play('draw')
      else if (message.status >= 2) play(message.status - 2 === message.player ? 'win' : 'loss')
      else play(state.status === message.player ? 'move' : 'reply')
    }
    undoPending = false
    if (screen !== 'game' || message.status < 2) resultOpen = false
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
    startWorker(reset)
  }

  function startWorker(reset) {
    resetting = true
    if (thread && !waiting) {
      if (firstGame) state = null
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
    motion.reset()
    closeWorker()
    sound.setMusic(false)
    sound.releaseEffects()
  }

  function press(x, y) {
    if (!motion.down(x, y)) tap(x, y)
  }

  function release(x, y) {
    if (motion.up(x, y)) tap(x, y)
  }

  newGame(0)
  return { resize, tap, press, move: motion.move, release, close, redraw: draw }
}
