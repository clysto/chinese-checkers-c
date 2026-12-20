// The original Worker expects WeChat globals and package-root WASM paths.
const worker = {
  onMessage(callback) { self.onmessage = event => callback(event.data) },
  postMessage(message) { self.postMessage(message) }
}
const WXWebAssembly = {
  instantiate(file, imports) {
    return WebAssembly.instantiateStreaming(fetch(file), imports)
  }
}
importScripts('workers/engine.js')
