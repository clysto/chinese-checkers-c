# 口袋跳棋

## 微信名称与图标

小程序导航栏和小游戏标题均使用「口袋跳棋」。在[微信公众平台的基本信息设置](https://developers.weixin.qq.com/minigame/introduction/guide/name.html)中填写同名并上传[头像 PNG](branding/icon.png)。账号名称和头像由平台单独管理。

[图标源文件](branding/icon.svg)使用纯 SVG 路径和渐变。[512 像素版](branding/icon.png)与[144 像素版](branding/icon-144.png)均由该文件导出。小游戏使用 144 像素版绘制标题栏图标。

## 本地构建与测试

在项目根目录执行以下命令。构建需要 Zig，本机测试用的是 Zig 0.17.1。第二条命令用 Node.js 18 以上版本运行，包含三次 AI 搜索，约需 15 秒。

```sh
sh wechat/build.sh
node wechat/test.cjs
```

## 命令行真机预览

无需安装微信开发者工具。使用测试号登录[微信公众平台](https://mp.weixin.qq.com/)，检查「管理 → 开发管理 → 开发设置 → 小程序代码上传」能否生成代码上传密钥。[官方 CI](https://developers.weixin.qq.com/miniprogram/dev/devtools/ci.html) 预览需要与 AppID 配套的上传密钥。若开启了 IP 白名单，需允许当前网络的出口 IP。

将下载的 `.key` 文件保存在仓库外。可在仓库根目录的 `.env` 中配置 AppID 和密钥的绝对路径。Git 会忽略这个文件。使用 Node.js 20.12 及以上版本时，预览脚本会自动读取配置。

```dotenv
WECHAT_APPID=wx0123456789abcdef
WECHAT_PRIVATE_KEY_PATH=/path/to/private.wx0123456789abcdef.key
```

```sh
node wechat/preview.cjs miniprogram
```

脚本会重新编译 WASM，按需通过 npm 下载并缓存 `miniprogram-ci` 及其依赖，调用 `preview` 将预览包发送到微信。成功后用测试号对应的微信扫描 `build-wechat/miniprogram-preview.jpg`。这一步不会提交审核或发布。

- 也可以在命令后直接追加密钥路径和可选的 AppID，优先于环境变量及 `.env`。省略 AppID 时从 `private.<AppID>.key` 文件名读取。
- 小游戏使用单独的 `WECHAT_GAME_APPID` 和 `WECHAT_GAME_PRIVATE_KEY_PATH`。运行 `node wechat/preview.cjs game`，扫码文件为 `build-wechat/game-preview.jpg`。
- 如测试号后台没有生成密钥的权限，仅有 AppID 或 AppSecret 无法走这条 CI 预览流程。仍可运行上面的本地测试。

## 上传小游戏开发版本

使用[正式小游戏账号](https://developers.weixin.qq.com/minigame/introduction/guide/type.html)。在仓库根目录的 `.env` 增加两行，保留原有普通小程序配置。

```dotenv
WECHAT_GAME_APPID=wx0123456789abcdef
WECHAT_GAME_PRIVATE_KEY_PATH=/path/to/private.wx0123456789abcdef.key
```

| 命令 | 作用 |
| --- | --- |
| `node wechat/upload.cjs 1.0.0 --check` | 不读取账号密钥，运行测试并用微信 CI 生成本地检查包 `build-wechat/checkers-game-1.0.0-local.zip` |
| `node wechat/preview.cjs game` | 生成小游戏真机预览码 |
| `node wechat/upload.cjs 1.0.0` | 重新构建并测试，向微信核验小游戏账号，上传到「版本管理 → 开发版本」 |

脚本通过 npm 按需加载 `miniprogram-ci`。编译器可能联网获取文件扩展名白名单。上传命令只使用小游戏配置，微信返回测试号、非小游戏或未确认身份时会停止。上传完成后，还需在[微信公众平台](https://mp.weixin.qq.com/)提交[版本审核](https://developers.weixin.qq.com/minigame/introduction/guide/bbsh.html)，按后台要求完成[备案](https://developers.weixin.qq.com/minigame/introduction/guide/nrjs.html)并发布。参见[小游戏接入指南](https://developers.weixin.qq.com/minigame/introduction/guide/index.html)和[提审说明草稿](./review.md)。

## 项目目录

普通构建会在本地生成两个项目。

| 导入目录 | 用途 |
| --- | --- |
| `build-wechat/game` | 微信小游戏，适合发布人机对局 |
| `build-wechat/miniprogram` | 普通小程序，用于验证页面嵌入和引擎调用 |

初次生成的项目使用 `touristappid` 占位。命令行预览会单独传入 AppID，无需修改文件。普通构建保留已生成的 `project.config.json`。代码改动请放在 `wechat/`，构建会重新复制页面、Worker 和引擎。

建议使用当前稳定版基础库。微信从基础库 2.15.0 开始支持在 Worker 内运行 WXWebAssembly。按[小程序文档](https://developers.weixin.qq.com/miniprogram/dev/framework/performance/wasm.html)和[小游戏文档](https://developers.weixin.qq.com/minigame/dev/guide/performance/perf-webassembly.html)的要求，`checkers.wasm` 放在包根目录，`workers/` 内只放 JS。正式发布游戏前请核对[微信平台运营规范第 3.1 节](https://developers.weixin.qq.com/miniprogram/product/index.html)的游戏类目要求。

## 运行方式

- 首次进入默认执红。点「重新开始」可选执红先手或执绿后手，取消会保留原局。己方棋子始终朝下，选绿时 AI 执红先走。
- 点自己的棋子显示金色合法落点，点落点完成走棋。悔棋退回到你上一次走棋前，执绿时会保留 AI 的开局。AI 思考时也可以重新开始。
- `engine.c` 将项目原有的棋规、搜索和残局代码导出为整数接口。Zig 编译成 WASI reactor，Worker 提供时钟和单线程下的 `sched_yield`，并在首次调用前执行一次 `_initialize()`。
- `worker.js` 持有整盘棋及历史记录，搜索使用一个线程，每步限时 5 秒，最大深度 24。置换表与五步残局表沿用桌面源码中的定义，分别为 32 MiB 和 4 MiB。它们在运行时分配，不会给代码包增加 36 MiB。
- `board.js` 在主线程使用 Canvas 2D 绘制棋盘、响应触摸。两个入口共用同一份引擎和棋盘，均无需 raylib 或网络服务。

## 验证

`test.cjs` 使用 Node 的 WebAssembly 实例执行打包后的 Worker，校验两个入口的公共文件一致、非法走法、双方先后手、悔棋、三次重复和重新选边。测试还模拟了重新开始时旧 AI 结果延迟抵达的情况。手机上还需检查首次加载、屏幕适配、触摸坐标和搜索耗时。
