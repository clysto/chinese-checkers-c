// Only the wx APIs used by this game. Keep layout, hit testing and game
// decisions in the same code that runs inside WeChat.
const screen = document.querySelector('main')
const canvas = screen.querySelector('canvas')
const size = screen.querySelector('select')

function getWindowInfo() {
  const full = !size.value && innerWidth <= 500
  const margin = full ? 0 : 48
  const availableWidth = Math.max(1, innerWidth - margin)
  const availableHeight = Math.max(1, innerHeight - margin)
  let [width, height] = size.value.split('x').map(Number)
  if (!width) {
    height = Math.max(540, Math.min(availableHeight, full ? Infinity : 960))
    width = full ? availableWidth : Math.min(availableWidth, Math.round(height * 0.55), 480)
    width = Math.max(320, width)
  }
  const scale = Math.min(1, availableWidth / width, availableHeight / height)
  screen.classList.toggle('full', full)
  screen.style.width = width + 'px'
  screen.style.height = height + 'px'
  screen.style.setProperty('--scale', scale)
  // Downsample fine grain and marble highlights on non-Retina displays.
  return { windowWidth: width, windowHeight: height, pixelRatio: Math.max(2, devicePixelRatio) }
}

// Unlock a single Web Audio context from a gesture. AI replies arrive
// asynchronously, several seconds after the last pointer event.
let audio
function createInnerAudioContext() {
  audio ??= new AudioContext()
  if (audio.state === 'suspended') audio.resume().catch(console.warn)
  let buffer, source, playing = false, position = 0, started = 0
  const clip = {
    get paused() { return !playing },
    onError(callback) { this.error = callback },
    async play() {
      playing = true
      try {
        buffer ??= fetch(this.src).then(r => r.arrayBuffer()).then(data => audio.decodeAudioData(data))
        const data = await buffer
        if (!playing || source) return
        source = audio.createBufferSource()
        source.buffer = data
        source.loop = !!this.loop
        const gain = audio.createGain()
        gain.gain.value = this.volume ?? 1
        source.connect(gain).connect(audio.destination)
        source.onended = () => { playing = false; source = null }
        started = audio.currentTime - position
        source.start(0, position)
      } catch (error) {
        this.error(error)
      }
    },
    pause() {
      playing = false
      if (source) {
        position = (audio.currentTime - started) % source.buffer.duration
        source.onended = null
        source.stop()
        source = null
      }
    },
    stop() { this.pause(); position = 0 },
    destroy() { this.stop() }
  }
  return clip
}

function pointer(event) {
  const rect = canvas.getBoundingClientRect()
  return {
    clientX: (event.clientX - rect.left) * canvas.clientWidth / rect.width,
    clientY: (event.clientY - rect.top) * canvas.clientHeight / rect.height
  }
}

const wx = {
  createCanvas: () => canvas,
  createOffscreenCanvas({ width, height }) {
    return Object.assign(document.createElement('canvas'), { width, height })
  },
  createImage: () => new Image(),
  getWindowInfo,
  getMenuButtonBoundingClientRect() {
    return { left: size.offsetLeft, bottom: size.offsetTop + size.offsetHeight, height: size.offsetHeight }
  },
  onWindowResize(callback) {
    window.addEventListener('resize', callback)
    size.addEventListener('change', callback)
  },
  onTouchStart(callback) {
    canvas.addEventListener('pointerdown', event => {
      if (event.button !== 0 || !event.isPrimary) return
      if (audio?.state === 'suspended') audio.resume().catch(console.warn)
      canvas.setPointerCapture(event.pointerId)
      callback({ touches: [pointer(event)] })
    })
  },
  onTouchMove(callback) {
    canvas.addEventListener('pointermove', event => {
      if (event.isPrimary && (event.buttons & 1)) callback({ touches: [pointer(event)] })
    })
  },
  onTouchEnd(callback) {
    canvas.addEventListener('pointerup', event => {
      if (event.isPrimary && event.button === 0) callback({ changedTouches: [pointer(event)] })
    })
  },
  onTouchCancel(callback) {
    canvas.addEventListener('pointercancel', event => {
      if (event.isPrimary) callback()
    })
    window.addEventListener('blur', callback)
  },
  createWorker() {
    const thread = new Worker('worker.js')
    return {
      onMessage(callback) { thread.onmessage = event => callback(event.data) },
      onError(callback) { thread.onerror = event => callback(event.message || 'Worker 加载失败') },
      postMessage(message) { thread.postMessage(message) },
      terminate() { thread.terminate() }
    }
  },
  createInnerAudioContext: window.AudioContext && createInnerAudioContext,
  getStorageSync(key) { return JSON.parse(localStorage.getItem(key)) },
  setStorageSync(key, value) { localStorage.setItem(key, JSON.stringify(value)) },
  onHide(callback) {
    document.addEventListener('visibilitychange', () => { if (document.hidden) callback() })
  },
  onShow(callback) {
    document.addEventListener('visibilitychange', () => { if (!document.hidden) callback() })
  }
}

const modules = new Map()
export function define(name, factory) {
  const module = { exports: {} }
  factory(module, id => modules.get(id), wx)
  modules.set(name, module.exports)
}
