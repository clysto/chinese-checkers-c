// Run `node wechat/local.cjs` with Node.js and Zig. Only the browser adapter
// and game assets are served, never the project root or WeChat credentials.
const http = require('node:http')
const fs = require('node:fs')
const path = require('node:path')
const { execFileSync } = require('node:child_process')

const root = path.dirname(__dirname)
const out = path.join(root, 'build-wechat/browser')
const game = path.join(out, 'game')
const browser = path.join(__dirname, 'browser')
const usage = '用法  node wechat/local.cjs [端口号]'
if (process.argv[2] === '--help') {
  console.log(usage + `
需要 Node.js、Zig 和 sh，无需微信开发者工具或上传密钥。
默认地址为 http://127.0.0.1:4173/，指定端口 0 可自动选择空闲端口。
刷新页面会重新构建并回到主页。右上角可切换预览尺寸，按 Ctrl+C 停止服务。`)
  process.exit(0)
}
const port = Number(process.argv[2] || 4173)
if (!Number.isInteger(port) || port < 0 || port > 65535 || process.argv.length > 3) {
  console.error(usage)
  process.exit(1)
}

// Run the Mini Game's CommonJS modules in their own scopes without eval or
// a bundler. Keep the adapter out of the package sent to WeChat.
function entry() {
  const modules = ['sound', 'board-art', 'motion', 'board', 'game'].map(name => {
    const source = fs.readFileSync(path.join(game, name + '.js'), 'utf8')
    return `define('./${name}', (module, require, wx) => {\n${source}\n})`
  })
  return "import { define } from './browser.js'\n" + modules.join('\n')
}

const files = new Map([
  ['/', path.join(browser, 'index.html')],
  ['/browser.js', path.join(browser, 'browser.js')],
  ['/worker.js', path.join(browser, 'worker.js')],
  ['/workers/engine.js', path.join(game, 'workers/engine.js')],
  ['/checkers.wasm', path.join(game, 'checkers.wasm')],
  ['/home.png', path.join(game, 'home.png')],
  ['/icon.png', path.join(game, 'icon.png')]
])
for (const name of fs.readdirSync(path.join(__dirname, 'sounds'))) {
  if (name.endsWith('.mp3')) files.set('/sounds/' + name, path.join(game, 'sounds', name))
}
const types = {
  '.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8',
  '.wasm': 'application/wasm', '.png': 'image/png', '.mp3': 'audio/mpeg'
}

const server = http.createServer((req, res) => {
  const { port } = server.address()
  const suffix = port === 80 ? '' : ':' + port
  if (req.headers.host !== '127.0.0.1' + suffix && req.headers.host !== 'localhost' + suffix) {
    return res.writeHead(403).end()
  }
  if (req.method !== 'GET' && req.method !== 'HEAD') return res.writeHead(405).end()
  const url = req.url.split('?')[0]
  const file = files.get(url)
  if (!file && url !== '/game.js') return res.writeHead(404).end()
  res.setHeader('Cache-Control', 'no-store')
  try {
    // Zig caches unchanged inputs. Refreshing picks up C and JS changes alike.
    if (url === '/') {
      execFileSync('sh', ['wechat/build.sh', out], { cwd: root, stdio: 'inherit' })
    }
    const data = file ? fs.readFileSync(file) : entry()
    res.writeHead(200, { 'Content-Type': types[path.extname(file || url)] }).end(data)
  } catch (error) {
    console.error(error.message)
    res.writeHead(500, { 'Content-Type': 'text/plain; charset=utf-8' })
      .end('预览构建失败，请查看终端输出，修复后刷新页面。')
  }
})

server.on('error', error => {
  console.error(error.code === 'EADDRINUSE' ? '端口已占用，可运行 node wechat/local.cjs 0 自动选择空闲端口。' : error.message)
  process.exitCode = 1
})
server.listen(port, '127.0.0.1', () => {
  console.log(`口袋跳棋  http://127.0.0.1:${server.address().port}/  按 Ctrl+C 停止`)
})
