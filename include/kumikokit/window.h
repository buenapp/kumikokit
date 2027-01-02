#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "kumikokit/a11y.h"
#include "kumikokit/cursor.h"
#include "kumikokit/drop.h"
#include "kumikokit/events.h"
#include "kumikokit/geometry.h"
#include "kumikokit/ime.h"
#include "kumikokit/menu.h"

namespace kumiko {

class Canvas;

struct WindowDesc {
  std::string title;
  int width = 960;   // logical
  int height = 640;  // logical
  // Optional encoded PNG (typically 64x64) used for the titlebar,
  // taskbar and window-list icon. Backends decode it once at creation.
  std::vector<uint8_t> icon_png;
  // Native dialog window: owned/transient separate OS window with a
  // titlebar and close button, no minimize/maximize, optional modality.
  bool dialog = false;
  bool modal = true;
  uintptr_t owner_handle = 0;  // platform native handle of owner window
};

class WindowDelegate {
 public:
  virtual ~WindowDelegate() = default;

  // on_paint, on_resize, on_key, on_close_requested and the session-end
  // callbacks may close or delete the window. The canvas stays valid until
  // on_paint returns; that frame is then discarded.
  virtual void on_paint(Canvas& canvas) = 0;
  virtual void on_resize(Size /*logical_size*/) {}
  virtual void on_mouse(const MouseEvent& /*e*/) {}
  virtual void on_key(const KeyEvent& /*e*/) {}
  // Drag and drop: on_drag is called for enter and every move with
  // window-local coordinates and returns which offered data the window
  // accepts. on_drag_leave ends a drag without a drop; on_drop runs once
  // after a successful read. Callbacks may close or delete the window.
  virtual DropKind on_drag(const DragInfo& /*info*/) {
    return DropKind::None;
  }
  virtual void on_drag_leave() {}
  virtual void on_drop(const DropEvent& /*event*/) {}
  // Called before a focused input method consumes a key event. Updates the
  // held-Space state and returns true when the Space text inserted for this
  // repeated key belongs to a Space press that moved focus and must drop.
  virtual bool note_ime_key(const KeyEvent& /*e*/) { return false; }
  // Called when the OS accessibility system queries the owner-drawn
  // content; the backend wraps the result in its native window element.
  virtual a11y::Node on_a11y_snapshot() { return {}; }
  // Called by platform accessibility bridges to invoke an action on a
  // node from the most recent snapshot. Returns true when handled.
  virtual bool on_a11y_action(uint64_t /*id*/, a11y::Action /*action*/,
                              std::string_view /*value*/,
                              double /*number*/) {
    return false;
  }
  // IME (M7): the focused text input, or nullptr. The backend drives
  // composition updates through it and polls ime_caret_rect() for
  // candidate-window placement.
  virtual IMETarget* ime_target() { return nullptr; }
  // Pointer shape for the current hover/drag, queried by backends that
  // need it while handling WM_SETCURSOR or enter notifications.
  virtual CursorShape cursor_shape() const { return CursorShape::Default; }
  // Return true to allow the close, false to veto.
  virtual bool on_close_requested() { return true; }
  // Session end (Windows only today): ask whether the session may end
  // without closing the window. Return immediately: refuse and show a
  // dialog rather than wait inside the handler.
  virtual bool on_session_end_requested() { return true; }
  // Session end (Windows only today): reason shown while refusing, read
  // only after on_session_end_requested returns false. Empty uses the
  // platform's own text.
  virtual std::string session_end_block_reason() { return {}; }
  // Session end (Windows only today): the session is ending. Windows may
  // end the process as soon as this returns, so it must not post work.
  virtual void on_session_ending() {}
};

class Window {
 public:
  static std::unique_ptr<Window> create(const WindowDesc& desc,
                                        WindowDelegate& delegate);
  virtual ~Window() = default;

  virtual void show() = 0;
  virtual void close() = 0;
  // Changes the window title. Invalid UTF-8 and embedded NUL bytes become
  // U+FFFD. Safe before show() and after the window has closed.
  virtual void set_title(std::string_view /*title*/) {}
  // Schedules one repaint of the whole client area; calls made before it
  // happens coalesce.
  virtual void invalidate() = 0;
  // Updates the OS pointer shape (default/no-op on backends without
  // cursor support).
  virtual void set_cursor(CursorShape /*shape*/) {}
  virtual Size client_size() const = 0;  // logical
  virtual float scale_factor() const = 0;
  // Platform native window id (HWND / xcb_window_t), 0 when unavailable.
  virtual uintptr_t native_handle() const { return 0; }

  // Menu bar (M8.6): backends with a native bar (win32 HMENU, Cocoa
  // NSMenu, Haiku BMenuBar) return true and install the menus;
  // Widget falls back to the owner-drawn in-window bar otherwise.
  virtual bool supports_native_menu_bar() const { return false; }
  virtual void set_native_menu_bar(std::vector<Menu> /*menus*/,
                                   MenuHandler /*handler*/) {}
};

}  // namespace kumiko
