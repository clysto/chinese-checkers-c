// Local music and effects have independent controls. Audio is optional.
module.exports = function createSound() {
  const clips = new Map()
  let visible = true
  let music, enabled = false

  function releaseEffects() {
    for (const clip of clips.values()) {
      try { clip.destroy() } catch (_) {}
    }
    clips.clear()
  }

  function stopMusic() {
    const old = music
    music = null
    if (old) {
      try { old.destroy() } catch (_) {}
    }
  }

  function setMusic(on) {
    enabled = on
    if (!on) return stopMusic()
    if (!visible || music || !wx.createInnerAudioContext) return
    try {
      const track = music = wx.createInnerAudioContext()
      track.onError(() => { if (track === music) stopMusic() })
      track.loop = true
      track.volume = .38
      track.src = 'sounds/garden.mp3'
      track.play()
    } catch (_) {
      stopMusic()
    }
  }

  if (wx.onHide && wx.onShow) {
    wx.onHide(() => {
      visible = false
      releaseEffects()
      if (music) {
        try { music.pause() } catch (_) { stopMusic() }
      }
    })
    wx.onShow(() => {
      if (visible) return
      visible = true
      if (music) {
        try { music.play() } catch (_) { stopMusic() }
      } else if (enabled) setMusic(true)
    })
  }

  function play(name) {
    if (!visible || !wx.createInnerAudioContext) return
    try {
      let clip = clips.get(name)
      if (!clip) {
        clip = wx.createInnerAudioContext({ useWebAudioImplement: true })
        clips.set(name, clip)
        clip.onError(() => {
          if (clips.get(name) !== clip) return
          clips.delete(name)
          try { clip.destroy() } catch (_) {}
        })
        clip.src = 'sounds/' + name + '.mp3'
      } else if (!clip.paused) {
        clip.stop()
      }
      clip.play()
    } catch (_) {
      releaseEffects()
    }
  }

  return { play, releaseEffects, setMusic }
}
