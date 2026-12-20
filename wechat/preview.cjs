// Give CI a fresh build so local files in an imported project stay local.
const fs = require('node:fs')
const path = require('node:path')
const { execFileSync } = require('node:child_process')
const credentials = require('./credentials.cjs')

const [target = 'game', keyArg, idArg] = process.argv.slice(2)
const version = process.env.WECHAT_GAME_VERSION || '1.1.1'
const root = path.resolve(__dirname, '..')
const out = path.join(root, 'build-wechat')

function preview() {
  if (!/^\d+\.\d+\.\d+$/.test(version)) {
    throw new Error('WECHAT_GAME_VERSION 应为三段数字，例如 1.1.1')
  }
  if (target !== 'game' || process.argv.length > 5) {
    throw new Error('用法  node wechat/preview.cjs [game [密钥路径 [AppID]]]')
  }
  const { appid, privateKeyPath: key } = credentials(keyArg, idArg)

  fs.mkdirSync(out, { recursive: true })
  const build = fs.mkdtempSync(path.join(out, 'preview-'))
  const qr = path.join(out, 'game-preview.jpg')
  try {
    execFileSync('sh', ['wechat/build.sh', build], { cwd: root, stdio: 'inherit' })
    const image = path.join(build, 'preview.jpg')
    execFileSync('npm', [
      'exec', '--yes', '--package=miniprogram-ci@2.1.31', '--',
      'miniprogram-ci', 'preview',
      '--project-path', path.join(build, 'game'), '--project-type', 'miniGame',
      '--appid', appid, '--private-key-path', key,
      '--upload-version', version, '--enable-es6',
      '--qrcode-format', 'image', '--qrcode-output-dest', image
    ], { cwd: build, stdio: 'inherit' })
    fs.renameSync(image, qr)
    console.log(`请用微信扫码预览 ${version}`, qr)
  } finally {
    fs.rmSync(build, { recursive: true, force: true })
  }
}

try {
  preview()
} catch (error) {
  console.error(error.message)
  process.exitCode = 1
}
