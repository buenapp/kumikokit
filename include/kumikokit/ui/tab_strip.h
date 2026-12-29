#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "kumikokit/color.h"
#include "kumikokit/events.h"
#include "kumikokit/ui/view.h"

namespace kumiko {

// Horizontal document tab strip; the application owns the item list and the
// strip only reports close, add, context-menu and selection requests.
//
// Tabs have close buttons while on_close is set and a fixed add (+) button at
// the right edge while on_add is set. A close click (or middle-click on a tab)
// reports on_close(index) only when press and release hit the same tab and
// target; moving off or removing the tab cancels it. Right-click reports
// on_context(index, root_point); no keyboard gesture opens it.
//
// set_items takes titles (unnamed tabs) and set_tabs takes items with optional
// app ids; both keep or set the clamped selected index without calling
// on_changed, and empty lists select -1.
//
// Matching across list replacements:
// - A non-empty id matches the old tab with the same id, keeping its identity,
//   mark, close button and hover/press state across inserts, closes, reorders
//   and title changes; a changed title keeps the mark and reports a name
//   change for the tab and close button.
// - An empty id matches the first unmatched old tab with the exact same title
//   in old order (clearing an app id), keeping identity, mark and close
//   button; duplicate titles match by occurrence order.
// - A titles-only call with equal counts treats each position where both the
//   old tab and new item are unmatched as an in-place rename: identity stays,
//   the mark clears, and a name change is reported. Different counts do not
//   match this way, and an item with an id never takes part.
// - A duplicate id belongs to its first occurrence; later ones are fresh
//   unnamed tabs with no mark, not addressable by that id.
// - Unmatched old tabs disappear, unmatched new items get fresh identities
//   and no mark, and closed identities are never reused.
//
// Hover is recalculated from the last pointer position (Move, Down and Up) on
// every geometry change (list, mark, scroll, resize) and forgotten on Leave;
// the highlight belongs to the pointer, not the tab. A press follows its tab
// and cancels if it disappears, so it never closes a different tab. Fixed add
// and scroll buttons belong to the strip.
//
// Selection is an index and focus stays on the strip; scroll offset clamps and
// a previously visible selected tab stays visible (a scrolled-out selection
// stays put). set_selected is silent; mouse, keyboard and a11y selection
// changes call on_changed once; callbacks may replace items or delete the
// strip, window or themselves.
//
// Marks are optional leading drawings via set_mark(index or id, draw, text):
// MarkDraw receives the 12 DIP box in strip-local coordinates and foreground
// color, and a mark reserves 12 DIP plus a 5 DIP gap in width and title area.
// An empty draw clears mark and text; invalid indices and empty/unknown ids
// are ignored silently. set_mark does not replace items, select or focus, and
// preserves visibility/scroll rules. Non-empty mark text appends ", text" to
// the a11y name, emitting a name change only when it changes (even unfocused).
//
// Tabs shrink from preferred to minimum width before wheel/edge scrolling; the
// add button stays reachable and titles ellipsize. A non-empty strip is one
// Tab stop (empty is skipped); Left/Right wrap, Home/End jump, Delete closes
// via on_close. Accessibility exposes Role::TabGroup, Role::Tab children with
// position/selection and Role::Button close/add/scroll children; tab and close
// a11y ids use a monotonic per-strip slot never reused (app ids are not a11y
// ids), the strip reports its selected tab focused, and an empty focused strip
// reports itself.
class TabStrip : public View {
 public:
  using MarkDraw = std::function<void(Canvas&, const Rect&, Color)>;

  struct Item {
    std::string id;  // app-chosen stable identity; empty means unnamed
    std::string title;
  };

  TabStrip();

  void set_items(std::vector<std::string> titles);
  void set_items(std::vector<std::string> titles, int selected);
  void set_tabs(std::vector<Item> items);
  void set_tabs(std::vector<Item> items, int selected);
  int item_count() const { return static_cast<int>(tabs_.size()); }
  const std::string& title(int index) const;
  // The app-chosen id of the tab at index, or empty when unnamed or invalid.
  const std::string& item_id(int index) const;
  // Position of the tab with the given non-empty app id, or -1.
  int index_of(std::string_view id) const;

  // Sets or replaces the optional mark in front of tab index. Does not
  // replace the list, change selection or take focus. If the selected tab
  // was visible before the call, mark geometry changes keep it visible;
  // otherwise the scroll position stays. An empty draw clears the mark and
  // its text. Invalid indices are ignored.
  void set_mark(int index, MarkDraw draw, std::string text = {});
  // Same as set_mark(index, ...) for the tab carrying `id`. Empty or unknown
  // ids are ignored.
  void set_mark(std::string_view id, MarkDraw draw, std::string text = {});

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

  bool can_focus() const override { return !tabs_.empty(); }
  void layout() override;
  void on_paint(Canvas& canvas) override;
  bool on_mouse(const MouseEvent& e) override;
  bool on_key(const KeyEvent& e) override;
  void on_focus() override;
  void on_blur() override;

  bool a11y_exposed() const override { return true; }
  bool a11y_report_focused() const override { return tabs_.empty(); }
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
    uint64_t slot = ~uint64_t{0};
  };
  struct PressState {
    HitKind kind = HitKind::None;
    uint64_t slot = ~uint64_t{0};
    MouseButton button = MouseButton::None;
  };
  struct TabMark {
    MarkDraw draw;
    std::string text;
  };
  struct Tab {
    uint64_t slot = ~uint64_t{0};
    std::string id;
    std::string title;
    TabMark mark;
  };

  HitTarget hit_target(Point p) const;
  bool selected_tab_visible() const;
  void update_geometry();
  void ensure_selected_visible();
  void select_from_input(int index);
  void notify_selection_change(uint64_t old_selected_slot);
  bool scroll_by(float delta);
  bool has_mark(int index) const;
  bool has_slot(uint64_t slot) const;
  int index_for_slot(uint64_t slot) const;
  uint64_t allocate_tab_slot();
  std::string tab_a11y_name(int index) const;
  uint64_t tab_virtual_id(const Tab& tab) const;
  uint64_t close_virtual_id(const Tab& tab) const;

  std::vector<Tab> tabs_;
  uint64_t next_tab_slot_ = 0;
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
  Point pointer_{};
  bool has_pointer_ = false;
};

}  // namespace kumiko
