// Upload a WeChat Mini Game development version. Review and release are
// separate operations in the WeChat console.
const fs = require('node:fs')
const path = require('node:path')
const { execFileSync } = require('node:child_process')
const credentials = require('./credentials.cjs')

const root = path.resolve(__dirname, '..')
const out = path.join(root, 'build-wechat')
const options = { cwd: root, stdio: 'inherit' }

function loadCI() {
  // Use the same npm cache as preview.cjs without installing a global SDK.
  const entry = execFileSync('npm', [
    'exec', '--yes', '--package=miniprogram-ci@2.1.31', '--', 'node', '-p',
    `require.resolve('miniprogram-ci', { paths: process.env.PATH.split(require('node:path').delimiter)
       .filter(dir => dir.endsWith('/node_modules/.bin')) })`
  ], { encoding: 'utf8' }).trim()
  return require(entry)
}

async function upload(ci, project, version) {
  const account = await project.attr()
  if (account.appid !== project.appid || account.isSandbox !== false || account.gameApp !== true) {
    throw new Error('微信未确认当前 AppID 为正式小游戏账号，已停止上传。')
  }
  const result = await ci.upload({
    project, version, setting: { es6: true },
    desc: process.env.WECHAT_GAME_DESC || '《口袋跳棋》支持单机人机对局、选边、连续跳跃和悔棋。'
  })
  console.log(`小游戏 ${version} 已上传到开发版本。`)
  if (result?.strUint64Version) console.log('微信版本 ID', result.strUint64Version)
  if (result?.subPackageInfo) console.log('代码包信息', result.subPackageInfo)
}

async function main() {
  const [version, flag] = process.argv.slice(2)
  if (!/^\d+\.\d+\.\d+$/.test(version || '') || (flag && flag !== '--check') || process.argv.length > 4) {
    throw new Error('用法  node wechat/upload.cjs 1.0.0 [--check]')
  }
  const check = flag === '--check'
  const account = check ? null : credentials()
  const previousDir = process.cwd()
  fs.mkdirSync(out, { recursive: true })
  const build = fs.mkdtempSync(path.join(out, 'game-build-'))
  try {
    execFileSync('sh', ['wechat/build.sh', build], options)
    execFileSync(process.execPath, ['wechat/test.cjs', build], options)
    // miniprogram-ci leaves hash-named directories in its working directory.
    process.chdir(build)
    const ci = loadCI()
    const projectPath = path.join(build, 'game')
    if (check) {
      // Local compilation uses no credentials and cannot enter the upload path.
      const project = new ci.Project({
        type: 'miniGame', projectPath, appid: 'touristappid', privateKey: 'local-build-only',
        attr: async () => ({ ...ci.DefaultProjectAttr, gameApp: true })
      })
      const zip = path.join(out, `checkers-game-${version}-local.zip`)
      const result = await ci.getCompiledResult({ project, setting: { es6: true } }, zip)
      const sounds = fs.readdirSync(path.join(projectPath, 'sounds'))
        .filter(name => name.endsWith('.mp3')).map(name => 'sounds/' + name)
      for (const file of ['game.js', 'game.json', 'icon.png', 'home.png', 'board.js', 'board-art.js', 'motion.js', 'sound.js', ...sounds,
                          'workers/engine.js', 'checkers.wasm']) {
        if (!result[file]) throw new Error(`编译包缺失 ${file}`)
      }
      if (!fs.readFileSync(path.join(projectPath, 'checkers.wasm')).equals(result['checkers.wasm'])) {
        throw new Error('编译包中的 WASM 与测试版本不一致。')
      }
      const config = JSON.parse(result['game.json'])
      if (config.__warning__) console.warn('miniprogram-ci 配置警告', config.__warning__)
      if (config.iOSHighPerformance !== true) {
        throw new Error('编译包未保留 iOS 高性能模式配置。')
      }
      console.log('已完成本地编译检查，未上传。', zip)
      return
    }
    await upload(ci, new ci.Project({ type: 'miniGame', projectPath, ...account }), version)
  } finally {
    process.chdir(previousDir)
    fs.rmSync(build, { recursive: true, force: true })
  }
}

if (require.main === module) {
  main().then(() => process.exit(0), error => {
    console.error(error.message)
    process.exit(1)
  })
}

module.exports = upload
