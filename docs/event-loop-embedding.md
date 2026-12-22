# Event-loop embedding for host apps

Kumiko can be driven by a host application that already owns its main loop
(for example, a browser engine embedding native chrome widgets). This document
describes the delegation surface; `embed_init()` on Win32 is implemented today,
and the other platforms follow the same shape.

## Problem

Kumiko apps can own the main loop: `kumiko::run()` is a `GetMessage` loop
(Win32), `[NSApp run]` (Cocoa), `be_app->Run()` (Haiku), or the shared kqueue
loop (XCB/Wayland). A host application already owns its loop. How do Kumiko
windows and loop services (`set_timer`, `post_to_ui`) work when Kumiko must
not call `run()`?

## Rejected: Kumiko-owned secondary UI thread

Running Kumiko's loop on its own thread and marshaling via `post_to_ui` fails
on AppKit, which requires NSWindow/NSView work on the main thread; cross-
platform parity is the point of the framework.

## Decision: embed by delegation

Kumiko never owns a loop in embedded mode. Each backend exposes the minimal
surface the host's loop needs; the host drives Kumiko by delegation. The
surface follows the shape of `LoopCore`: a wake channel, a timer deadline
source, and a drain entry point.

```cpp
namespace kumiko {

struct EmbedSurface {
  // fds the host must poll for readability. XCB/Wayland: the platform
  // connection fd and the post_to_ui wake pipe. win32/Cocoa/Haiku:
  // empty (the host loop covers Kumiko implicitly).
  std::vector<int> wait_fds;

  // Drains pending platform events, due timers, and posted tasks.
  void (*pump)();

  // Nearest LoopCore timer delay from now, or null when no timer is armed.
  std::optional<std::chrono::milliseconds> (*next_timer_delay)();
};

// Initializes Kumiko against a host-owned loop instead of run().
EmbedSurface embed_init();

}  // namespace kumiko
```

`include/kumikokit/embed.h` also declares Win32 host surfaces for embedding
native chrome pieces inside a host HWND:

* `platform::win32::create_menu_bar` / `destroy_menu_bar` / `create_popup_menu`
  build HMENU bars and popups from the Kumiko menu model; item ids pass through
  to the host's `WM_COMMAND` handler.
* `platform::win32::create_embed_view` creates a child-window surface with the
  same paint/input/a11y pipeline as a top-level window, for host-owned geometry
  and lifetime.

## Per-platform seams

### Win32
Message queues are per-thread: Kumiko windows created on the host UI thread
are pumped by the host's `GetMessage`/`DispatchMessage`, which routes to
Kumiko's WndProc by HWND. Loop services route through a Kumiko-owned
message-only HWND (`PostMessage` for posted tasks and `SetTimer` for timer
deadlines) so `DispatchMessage` delivers them regardless of who owns the pump.
`embed_init()` on Win32 implements this surface.

### Cocoa
Kumiko windows are NSWindows on the main thread; the host's NSApplication
event dispatch reaches them by window automatically. Loop hooks use
`CFRunLoopTimer` on the main run loop and main-queue dispatch for posted tasks,
so embedding uses the host's `NSApplication` run loop.

### Haiku
Each BWindow has its own looper thread, but that thread only forwards events
and draws finished frames; the `BApplication` thread runs all Kumiko callbacks,
timers, posted tasks and painting. The process-wide `BApplication` belongs to
the host in embedded mode, so its thread is Kumiko's UI thread, and Kumiko's
wake-up and timer messages go to a handler that `embed_init()` adds to it.

### XCB / Wayland
Kumiko owns its display connection. The host registers `wait_fds` (connection
fd + wake pipe) in its own kqueue/epoll/poll set, calls `pump()` on
readability, and clamps timeouts to `next_timer_delay()`. The same drain and
timer logic is shared with the owned kqueue loop; only who calls `kevent()`
differs. Drain before every wait, not only on readability: a client library may
already hold events it read from the socket earlier. The connection fd is
level-triggered.

## Integration notes

* Win32 is the reference implementation: a host UI loop that dispatches all
  thread/window messages can host Kumiko menus and child surfaces without
  changing its message pump.
* On Unix, fd-handoff embedding integrates with the host's poll source (for
  example, a GSource or its X11 poll path).
* Cocoa and Haiku hosts use their native application loop directly.

## Non-goals

* No cross-process embedding (out-of-tree plugins, XEmbed-style).
* No Kumiko-loop-inside-host-thread hybrid: the host always owns the wait;
  Kumiko only supplies fds, deadlines and drain functions.
