const fs = require('node:fs')
const path = require('node:path')
const root = path.resolve(__dirname, '..')

function fromEnv(target) {
  const prefix = target === 'game' ? 'WECHAT_GAME' : 'WECHAT'
  const key = prefix + '_PRIVATE_KEY_PATH'
  const id = prefix + '_APPID'
  if (process.env[key]) return [process.env[key], process.env[id]]
  const file = path.join(root, '.env')
  if (!fs.existsSync(file)) return []
  const { parseEnv } = require('node:util')
  if (!parseEnv) throw new Error('读取 .env 需要 Node.js 20.12 及以上版本，也可以直接传入密钥路径。')
  const env = parseEnv(fs.readFileSync(file, 'utf8'))
  return [env[key], env[id]]
}

module.exports = function credentials(target, keyArg, idArg) {
  const [keyFile, explicitId] = keyArg ? [keyArg, idArg] : fromEnv(target)
  if (!keyFile) {
    const prefix = target === 'game' ? 'WECHAT_GAME' : 'WECHAT'
    throw new Error(`请在 .env 配置 ${prefix}_APPID 和 ${prefix}_PRIVATE_KEY_PATH。`)
  }
  const key = fs.realpathSync(path.resolve(root, keyFile))
  const appid = explicitId || /^private\.(wx[0-9a-f]{16})\.key$/i.exec(path.basename(key))?.[1]
  if (!/^wx[0-9a-f]{16}$/i.test(appid || '')) {
    throw new Error('无法从文件名识别 AppID，请提供对应的 AppID。')
  }
  // Only the two client source directories are recursively copied by build.sh.
  const inPackage = ['game', 'miniprogram'].some(dir =>
    key.startsWith(fs.realpathSync(path.join(__dirname, dir)) + path.sep))
  if (!fs.statSync(key).isFile() || inPackage) {
    throw new Error('请选择小程序和小游戏打包目录以外的代码上传密钥文件。')
  }
  fs.accessSync(key, fs.constants.R_OK)
  return { appid, privateKeyPath: key }
}
