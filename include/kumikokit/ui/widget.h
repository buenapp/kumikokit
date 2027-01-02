#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "kumikokit/menu.h"
#include "kumikokit/ui/dialog.h"
#include "kumikokit/ui/root_view.h"
#include "kumikokit/window.h"

namespace kumiko {

class MenuBarView;

// Binds a RootView to a platform Window (Chromium's Widget). The app
// builds its view tree under widget->root() and never implements
// WindowDelegate itself.
class Widget final : public WindowDelegate {
 public:
  static std::unique_ptr<Widget> create(const WindowDesc& desc);
  // Creates an owned native dialog window on top of `owner`.
  static std::unique_ptr<Widget> create_dialog(const WindowDesc& desc,
                                                Widget& owner);
  ~Widget() override;  // unregisters from app::widgets()

  RootView& root() { return root_; }
  Window* window() { return window_.get(); }

  // Adds the window's contents view, kept sized to the client area
  // (below the menu bar when one is set).
  View* set_contents(std::unique_ptr<View> contents);

  // Window menu bar (M8.6): native on win32/macOS/Haiku, owner-drawn
  // in-window bar elsewhere. The contents view shrinks below the
  // owner-drawn bar; native bars live outside the client area.
  void set_menu_bar(std::vector<Menu> menus, MenuHandler handler);
  // Owner-drawn context menu at `at` (window coordinates) on every
  // platform. Dispatches the chosen id to `handler`.
  void show_context_menu(const Menu& menu, Point at, MenuHandler handler);

  // Modal dialog (M8.8): in-window scrim + centered panel on every
  // platform; Tab is trapped inside, Escape closes when cancellable.
  DialogLayer* show_dialog(std::unique_ptr<View> panel,
                           DialogLayer::Options opts =
                               DialogLayer::Options(),
                           std::function<void()> on_closed = {});
  // Prebuilt message/confirm dialog (title, wrapped message,
  // OK[/Cancel]).
  DialogLayer* show_confirm(std::string title, std::string message,
                            ConfirmOptions opts = {});

  void show();
  void close();
  // Consulted before a user close request is accepted, and on Windows for a
  // sign-out or shutdown: true lets the window close or the session end and
  // false keeps it open. On Windows answer immediately: refuse and show any
  // confirmation dialog instead of waiting inside the handler.
  // Widget::close() does not ask.
  void set_on_close_request(std::function<bool()> cb) {
    on_close_request_ = std::move(cb);
  }
  // One-shot callback posted after the native window has been closed
  // (titlebar close, Escape, or Widget::close()). On a Windows session end
  // with a close request handler it runs synchronously before returning.
  void set_on_close(std::function<void()> cb) {
    on_close_ = std::move(cb);
  }
  // Text Windows shows while this window refuses a sign-out or shutdown.
  // Invalid UTF-8 and NUL become U+FFFD; empty uses Windows' own text.
  void set_session_end_block_reason(std::string reason) {
    session_end_block_reason_ = std::move(reason);
  }
  // Optional pre-dispatch key hook (e.g. Escape on a native dialog).
  void set_on_key(std::function<bool(const KeyEvent&)> cb) {
    on_key_hook_ = std::move(cb);
  }
  void set_input_blocked(bool blocked) {
    root_.set_input_blocked(blocked);
  }

  // WindowDelegate
  void on_paint(Canvas& canvas) override;
  void on_resize(Size logical_size) override;
  void on_mouse(const MouseEvent& e) override;
  void on_key(const KeyEvent& e) override;
  DropKind on_drag(const DragInfo& info) override;
  void on_drag_leave() override;
  void on_drop(const DropEvent& event) override;
  bool note_ime_key(const KeyEvent& e) override;
  a11y::Node on_a11y_snapshot() override;
  bool on_a11y_action(uint64_t id, a11y::Action action,
                      std::string_view value, double number) override;
  IMETarget* ime_target() override;
  CursorShape cursor_shape() const override { return root_.cursor_shape(); }
  bool on_close_requested() override;
  bool on_session_end_requested() override;
  std::string session_end_block_reason() override;
  void on_session_ending() override;

 private:
  // Sizes contents_ below the owner-drawn bar (when present).
  void layout_chrome();
  void notify_closed();

  RootView root_;
  std::unique_ptr<Window> window_;
  View* contents_ = nullptr;
  MenuBarView* bar_ = nullptr;
  std::function<void()> on_close_;
  std::function<bool()> on_close_request_;
  std::string session_end_block_reason_;
  std::function<bool(const KeyEvent&)> on_key_hook_;
  std::shared_ptr<char> lifetime_ = std::make_shared<char>(0);
  bool close_notified_ = false;
};

}  // namespace kumiko
