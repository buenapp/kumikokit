#pragma once

#include <functional>
#include <memory>
#include <optional>

#include "kumikokit/color.h"
#include "kumikokit/ui/view.h"

namespace kumiko {

// Owner-drawn vertical scroll container for a single content view.
//
// The content is laid out at viewport width (minus the scrollbar strip
// when scrollable) and max(viewport, content->preferred_height_for_width)
// height, positioned at y = -scroll_offset. The content width settles
// between the full and strip widths and is reused while the viewport width
// is unchanged, so a height-only change does not re-probe the content at a
// width it is not laid out at. Scroll input: mouse wheel (bubbled by
// RootView, innermost first), scrollbar thumb drag, and track clicks (page
// step). Horizontal scrolling is not supported yet.
class ScrollView : public View {
 public:
  ScrollView();

  // Takes ownership; returns the raw pointer.
  View* set_contents(std::unique_ptr<View> contents);
  View* contents() const { return contents_; }

  float scroll_offset() const { return scroll_offset_; }
  float max_scroll() const;
  // Clamps and repositions; no-op when the offset does not change.
  void set_scroll_offset(float offset);
  void scroll_by(float delta) { set_scroll_offset(scroll_offset_ + delta); }
  void scroll_to_top() { set_scroll_offset(0); }
  void scroll_to_bottom();
  // Consumed by content views that distinguish an explicit bottom request
  // (scroll_to_bottom or a thumb drag to the bottom end) from a small wheel
  // step that merely reaches the current provisional end.
  bool take_bottom_scroll_request();
  bool bottom_scroll_request_pending() const { return bottom_request_; }

  // Fires after the offset changes (programmatic or via input).
  void set_on_scrolled(std::function<void(float)> cb) {
    on_scrolled_ = std::move(cb);
  }
  // Optional viewport background override; defaults to the panel color.
  void set_background(Color color) {
    background_ = color;
    invalidate();
  }
  // Width reserved for the vertical scrollbar strip; default 14.
  void set_scrollbar_width(float width);
  float scrollbar_width() const { return scrollbar_width_; }
  // Optional scrollbar color overrides; unset values follow the active
  // Theme. track_color fills the track, track_edge colors its separator
  // line, thumb_color paints the thumb border and face, and
  // set_scrollbar_colors sets track and thumb together.
  void set_scrollbar_track_color(Color color);
  void set_scrollbar_track_edge_color(Color color);
  void set_scrollbar_thumb_color(Color color);
  void set_scrollbar_colors(Color track, Color thumb);

  void layout() override;
  void on_paint(Canvas& canvas) override;
  bool on_mouse(const MouseEvent& e) override;

  // Test/scrollbar geometry (view-local coordinates).
  Rect scrollbar_track_rect() const;
  Rect scrollbar_thumb_rect() const;

 private:
  static constexpr float kScrollbarWidth = 14;
  static constexpr float kWheelLinePx = 24;

  void update_content_bounds();
  bool scrollable() const { return max_scroll() > 0; }

  View* contents_ = nullptr;
  float scroll_offset_ = 0;
  float last_layout_w_ = -1;
  float last_layout_h_ = -1;
  bool chosen_full_ = false;
  float chosen_pref_h_ = 0;
  bool alt_pref_valid_ = false;
  float alt_pref_h_ = 0;
  bool thumb_drag_ = false;
  float thumb_drag_grab_y_ = 0;   // cursor offset inside the thumb
  float thumb_drag_start_off_ = 0;
  bool bottom_request_ = false;
  std::function<void(float)> on_scrolled_;
  std::optional<Color> background_;
  float scrollbar_width_ = kScrollbarWidth;
  std::optional<Color> scrollbar_track_color_;
  std::optional<Color> scrollbar_track_edge_color_;
  std::optional<Color> scrollbar_thumb_color_;
};

}  // namespace kumiko
