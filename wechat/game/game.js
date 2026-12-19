const createBoard = require('./board')
const board = createBoard(wx.createCanvas(), drawHeader)
let icon, headerY, headerLeft, headerRight

// The Mini Game has no native navigation title. Use the free space beside
// WeChat's menu and leave the status bar and board untouched.
function drawHeader(ctx) {
  if (headerRight - headerLeft < 116) return
  ctx.save()
  if (icon) {
    ctx.save()
    ctx.beginPath()
    ctx.arc(headerLeft + 16, headerY, 16, 0, Math.PI * 2)
    ctx.clip()
    ctx.drawImage(icon, headerLeft, headerY - 16, 32, 32)
    ctx.restore()
  }
  ctx.fillStyle = '#193f3b'
  ctx.font = 'bold 18px "PingFang SC", "Noto Sans SC", sans-serif'
  ctx.textAlign = 'left'
  ctx.textBaseline = 'middle'
  ctx.fillText('口袋跳棋', headerLeft + (icon ? 40 : 0), headerY)
  ctx.restore()
}

function resize() {
  const info = wx.getWindowInfo ? wx.getWindowInfo() : wx.getSystemInfoSync()
  const menu = wx.getMenuButtonBoundingClientRect()
  const top = menu && menu.bottom ? menu.bottom : info.statusBarHeight + 40
  headerY = top - ((menu && menu.height) || 32) / 2
  headerLeft = ((info.safeArea && info.safeArea.left) || 0) + 18
  headerRight = (menu && menu.left) || info.windowWidth - 100
  const bottom = info.safeArea ? Math.max(0, info.windowHeight - info.safeArea.bottom) : 0
  board.resize(info.windowWidth, info.windowHeight, info.pixelRatio, top, bottom)
}

resize()
const image = wx.createImage()
image.onload = () => {
  icon = image
  board.redraw()
}
image.src = 'icon.png'
wx.onWindowResize(resize)
wx.onTouchStart(({ touches }) => {
  if (touches.length === 1) board.tap(touches[0].clientX, touches[0].clientY)
})
