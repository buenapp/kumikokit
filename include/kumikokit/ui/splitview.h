#pragma once

#include <memory>

#include "kumikokit/ui/view.h"

namespace kumiko {

enum class SplitOrientation {
  Horizontal,  // first | divider | second (side by side)
  Vertical,    // first over second (stacked)
};

// Two panes separated by a draggable divider (chat sidebar + content,
// preferences navigator + detail). The split position is stored as a
// ratio of the main axis so it survives resizes; per-pane minimum sizes
// (px) clamp both dragging and layout.
class SplitView : public View {
 public:
  explicit SplitView(SplitOrientation orientation =
                         SplitOrientation::Horizontal);

  // Takes ownership; returns the raw pointer.
  View* set_first(std::unique_ptr<View> first);
  View* set_second(std::unique_ptr<View> second);
  View* first() const { return first_; }
  View* second() const { return second_; }

  SplitOrientation orientation() const { return orientation_; }

  // Fraction of the main axis (minus the divider strip) given to the
  // first pane, 0..1.
  float ratio() const { return ratio_; }
  void set_ratio(float r);

  // Minimum main-axis extent of each pane in px.
  void set_min_first(float px) { min_first_ = px; layout(); invalidate(); }
  void set_min_second(float px) { min_second_ = px; layout(); invalidate(); }
  float min_first() const { return min_first_; }
  float min_second() const { return min_second_; }

  // Main-axis coordinate where the divider hit strip begins (px).
  float divider_position() const;
  // Draggable strip in view-local coordinates (painted chrome with a
  // centered 1px line, widened to 2px while dragging).
  Rect divider_rect() const;

  void layout() override;
  void on_paint(Canvas& canvas) override;
  bool on_mouse(const MouseEvent& e) override;
  CursorShape cursor_shape() const override;

 private:
  static constexpr float kDividerHit = 6;  // px, along the main axis

  float main_extent() const;
  // Clamps a candidate first-pane extent to the pane minimums.
  float clamp_position(float pos) const;
  void set_position(float pos);

  SplitOrientation orientation_;
  View* first_ = nullptr;
  View* second_ = nullptr;
  float ratio_ = 0.5f;
  float min_first_ = 0;
  float min_second_ = 0;
  bool dragging_ = false;
  bool hovered_ = false;
  float drag_grab_ = 0;  // cursor offset inside the divider strip
};

}  // namespace kumiko
