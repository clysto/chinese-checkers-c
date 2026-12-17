/* Manual reference counting. CMake must not pass -fobjc-arc. */
#import <Cocoa/Cocoa.h>

#include "macos_resize.h"

static macos_resize_fn g_cb = NULL;
static id g_observer = nil;

@interface CCResizeObserver : NSObject
- (void)windowDidResize:(NSNotification *)note;
@end

@implementation CCResizeObserver

- (void)windowDidResize:(NSNotification *)note
{
  /* AppKit can deliver another resize notice from inside [NSOpenGLContext
   * update] or while we swap buffers. Drop the nested call. */
  static BOOL in_resize_redraw = NO;
  if (in_resize_redraw || g_cb == NULL) {
    return;
  }

  id obj = [note object];
  if (obj == nil || ![obj isKindOfClass:[NSWindow class]]) {
    return;
  }
  NSWindow *window = (NSWindow *)obj;
  NSView *view = [window contentView];

  in_resize_redraw = YES;

  /* GLFW's delegate also updates the context, but observer order is not
   * guaranteed when raylib is a dylib. Update again so the drawable matches
   * the window before we viewport and swap. NSOpenGLContext is what GLFW
   * still uses; the deprecation warning is not actionable here. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  NSOpenGLContext *ctx = [NSOpenGLContext currentContext];
  if (ctx != nil) {
    [ctx update];
  }
#pragma clang diagnostic pop

  int points_w = 0;
  int points_h = 0;
  int backing_w = 0;
  int backing_h = 0;
  if (view != nil) {
    NSRect bounds = [view bounds];
    NSRect backing = [view convertRectToBacking:bounds];
    /* Truncate points the same way GLFW reports the content size, and round
     * the backing rect so the viewport covers a fractional Retina scale. */
    points_w = (int)bounds.size.width;
    points_h = (int)bounds.size.height;
    backing_w = (int)(backing.size.width + 0.5);
    backing_h = (int)(backing.size.height + 0.5);
  }
  if (backing_w < 1) {
    backing_w = points_w;
  }
  if (backing_h < 1) {
    backing_h = points_h;
  }
  if (points_w >= 1 && points_h >= 1) {
    g_cb(points_w, points_h, backing_w, backing_h);
  }

  in_resize_redraw = NO;
}

@end

static void configure_live_layer(NSView *view) {
  if (view == nil) {
    return;
  }
  /* Default placement scales the previous framebuffer independently on each
   * axis, which is the stretch seen during a drag. Pin the old contents to
   * the top-left until the resize callback paints a real frame. @available
   * keeps -Wunguarded-availability quiet when the deployment target is older
   * than the property. */
  if (@available(macOS 10.13, *)) {
    view.layerContentsPlacement = NSViewLayerContentsPlacementTopLeft;
  }
  if (@available(macOS 10.8, *)) {
    view.layerContentsRedrawPolicy = NSViewLayerContentsRedrawDuringViewResize;
  }
}

int macos_resize_install(void *nswindow, macos_resize_fn cb) {
  if (nswindow == NULL || cb == NULL) {
    return -1;
  }
  NSWindow *window = (NSWindow *)nswindow;
  if (![window isKindOfClass:[NSWindow class]]) {
    return -1;
  }

  macos_resize_uninstall();
  g_cb = cb;
  configure_live_layer([window contentView]);

  g_observer = [[CCResizeObserver alloc] init];
  if (g_observer == nil) {
    g_cb = NULL;
    return -1;
  }
  /* The center does not retain the observer. alloc above is the owning +1,
   * released in macos_resize_uninstall. queue-less selector delivery runs
   * synchronously on this thread, inside the live-resize loop. */
  [[NSNotificationCenter defaultCenter] addObserver:g_observer
                                           selector:@selector(windowDidResize:)
                                               name:NSWindowDidResizeNotification
                                             object:window];
  return 0;
}

void macos_resize_uninstall(void) {
  if (g_observer != nil) {
    [[NSNotificationCenter defaultCenter] removeObserver:g_observer];
    [g_observer release];
    g_observer = nil;
  }
  g_cb = NULL;
}
