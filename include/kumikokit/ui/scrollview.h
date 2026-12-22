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
// height, positioned at y = -scroll_offset. Scroll input: mouse wheel
// (bubbled by RootView, innermost first), scrollbar thumb drag, and
// track clicks (page step). Horizontal scrolling is not supported yet.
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
  void scroll_to_bottom() { set_scroll_offset(max_scroll()); }

  // Fires after the offset changes (programmatic or via input).
  void set_on_scrolled(std::function<void(float)> cb) {
    on_scrolled_ = std::move(cb);
  }
  // Optional viewport background override; defaults to the panel color.
  void set_background(Color color) {
    background_ = color;
    invalidate();
  }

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
  bool thumb_drag_ = false;
  float thumb_drag_grab_y_ = 0;   // cursor offset inside the thumb
  float thumb_drag_start_off_ = 0;
  std::function<void(float)> on_scrolled_;
  std::optional<Color> background_;
};

}  // namespace kumiko
