// Coordinates here are in units of the distance between neighboring holes.
const points = Array.from({ length: 81 }, (_, p) => {
  const row = Math.floor(p / 9), col = p % 9
  return { x: (col - row) / 2, y: (col + row - 8) * Math.sqrt(3) / 2 }
})

function gradient(fill, stops) {
  for (const [at, color] of stops) fill.addColorStop(at, color)
  return fill
}

function disc(ctx, x, y, radius, fill) {
  ctx.beginPath()
  ctx.arc(x, y, radius, 0, 2 * Math.PI)
  ctx.fillStyle = fill
  ctx.fill()
}

// The arc centers coincide with the four corner holes. Changing the radius
// offsets the entire perimeter by a uniform amount, including the sharp tips.
function outline(ctx, radius, y = 0) {
  const w = 4 + radius * 2 / Math.sqrt(3)
  const h = w * Math.sqrt(3)
  ctx.beginPath()
  ctx.moveTo(-w / 2, y - h / 2)
  ctx.arcTo(0, y - h, w, y, radius)
  ctx.arcTo(w, y, 0, y + h, radius)
  ctx.arcTo(0, y + h, -w, y, radius)
  ctx.arcTo(-w, y, 0, y - h, radius)
  ctx.closePath()
}

function grain(ctx) {
  // Adjacent fibers follow the same, gently varying growth rings.
  let seed = 8379
  const random = () => ((seed = seed * 16807 % 2147483647) / 2147483647)
  ctx.save()
  ctx.clip()
  for (let y = -8; y < 8; y += .025 + random() * .075) {
    const left = -5 + random() * 6
    const length = 1 + random() * 8
    ctx.beginPath()
    ctx.lineWidth = .007 + random() ** 3 * .043
    ctx.strokeStyle = random() < .55 ? 'rgba(170,91,17,.083)' : 'rgba(255,255,229,.32)'
    const phase = .65 * Math.sin(y * 2.7) + .22 * random()
    for (let x = left; x < left + length; x += .15) {
      const wave = .085 * Math.sin(1.45 * x + y * .7 + phase) + .021 * Math.sin(3.4 * x + y)
      ctx.lineTo(x, y + wave - x * .045)
    }
    ctx.stroke()
  }
  ctx.restore()
}

function wood(ctx) {
  const r = .64
  for (const [spread, drop, shade] of [[.10, .23, .035], [.04, .22, .07], [0, .21, .12]]) {
    outline(ctx, r + spread, drop)
    ctx.fillStyle = 'rgba(76,44,21,' + shade + ')'
    ctx.fill()
  }
  outline(ctx, r, .16)
  ctx.fillStyle = gradient(ctx.createLinearGradient(-4.65, 0, 4.65, 0), [
    [0, '#b6652d'], [.08, '#efa94f'], [.46, '#f3b460'], [.5, '#ffd98e'],
    [.55, '#d78a3c'], [.92, '#b86430'], [1, '#99542d']
  ])
  ctx.fill()
  outline(ctx, r)
  ctx.fillStyle = gradient(ctx.createLinearGradient(-3, -6, 3, 7), [
    [0, '#fff4d5'], [.32, '#ffe9bc'], [.7, '#ffdfa6'], [1, '#f3c781']
  ])
  ctx.fill()
  grain(ctx)
  outline(ctx, r)
  ctx.strokeStyle = '#fff5ce'
  ctx.lineWidth = .055
  ctx.stroke()
  outline(ctx, r - .105)
  ctx.lineWidth = .023
  ctx.strokeStyle = '#d8a25c'
  ctx.stroke()

  ctx.beginPath()
  for (let p = 0; p < 81; p++) {
    for (const d of [1, 9, 8]) {
      if (p + d >= 81 || (d === 1 && p % 9 === 8) || (d === 8 && p % 9 === 0)) continue
      ctx.moveTo(points[p].x, points[p].y)
      ctx.lineTo(points[p + d].x, points[p + d].y)
    }
  }
  ctx.lineWidth = .038
  ctx.strokeStyle = 'rgba(172,106,38,.43)'
  ctx.stroke()

  for (const { x, y } of points) {
    disc(ctx, x, y + .03, .245, '#fff9da')
    disc(ctx, x, y, .24, gradient(ctx.createLinearGradient(x, y - .24, x, y + .24), [
      [0, '#84512a'], [.32, '#bb8046'], [.78, '#e3ac68'], [1, '#f2ca86']
    ]))
  }
}

const marble = [
  [[0, '#ffb17d'], [.4, '#ff6650'], [.78, '#ee372e'], [1, '#b81928']],
  [[0, '#84ffd1'], [.4, '#23d2a2'], [.78, '#009580'], [1, '#035455']]
]

function piece(ctx, x, y, color) {
  const r = .38
  // A flattened, soft shadow leaves the silhouette of the ball circular.
  ctx.save()
  ctx.translate(x + .035, y + .26)
  ctx.scale(1, .45)
  disc(ctx, 0, 0, .45, gradient(ctx.createRadialGradient(0, 0, 0, 0, 0, .45), [
    [0, 'rgba(76,32,5,.56)'], [1, 'rgba(76,32,5,0)']
  ]))
  ctx.restore()
  const light = ctx.createRadialGradient(x - .14, y - .18, 0, x, y, r)
  disc(ctx, x, y, r, gradient(light, marble[color - 1]))
  ctx.lineCap = 'round'
  ctx.beginPath()
  ctx.arc(x, y, .265, 3.69, 4.41)
  ctx.strokeStyle = 'rgba(255,255,255,.91)'
  ctx.lineWidth = .069
  ctx.stroke()
  ctx.beginPath()
  ctx.arc(x, y, .318, .65, 1.86)
  ctx.strokeStyle = color === 1 ? '#ff9257' : '#36d6aa'
  ctx.lineWidth = .019
  ctx.stroke()
}

// Keep the sprites small: drawing a crop of the full-size board twenty
// times can force a large texture copy for every single marble.
function createSurface(step, dpr) {
  if (!wx.createOffscreenCanvas) return null
  const unit = Math.ceil(step * Math.min(dpr, 3))
  try {
    const board = wx.createOffscreenCanvas({ type: '2d', width: 10 * unit, height: 16 * unit })
    const ctx = board.getContext('2d')
    ctx.scale(unit, unit)
    ctx.translate(5, 8)
    wood(ctx)
    const marbles = wx.createOffscreenCanvas({ type: '2d', width: 2 * unit, height: unit })
    const m = marbles.getContext('2d')
    m.scale(unit, unit)
    piece(m, .5, .5, 1)
    piece(m, 1.5, .5, 2)
    return { board, marbles, unit }
  } catch (_) {
    return null
  }
}

function drawBoard(ctx, layout, state, selected) {
  const { step, cx, cy, surface } = layout
  const { pieces, player, last, targets } = state
  const valid = targets[selected] || []
  ctx.save()
  ctx.translate(cx, cy)
  ctx.scale(step, step)
  if (surface) ctx.drawImage(surface.board, -5, -8, 10, 16)
  else wood(ctx)
  points.forEach(({ x, y }, i) => {
    const p = player === 1 ? 80 - i : i
    if (selected === p || p === last % 81 || p === Math.floor(last / 81)) {
      ctx.beginPath()
      ctx.arc(x, y, pieces[p] ? .464 : .35, 0, 2 * Math.PI)
      ctx.lineWidth = .058
      ctx.strokeStyle = selected === p ? '#113e3b' : '#db7920'
      ctx.stroke()
      if (pieces[p]) disc(ctx, x, y, .437, '#fff7d7')
    }
    if (pieces[p]) {
      if (surface) {
        const { marbles, unit } = surface
        ctx.drawImage(marbles, (pieces[p] - 1) * unit, 0, unit, unit, x - .5, y - .5, 1, 1)
      } else piece(ctx, x, y, pieces[p])
    } else if (valid.includes(p)) {
      disc(ctx, x, y, .355, '#a95d0b')
      disc(ctx, x, y, .32, '#fff8c9')
      disc(ctx, x, y, .249, '#ffa600')
      disc(ctx, x - .045, y - .058, .145, '#ffda3f')
    }
  })
  ctx.restore()
}

module.exports = { points, createSurface, drawBoard }
