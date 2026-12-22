#pragma once

// Event-loop embedding for host apps (docs/event-loop-embedding.md):
// Kumiko never owns a loop in embedded mode; the host drives it by
// delegation. The win32 shared-queue seam is implemented; other
// backends follow the same delegation model.

#include <chrono>
#include <optional>
#include <vector>

#include "menu.h"
#include "window.h"

namespace kumiko {

// Returned by embed_init(); valid until app teardown.
struct EmbedSurface {
  // fds the host must poll for readability. XCB/Wayland: the platform
  // connection fd and the post_to_ui wake pipe. win32/Cocoa/Haiku: empty
  // (the host's own dispatch reaches Kumiko implicitly).
  std::vector<int> wait_fds;

  // Drains pending platform events, due timers, and posted tasks; the
  // host calls it when any wait_fd is readable. Null on the zero-fd
  // platforms (the host never calls this there).
  void (*pump)() = nullptr;

  // Nearest LoopCore timer delay from now; the host clamps its wait
  // timeout to it. Null where the native timer primitive fires inside
  // the host loop on its own (win32/Cocoa/Haiku).
  std::optional<std::chrono::milliseconds> (*next_timer_delay)() = nullptr;
};

// Initializes Kumiko against a host-owned loop instead of run().
// Implemented: win32 (shared thread queue). Other backends follow the
// same model; until then this is declared but undefined there, so
// referencing it off-win32 is a link error by design.
EmbedSurface embed_init();

namespace platform::win32 {

// The embedding menu surface: an HMENU bar built from the menu model,
// for the host to SetMenu() on its own window. Item ids pass through
// verbatim to the host's WM_COMMAND, whose dispatch the host owns.
// Defined only in the win32 backend.
void* create_menu_bar(const std::vector<Menu>& menus);
void destroy_menu_bar(void* menu_bar);

// A standalone popup HMENU from a single menu, for the host to show
// with TrackPopupMenu (context menus). Same id pass-through.
void* create_popup_menu(const Menu& menu);

// A child-window Kumiko surface (same paint/input/a11y pipeline as a
// top-level Window) for embedding native chrome regions inside a host
// HWND. The host owns geometry and lifetime; the view never affects
// app quit.
class EmbedView {
 public:
  virtual ~EmbedView() = default;

  // Parent-client coordinates, physical pixels.
  virtual void set_bounds(int x, int y, int w, int h) = 0;
  virtual void invalidate() = 0;  // repaints whole view
  virtual Size client_size() const = 0;  // logical
  virtual float scale_factor() const = 0;
  virtual void* native_handle() const = 0;  // HWND
};

// Creates a visible WS_CHILD surface under parent_hwnd, painting and
// routing input through delegate (a WindowDelegate; only the
// paint/resize/mouse/key/a11y calls are meaningful — no menu, no
// close requests). Null on failure.
std::unique_ptr<EmbedView> create_embed_view(void* parent_hwnd,
                                             WindowDelegate& delegate);

}  // namespace platform::win32

}  // namespace kumiko
