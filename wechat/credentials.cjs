const fs = require('node:fs')
const path = require('node:path')
const root = path.resolve(__dirname, '..')

function fromEnv() {
  if (process.env.WECHAT_GAME_PRIVATE_KEY_PATH) {
    return [process.env.WECHAT_GAME_PRIVATE_KEY_PATH, process.env.WECHAT_GAME_APPID]
  }
  const file = path.join(root, '.env')
  if (!fs.existsSync(file)) return []
  const { parseEnv } = require('node:util')
  if (!parseEnv) throw new Error('读取 .env 需要 Node.js 20.12 及以上版本，也可以直接传入密钥路径。')
  const env = parseEnv(fs.readFileSync(file, 'utf8'))
  return [env.WECHAT_GAME_PRIVATE_KEY_PATH, env.WECHAT_GAME_APPID]
}

module.exports = function credentials(keyArg, idArg) {
  const [keyFile, explicitId] = keyArg ? [keyArg, idArg] : fromEnv()
  if (!keyFile) {
    throw new Error('请在 .env 配置 WECHAT_GAME_APPID 和 WECHAT_GAME_PRIVATE_KEY_PATH。')
  }
  const key = fs.realpathSync(path.resolve(root, keyFile))
  const appid = explicitId || /^private\.(wx[0-9a-f]{16})\.key$/i.exec(path.basename(key))?.[1]
  if (!/^wx[0-9a-f]{16}$/i.test(appid || '')) {
    throw new Error('无法从文件名识别 AppID，请提供对应的 AppID。')
  }
  const inPackage = key.startsWith(fs.realpathSync(path.join(__dirname, 'game')) + path.sep)
  if (!fs.statSync(key).isFile() || inPackage) {
    throw new Error('请选择小游戏打包目录以外的代码上传密钥文件。')
  }
  fs.accessSync(key, fs.constants.R_OK)
  return { appid, privateKeyPath: key }
}
