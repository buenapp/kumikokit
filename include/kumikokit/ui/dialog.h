#pragma once

#include <functional>
#include <memory>
#include <string>

#include "kumikokit/ui/overlay.h"

namespace kumiko {

// In-window modal dialog: a dimming scrim over the whole window with a
// centered panel. Input outside the panel is blocked (modal, no
// dismiss-on-outside-click); Tab traversal is trapped inside the dialog
// (RootView::focus_trap); Escape closes when cancellable. Works on
// every platform — native alert boxes are not used.
class DialogLayer : public OverlayLayer {
 public:
  struct Options {
    Size panel_size{360, 140};
    bool cancellable = true;  // Escape closes
    std::string name;
    std::string description;
  };

  DialogLayer(std::unique_ptr<View> panel, Options opts);

  // Shows a dialog on `root` (sized to the root, panel centered).
  // The returned pointer dies with the dialog.
  static DialogLayer* show(RootView& root, std::unique_ptr<View> panel,
                           Options opts,
                           std::function<void()> on_closed = {});

  View* panel() const { return panel_; }

  void set_accessible_name(std::string name);
  const std::string& accessible_name() const { return opts_.name; }
  void set_accessible_description(std::string description);
  const std::string& accessible_description() const {
    return opts_.description;
  }

  // Recenters the panel when the root changes size.
  void on_root_resized(Size root_size) override;

  bool on_key(const KeyEvent& e) override;

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::Dialog; }
  std::string a11y_name() const override { return opts_.name; }
  std::string a11y_description() const override {
    return opts_.description;
  }
  bool a11y_modal() const override { return true; }

 protected:
  View* hit_content(Point p) override;
  bool dismiss_on_escape() const override { return opts_.cancellable; }
  void on_open(RootView& r) override;
  void on_closing(RootView& r) override;

 private:
  void on_paint(Canvas& c) override;

  View* panel_;
  Options opts_;
  uint64_t prev_trap_ = 0;  // a11y id of the outer dialog's trap, or 0
};

struct ConfirmOptions {
  std::string ok_label = "OK";
  std::string cancel_label;  // empty: OK only (message box)
  // Fires after the dialog closes; true when OK was chosen, false for
  // Cancel and for dismissal with Escape.
  std::function<void(bool)> on_result;
  bool modal = true;  // native dialogs disable the owner window
};

// Prebuilt message/confirm dialog (title, wrapped message, OK[/Cancel]
// buttons) sized to the message.
DialogLayer* show_confirm(RootView& root, std::string title,
                          std::string message, ConfirmOptions opts = {});

class Widget;

// Native top-level confirm dialog: a separate owned OS window with a
// real titlebar, movable and (by default) modal. Returns the dialog
// widget; keep it alive until on_closed fires.
std::unique_ptr<Widget> show_native_confirm(
    Widget& owner, std::string title, std::string message,
    ConfirmOptions opts = {}, std::function<void()> on_closed = {});

}  // namespace kumiko
