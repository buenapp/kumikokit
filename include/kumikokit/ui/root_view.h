#pragma once

#include <functional>
#include <vector>

#include "kumikokit/ui/view.h"

namespace kumiko {

struct MouseEvent;
struct KeyEvent;

// Region of the window that needs repainting, in root coordinates.
// `full` covers the whole client area (initial state and resizes).
struct Damage {
  bool full = true;
  std::vector<Rect> rects;
};

// Root of a window's view tree: dispatches paint/mouse/key into the tree
// and owns focus state (Chromium RootView + FocusManager in one class).
// Usable headless (tests) — window coupling lives in kumiko::Widget.
class RootView : public View {
 public:
  RootView();

  RootView* root() override { return this; }

  // Window client size; drives the top-level layout pass.
  void set_size(Size s);
  // Resizes direct root children that track the client area (overlays),
  // then lays out the tree.
  void layout() override;

  // Entry points for the platform layer (window coordinates).
  void dispatch_paint(Canvas& canvas);
  void dispatch_mouse(const MouseEvent& e);
  bool dispatch_key(const KeyEvent& e);
  // Blocks pointer/keyboard input while a modal native dialog is open.
  // Blocking cancels a press in progress: its release will not arrive here.
  void set_input_blocked(bool blocked);
  bool input_blocked() const { return input_blocked_; }

  // Pointer shape for the current hovered view or active mouse grab.
  CursorShape cursor_shape() const override { return cursor_shape_; }
  void set_cursor_callback(std::function<void(CursorShape)> cb) {
    cursor_cb_ = std::move(cb);
  }

  // Focus ------------------------------------------------------------------

  // Pass nullptr to clear focus.
  bool set_focus(View* v);
  View* focused() const { return focused_; }
  // Tab / Shift-Tab order: depth-first over visible can_focus() views.
  // While a focus trap is set (modal dialog), traversal cycles within
  // the trap subtree only.
  void advance_focus(bool reverse);

  // Modal focus trap: unhandled keys fall through to it (the dialog
  // layer's Escape handling) and Tab traversal is confined to its
  // subtree. DialogLayer sets/clears this on open/close.
  void set_focus_trap(View* v) { focus_trap_ = v; }
  View* focus_trap() const { return focus_trap_; }

  // Internal: View destructor reports here so event/focus state never
  // dangles.
  void on_view_removed(View* v);
  // Internal: called before `v` is detached and when it is hidden. Ends the
  // press, hover and focus held in the subtree and tells the views, so none
  // of them comes back pressed or highlighted. May delete `v`.
  void release_subtree(View* v);

  // Marks the whole window damaged.
  void invalidate() override;
  // Marks a root-coordinates rect damaged; overlapping rects merge and
  // the list collapses to its bounding union past kMaxDamageRects.
  void invalidate_rect(const Rect& r);
  // Returns the accumulated damage and resets it to empty.
  Damage take_damage();
  void set_invalidate_callback(std::function<void()> cb);

 private:
  static constexpr size_t kMaxDamageRects = 16;

  void collect_focusable(View* v, std::vector<View*>* out);
  void notify_damage();
  void cancel_press();
  void update_cursor(CursorShape shape);

  View* mouse_target_ = nullptr;  // implicit grab while a button is down
  View* hovered_ = nullptr;
  View* focused_ = nullptr;
  View* focus_trap_ = nullptr;
  int buttons_down_ = 0;
  Damage damage_;
  bool input_blocked_ = false;
  CursorShape cursor_shape_ = CursorShape::Default;
  std::function<void()> invalidate_cb_;
  std::function<void(CursorShape)> cursor_cb_;
};

}  // namespace kumiko
