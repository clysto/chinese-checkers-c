const createBoard = require('../../board')

Page({
  onReady() {
    this.resize()
  },
  onResize() {
    this.resize()
  },
  resize() {
    wx.createSelectorQuery().in(this).select('#board')
      .fields({ node: true, size: true }).exec(([canvas]) => {
        if (this.closed || !canvas) return
        const info = wx.getWindowInfo ? wx.getWindowInfo() : wx.getSystemInfoSync()
        const bottom = info.safeArea ? Math.max(0, info.screenHeight - info.safeArea.bottom) : 0
        if (!this.board) this.board = createBoard(canvas.node)
        this.board.resize(canvas.width, canvas.height, info.pixelRatio, 0, bottom)
      })
  },
  touchBoard({ touches }) {
    if (!this.board || touches.length !== 1) return
    const t = touches[0]
    this.board.tap(t.x === undefined ? t.clientX : t.x, t.y === undefined ? t.clientY : t.y)
  },
  onUnload() {
    this.closed = true
    if (this.board) this.board.close()
  }
})
