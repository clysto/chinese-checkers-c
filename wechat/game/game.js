const createBoard = require('./board')
const board = createBoard(wx.createCanvas(), drawHeader)
let icon, headerY, headerLeft, headerRight

// The Mini Game has no native navigation title. Use the free space beside
// WeChat's menu and leave the status bar and board untouched.
function drawHeader(ctx, homeButton) {
  ctx.save()
  ctx.fillStyle = '#193f3b'
  ctx.textAlign = 'left'
  ctx.textBaseline = 'middle'
  homeButton(() => {
    ctx.beginPath()
    ctx.moveTo(headerLeft + 8, headerY - 6)
    ctx.lineTo(headerLeft + 2, headerY)
    ctx.lineTo(headerLeft + 8, headerY + 6)
    ctx.lineWidth = 2
    ctx.strokeStyle = '#193f3b'
    ctx.stroke()
    ctx.font = '16px "PingFang SC", "Noto Sans SC", sans-serif'
    ctx.fillText('主页', headerLeft + 17, headerY)
  })
  const space = headerRight - headerLeft
  const iconX = headerLeft + (space < 184 ? 62 : 70)
  const showIcon = icon && space >= 172
  if (showIcon) {
    ctx.save()
    ctx.beginPath()
    ctx.arc(iconX + 14, headerY, 14, 0, Math.PI * 2)
    ctx.clip()
    ctx.drawImage(icon, iconX, headerY - 14, 28, 28)
    ctx.restore()
  }
  ctx.font = 'bold 17px "PingFang SC", "Noto Sans SC", sans-serif'
  if (space >= 142) ctx.fillText('口袋跳棋', showIcon ? iconX + 34 : headerLeft + 70, headerY)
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
  if (touches.length !== 1) return board.release()
  const { clientX, clientY } = touches[0]
  if (wx.onTouchEnd) board.press(clientX, clientY)
  else board.tap(clientX, clientY)
})
if (wx.onTouchMove) wx.onTouchMove(({ touches }) => {
  if (touches.length === 1) board.move(touches[0].clientX, touches[0].clientY)
})
if (wx.onTouchEnd) wx.onTouchEnd(({ changedTouches }) => {
  const touch = changedTouches[0]
  if (touch) board.release(touch.clientX, touch.clientY)
  else board.release()
})
if (wx.onTouchCancel) wx.onTouchCancel(() => board.release())
if (wx.onHide) wx.onHide(() => board.release())
