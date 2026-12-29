#pragma once

#include <functional>
#include <memory>
#include <vector>

#include "kumikokit/ui/view.h"

namespace kumiko {

struct MouseEvent;
struct KeyEvent;

// Region of the window that needs repainting, in whole device pixels at
// the scale of the most recent paint (the canvas attach scale for that
// paint). Damage rects are never mixed across scales: if the next paint
// uses another scale, the whole client area is damaged. `full` covers the
// whole client area (initial state, resizes, and scale changes).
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
  ~RootView() override;

  RootView* root() override { return this; }

  // Window client size; drives the top-level layout pass.
  void set_size(Size s);
  // Resizes direct root children that track the client area (overlays),
  // then lays out the tree.
  void layout() override;

  // Entry points for the platform layer (window coordinates).
  void dispatch_paint(Canvas& canvas);
  void dispatch_mouse(const MouseEvent& e);
  // Internal: redelivers a press that dismissed an overlay to the view
  // underneath. It arrives as a fresh single click while the backend's
  // continuing raw count is kept for later clicks.
  void dispatch_mouse_forwarded(const MouseEvent& e);
  bool dispatch_key(const KeyEvent& e);
  // Restarts click counting for this window when `view` was the last click
  // target: the next button press arrives with click_count 1 and following
  // presses count up from there. Another view target or button also
  // restarts. TextArea calls this when its text is replaced or it loses
  // focus.
  void reset_click_count(const View* view);
  // Called by backends before a focused input method consumes a key event
  // instead of dispatch_key. Updates the held-Space state and returns true
  // for a repeat of a Space press that moved focus, whose inserted Space
  // text must be dropped.
  bool note_ime_key(const KeyEvent& e);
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
  // Marks a view's painted area damaged in device pixels at the scale kept
  // by this Root, using the same per-view translation rounding as painting.
  void invalidate_view(const View& view);
  // Marks a root-logical-coordinates rect damaged at the scale kept by
  // this Root; overlapping rects merge and the list collapses to its
  // bounding union past kMaxDamageRects.
  void invalidate_rect(const Rect& r);
  // Returns the accumulated damage and resets it to empty.
  Damage take_damage();
  void set_invalidate_callback(std::function<void()> cb);

 private:
  static constexpr size_t kMaxDamageRects = 16;

  void collect_focusable(View* v, std::vector<View*>* out);
  void add_device_damage(Rect acc);
  void notify_damage();
  void cancel_press();
  void update_cursor(CursorShape shape);
  bool update_held_space(const KeyEvent& e);
  int click_count_for(const MouseEvent& e, uint64_t target_id);

  View* mouse_target_ = nullptr;  // implicit grab while a button is down
  uint64_t last_click_target_ = 0;
  int last_click_button_ = 0;
  int last_click_raw_ = 0;
  int last_click_delivered_ = 0;
  bool has_click_ = false;
  bool click_reset_ = false;
  View* hovered_ = nullptr;
  View* focused_ = nullptr;
  View* focus_trap_ = nullptr;
  int buttons_down_ = 0;
  Damage damage_;
  double damage_scale_ = 1.0;
  bool input_blocked_ = false;
  // A Space press whose handled Down moved focus (or whose handled Char
  // moved focus) suppresses Space repeats of that press until it ends.
  // dispatch_key uses space_drop_char_ for the pending Char; input methods
  // ask note_ime_key() when insertText delivers the repeat directly.
  bool space_suppress_ = false;
  bool space_drop_char_ = false;
  CursorShape cursor_shape_ = CursorShape::Default;
  std::function<void()> invalidate_cb_;
  std::function<void(CursorShape)> cursor_cb_;
  // Lets dispatch_key notice that a handler deleted this RootView.
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace kumiko
