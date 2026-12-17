#ifndef MACOS_RESIZE_H
#define MACOS_RESIZE_H

/* Live-resize hook for the raylib window on macOS.
 *
 * `window` is the NSWindow* returned by GetWindowHandle(). The callback runs
 * on the main thread, synchronously, for every NSWindowDidResizeNotification
 * during a drag. points_* is the content-view size in points (the same unit
 * as GetScreenWidth on macOS). backing_* is that rectangle in pixels from
 * convertRectToBacking:, so a Retina viewport matches the drawable.
 *
 * Returns 0 on success. The .m file is manual reference counting. */
typedef void (*macos_resize_fn)(int points_w, int points_h, int backing_w, int backing_h);

int macos_resize_install(void *window, macos_resize_fn cb);
void macos_resize_uninstall(void);

#endif
