#pragma once

#include <functional>
#include <memory>
#include <utility>

#include "kumikokit/ui/view.h"

namespace kumiko {

enum class SplitOrientation {
  Horizontal,  // first | divider | second (side by side)
  Vertical,    // first over second (stacked)
};

enum class SplitSizing {
  Ratio,        // divider position is stored as a ratio
  FixedFirst,   // first pane keeps fixed_size() px, second takes the rest
  FixedSecond,  // second pane keeps fixed_size() px, first takes the rest
};

// Two panes separated by a draggable divider (chat sidebar + content,
// preferences navigator + detail). The split position is stored as a
// ratio of the main axis so it survives resizes, or as a fixed pane size
// in pixels; per-pane minimum sizes (px) clamp both dragging and layout.
//
// When the minimums do not fit, space is taken in this order:
//   1. The second pane shrinks below its minimum, down to 0.
//   2. The first pane shrinks below its minimum, down to 0.
//   3. The divider strip gets narrower than 6 px, down to the size of
//      the split itself.
// Both panes and the strip always lie inside the split, next to each
// other without gaps, and no size is negative. From the point where the
// first minimum and the strip fit, layout is unchanged. The ratio is not
// changed by a split that is too small.
//
// In fixed modes the fixed size is the wanted size: minimums and a split
// that is too small limit what is shown without changing it, and negative
// or non-finite sizes count as 0. A drag remembers the stored value (the
// fixed size or ratio) on press. A move within 1/64 px of the position
// shown now does nothing; a move within 1/64 px of where the remembered
// value puts the divider with the current size and minimums restores that
// value exactly; any other move stores the new value. The drag callback
// fires once on release when the stored value differs exactly from the
// remembered one. Resizes, minimum changes and set_ratio or set_fixed_*
// calls do not fire it; set_ratio and set_fixed_* during a drag become the
// remembered value.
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
  // first pane, 0..1. Kept while in fixed modes; a fixed size or fixed
  // drag does not change it.
  float ratio() const { return ratio_; }
  // Switches back to Ratio.
  void set_ratio(float r);

  // Switches to FixedFirst/FixedSecond and stores the wanted pane size.
  // Negative and non-finite values count as 0.
  void set_fixed_first(float px);
  void set_fixed_second(float px);
  SplitSizing sizing() const { return sizing_; }
  // Wanted size of the fixed pane, or 0 with Ratio.
  float fixed_size() const {
    return sizing_ == SplitSizing::Ratio ? 0.0f : fixed_size_;
  }

  // Fires once on mouse release when the drag changed the stored value
  // from the one remembered at press. Copied before the call; the callback
  // may replace itself, change sizing or panes, or remove this view.
  void set_on_divider_dragged(std::function<void()> cb) {
    on_divider_dragged_ = std::move(cb);
  }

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
  void set_position(float pos);

  SplitOrientation orientation_;
  View* first_ = nullptr;
  View* second_ = nullptr;
  SplitSizing sizing_ = SplitSizing::Ratio;
  float ratio_ = 0.5f;
  float fixed_size_ = 0;
  float min_first_ = 0;
  float min_second_ = 0;
  bool dragging_ = false;
  bool hovered_ = false;
  float drag_grab_ = 0;  // cursor offset inside the divider strip
  float drag_remembered_value_ = 0;  // stored value at press or last set_*
  std::function<void()> on_divider_dragged_;
};

}  // namespace kumiko
