#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "kumikokit/events.h"
#include "kumikokit/ui/view.h"

namespace kumiko {

// Horizontal document tab strip. The application owns the item list: the
// strip never adds, removes or reorders tabs itself. Callbacks only report
// close, add, context-menu and selection requests.
//
// Each tab has a close button while on_close is set; clearing on_close hides
// the close buttons and their a11y elements and gives the title the extra space.
// Setting on_add shows a fixed add (+) button at the right edge; clearing it
// hides the button. A left click on a close button or a middle click on a tab
// reports on_close(index) only when the same mouse button's press and release
// hit the same target of the same tab; moving off cancels it. Right-clicking
// a tab reports on_context(index, point) with point in the strip's root
// window-client coordinates (same space as point_to_root). A context menu is
// mouse-only; no keyboard gesture opens it.
//
// set_items(titles) replaces the list and keeps the selected index (clamped
// to the new list); set_items(titles, selected) changes both at once. Empty
// lists select -1 and out-of-range selections clamp. Neither calls
// on_changed. Hover and scroll positions clamp to the new layout, and a
// selected tab that was visible before a resize or item change stays visible;
// a selection scrolled out of view keeps its position. set_selected is
// app-driven and does not call on_changed; mouse, keyboard and accessibility
// selection changes report on_changed once, and only when the selection
// changes. Any callback may replace the items, delete the strip or delete the
// window.
//
// Tabs reserve bold title width, shrink from their preferred width down to a
// minimum width to fit, and beyond that the strip scrolls horizontally with
// the wheel and small buttons at the ends while the add button stays
// reachable. Selection changes scroll the selected tab into view. Titles are
// shortened with an ellipsis when they do not fit. Colors, focus outline and
// scaling come from the theme and Canvas.
//
// Keyboard: a non-empty strip is one Tab stop; an empty strip is skipped by
// Tab. Left/Right select the previous/next tab (wrapping), Home/End select
// the first/last tab, and Delete asks to close the selected tab through
// on_close. Accessibility exposes the strip as Role::TabGroup with Role::Tab
// children carrying selected state and position, and close, add and scroll
// buttons as separate Role::Button elements. The selected tab is reported
// focused while the strip has focus; if the last tab goes away while the
// strip is focused, the strip itself is reported focused.
class TabStrip : public View {
 public:
  TabStrip();

  void set_items(std::vector<std::string> titles);
  void set_items(std::vector<std::string> titles, int selected);
  int item_count() const { return static_cast<int>(items_.size()); }
  const std::string& title(int index) const;

  int selected() const { return selected_; }
  // App-driven selection; invalid indices are ignored. Does not call
  // on_changed.
  void set_selected(int index);

  void set_accessible_name(std::string name);
  const std::string& accessible_name() const { return accessible_name_; }

  void set_on_add(std::function<void()> cb);
  void set_on_close(std::function<void(int)> cb);
  void set_on_context(std::function<void(int, Point)> cb);
  void set_on_changed(std::function<void(int)> cb);

  // Geometry in strip-local coordinates. Empty when invalid or hidden.
  Rect tab_rect(int index) const;
  Rect close_rect(int index) const;
  Rect add_rect() const;
  Rect scroll_left_rect() const;
  Rect scroll_right_rect() const;
  Rect viewport_rect() const;

  float scroll_offset() const { return scroll_offset_; }
  float max_scroll_offset() const { return max_scroll_; }
  // Clamps to [0, max_scroll_offset()] without moving the selection.
  void set_scroll_offset(float offset);

  bool can_focus() const override { return !items_.empty(); }
  void layout() override;
  void on_paint(Canvas& canvas) override;
  bool on_mouse(const MouseEvent& e) override;
  bool on_key(const KeyEvent& e) override;
  void on_focus() override;
  void on_blur() override;

  bool a11y_exposed() const override { return true; }
  bool a11y_report_focused() const override { return items_.empty(); }
  a11y::Role a11y_role() const override { return a11y::Role::TabGroup; }
  std::string a11y_name() const override;
  std::string a11y_value() const override;
  a11y::Action a11y_actions() const override;
  bool a11y_perform(a11y::Action action, std::string_view value,
                    double number) override;
  void a11y_virtual_children(const RootView& root, Point origin,
                             std::vector<a11y::Node>& out) const override;
  bool a11y_perform_virtual(uint64_t id, a11y::Action action,
                            std::string_view value, double number) override;

 private:
  enum class HitKind { None, Tab, Close, Add, ScrollLeft, ScrollRight };
  struct HitTarget {
    HitKind kind = HitKind::None;
    int index = -1;
  };
  struct PressState {
    HitKind kind = HitKind::None;
    int index = -1;
    MouseButton button = MouseButton::None;
  };

  HitTarget hit_target(Point p) const;
  bool selected_tab_visible() const;
  void update_geometry();
  void ensure_selected_visible();
  void select_from_input(int index);
  void notify_selection_change(int old_selected);
  bool scroll_by(float delta);
  uint64_t tab_virtual_id(int index) const;
  uint64_t close_virtual_id(int index) const;

  std::vector<std::string> items_;
  int selected_ = -1;
  std::string accessible_name_;
  std::function<void(int)> on_changed_;
  std::function<void(int)> on_close_;
  std::function<void()> on_add_;
  std::function<void(int, Point)> on_context_;

  float scroll_offset_ = 0.0f;
  float max_scroll_ = 0.0f;
  bool overflow_ = false;
  Rect viewport_rect_{};
  Rect add_rect_{};
  Rect scroll_left_rect_{};
  Rect scroll_right_rect_{};
  std::vector<Rect> tab_rects_;
  std::vector<Rect> close_rects_;
  HitTarget hover_;
  PressState pressed_;
};

}  // namespace kumiko
