// Canvas animation is demand-driven. No frames are requested on a still board.
module.exports = function createMotion(ctx, redraw) {
  const animated = typeof requestAnimationFrame === 'function'
  const closeMs = 150
  let frame = null, now, page, dialog, entering, opening, slide
  let card, closing, dimmed, dismissing = false
  let backdrop, paintingBackdrop = false
  let pressed, controls = []
  let loadingSince, lockUntil = 0

  function schedule() {
    if (frame !== null) return
    frame = requestAnimationFrame(() => {
      frame = null
      redraw()
    })
  }

  function progress(start, duration) {
    if (!animated || start == null) return 1
    const t = Math.max(0, Math.min(1, (now - start) / duration))
    if (t < 1) schedule()
    return 1 - (1 - t) ** 3
  }

  // Keep the outgoing page visible for short Worker resets. A slow start
  // should still show the loading message, and errors are shown immediately.
  function loading(pending) {
    if (!pending || !animated || !page) {
      loadingSince = null
      return false
    }
    if (loadingSince == null) loadingSince = Date.now()
    if (Date.now() - loadingSince >= 160) return false
    schedule()
    return true
  }

  function begin(nextPage, nextDialog) {
    now = Date.now()
    controls = []
    if (page !== nextPage || dialog !== nextDialog) {
      entering = page && page !== nextPage && !nextDialog ? now : null
      if (backdrop) {
        backdrop.valid = false
        backdrop.content = null
      }
      pressed = slide = null
      // Retain only the outgoing card. Never copy pixels back from the screen.
      closing = animated && card && !nextDialog ? { ...card, start: now } : null
      dimmed = !!card && !!nextDialog
      card = null
      if (animated && page) lockUntil = now + 70
      opening = page && nextDialog ? now : null
      page = nextPage
      dialog = nextDialog
    }
  }

  // Paint a page once during a slide or modal transition. The final frame
  // paints directly to the screen and registers the live controls again.
  function scene({ width, height, dpr }, content, paint) {
    const t = progress(entering, 180)
    if (t === 1) entering = null
    // Align the full-page blit to device pixels to avoid filtering all text.
    const dy = Math.round((page === 'home' ? -10 : 10) * (1 - t) * dpr) / dpr
    const transition = entering != null || (closing && now - closing.start < closeMs)
    if (!animated || (!dialog && !transition) || dialog === 'retry' || dialog === 'success' ||
        !wx.createOffscreenCanvas || backdrop === null) {
      return paint(ctx, dy)
    }
    try {
      if (!backdrop) {
        // Cap this single reusable RGBA layer at about 14 MiB on large screens.
        const ratio = Math.min(dpr, Math.sqrt(3600000 / (width * height)))
        const image = wx.createOffscreenCanvas({
          type: '2d', width: Math.round(width * ratio), height: Math.round(height * ratio)
        })
        const target = image.getContext('2d')
        target.scale(image.width / width, image.height / height)
        backdrop = { image, target }
      }
      if (!backdrop.valid || backdrop.content !== content) {
        paintingBackdrop = true
        paint(backdrop.target, 0)
        paintingBackdrop = false
        backdrop.valid = true
        backdrop.content = content
      }
      // Cover the exposed edge, including fractional pixels, before the blit.
      if (dy) {
        ctx.fillStyle = dy > 0 ? '#f8f5ed' : '#f5eedc'
        ctx.fillRect(0, dy > 0 ? 0 : height + dy - 1, width, Math.abs(dy) + 1)
      }
      ctx.drawImage(backdrop.image, 0, dy, width, height)
    } catch (_) {
      // If a runtime cannot composite offscreen canvases, paint the complete
      // scene directly in this same frame and stop retrying the allocation.
      paintingBackdrop = false
      backdrop = null
      paint(ctx, dy)
    }
  }

  function paintCard({ x, y }, paint, t, shade, width, height) {
    ctx.save()
    ctx.globalAlpha = shade
    ctx.fillStyle = 'rgba(13, 39, 36, 0.46)'
    ctx.fillRect(0, 0, width, height)
    ctx.globalAlpha = Math.min(1, 2.4 * t)
    ctx.translate(x, y + (1 - t) * 12)
    ctx.scale(.955 + .045 * t, .955 + .045 * t)
    ctx.translate(-x, -y)
    paint()
    ctx.restore()
  }

  function popup(layout, box, paint) {
    controls = []
    card = { box, paint }
    const t = progress(opening, 210)
    paintCard(box, paint, t, dimmed ? 1 : t, layout.width, layout.height)
  }

  function dismiss({ width, height }) {
    if (!closing) return
    const t = 1 - progress(closing.start, closeMs)
    if (!t) {
      closing = null
      return
    }
    dismissing = true
    paintCard(closing.box, closing.paint, t, t, width, height)
    dismissing = false
  }

  function feedback(x, y, paint) {
    const t = progress(opening, 150)
    // One small shake per beep. Keep the board and its touch targets still.
    const beat = animated && dialog === 'retry' ? Math.min(1, Math.max(0, now - opening) / 360) : 1
    if (beat < 1) schedule()
    const offset = 6 * Math.sin(beat * 4 * Math.PI) * (1 - beat)
    ctx.save()
    ctx.globalAlpha = t
    ctx.translate(x + offset, y + (1 - t) * 8)
    ctx.scale(.9 + .1 * t, .9 + .1 * t)
    ctx.translate(-x, -y)
    paint()
    ctx.restore()
  }

  function toggle(enabled, below) {
    const target = enabled ? 1 : 0
    if (!slide) slide = { target, value: target }
    if (slide.target !== target) slide = { target, from: slide.value, start: now, below }
    const t = progress(slide.start, 175)
    slide.value = t === 1 ? target : slide.from + (target - slide.from) * t
    return slide.value
  }

  function inside(box, x, y) {
    return Math.abs(x - box.x) <= box.w / 2 && Math.abs(y - box.y) <= box.h / 2
  }

  function control(box, paint, enabled = true) {
    if (dismissing || paintingBackdrop) return paint()
    if (enabled) controls.push(box)
    if (!animated || !pressed || pressed.box.x !== box.x || pressed.box.y !== box.y) return paint()
    const { x, y, w } = box
    if (pressed.release == null) pressed.amount = .35 + .65 * progress(pressed.start, 75)
    const amount = pressed.release == null ? pressed.amount
      : pressed.amount * (1 - progress(pressed.release, 130))
    if (!amount) {
      pressed = null
      return paint()
    }
    ctx.save()
    ctx.translate(x, y + amount * 1.5)
    const scale = 1 - amount * Math.min(.075, 10 / w)
    ctx.scale(scale, scale)
    ctx.translate(-x, -y)
    paint()
    ctx.restore()
  }

  function down(x, y) {
    const time = Date.now()
    if (time < lockUntil || (loadingSince != null && time - loadingSince < 160)) return true
    if (slide && slide.value !== slide.target && y > slide.below) return true
    // A touch can finish the transition early. Never hit-test a cached layer.
    if (!dialog && (entering != null || closing)) {
      entering = closing = null
      redraw()
    }
    const box = controls.find(b => inside(b, x, y))
    if (!box) return false
    pressed = { box, start: time }
    if (animated) redraw()
    return true
  }

  function up(x, y) {
    if (!pressed || pressed.release != null) return false
    const box = pressed.box
    const valid = x != null && inside(box, x, y) && controls.some(b => b.x === box.x && b.y === box.y)
    pressed.release = Date.now()
    if (animated) schedule()
    else pressed = null
    return valid
  }

  function move(x, y) {
    if (pressed && !inside(pressed.box, x, y)) up()
  }

  function reset() {
    if (frame !== null && typeof cancelAnimationFrame === 'function') cancelAnimationFrame(frame)
    frame = page = dialog = entering = opening = slide = pressed = loadingSince = null
    card = closing = null
    backdrop = undefined
    lockUntil = 0
    controls = []
  }

  return { begin, scene, popup, dismiss, feedback, toggle, control, loading, down, move, up, reset }
}
