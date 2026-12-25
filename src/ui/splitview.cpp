#include "kumikokit/ui/splitview.h"

#include <algorithm>

#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/theme.h"

namespace kumiko {

SplitView::SplitView(SplitOrientation orientation)
    : orientation_(orientation) {}

View* SplitView::set_first(std::unique_ptr<View> first) {
  if (first_) remove_child(first_);
  first_ = add_child(std::move(first));
  layout();
  return first_;
}

View* SplitView::set_second(std::unique_ptr<View> second) {
  if (second_) remove_child(second_);
  second_ = add_child(std::move(second));
  layout();
  return second_;
}

float SplitView::main_extent() const {
  return orientation_ == SplitOrientation::Horizontal ? size().w : size().h;
}

float SplitView::clamp_position(float pos) const {
  const float avail = main_extent() - kDividerHit;
  if (avail <= 0) return 0;
  const float lo = min_first_;
  const float hi = std::max(lo, avail - min_second_);
  return std::clamp(pos, lo, hi);
}

float SplitView::divider_position() const {
  const float avail = main_extent() - kDividerHit;
  return clamp_position(avail * ratio_);
}

void SplitView::set_position(float pos) {
  const float avail = main_extent() - kDividerHit;
  if (avail <= 0) return;
  const float clamped = clamp_position(pos);
  const float r = clamped / avail;
  if (r == ratio_) return;
  ratio_ = r;
  layout();
  invalidate();
}

void SplitView::set_ratio(float r) {
  ratio_ = std::clamp(r, 0.0f, 1.0f);
  layout();
  invalidate();
}

Rect SplitView::divider_rect() const {
  const float pos = divider_position();
  return orientation_ == SplitOrientation::Horizontal
             ? Rect{pos, 0, kDividerHit, size().h}
             : Rect{0, pos, size().w, kDividerHit};
}

void SplitView::layout() {
  const float pos = divider_position();
  const float end = main_extent();
  if (orientation_ == SplitOrientation::Horizontal) {
    if (first_) first_->set_bounds({0, 0, pos, size().h});
    if (second_)
      second_->set_bounds(
          {pos + kDividerHit, 0, end - pos - kDividerHit, size().h});
  } else {
    if (first_) first_->set_bounds({0, 0, size().w, pos});
    if (second_)
      second_->set_bounds(
          {0, pos + kDividerHit, size().w, end - pos - kDividerHit});
  }
  View::layout();
}

void SplitView::on_paint(Canvas& canvas) {
  const ThemeColors& tc = Theme::colors();
  const Rect strip = divider_rect();
  canvas.fill_rect(strip, tc.chrome);
  // Centered line in the hit strip; widens while dragging.
  const float line = dragging_ ? 2.0f : 1.0f;
  const Color color = dragging_ ? tc.accent : tc.edge;
  if (orientation_ == SplitOrientation::Horizontal) {
    const float cx = strip.x + strip.w / 2;
    canvas.fill_rect({cx - line / 2, strip.y, line, strip.h}, color);
  } else {
    const float cy = strip.y + strip.h / 2;
    canvas.fill_rect({strip.x, cy - line / 2, strip.w, line}, color);
  }
}

CursorShape SplitView::cursor_shape() const {
  if (!(dragging_ || hovered_)) return CursorShape::Default;
  return orientation_ == SplitOrientation::Horizontal
             ? CursorShape::ResizeHorizontal
             : CursorShape::ResizeVertical;
}

bool SplitView::on_mouse(const MouseEvent& e) {
  if (e.kind == MouseKind::Move) {
    if (dragging_) {
      const float p = orientation_ == SplitOrientation::Horizontal ? e.pos.x
                                                                   : e.pos.y;
      set_position(p - drag_grab_);
      return true;
    }
    const bool over = divider_rect().contains(e.pos);
    if (over != hovered_) {
      hovered_ = over;
      invalidate();
    }
    return over;
  }
  if (e.kind == MouseKind::Leave) {
    if (hovered_ && !dragging_) {
      hovered_ = false;
      invalidate();
    }
    return false;
  }
  if (e.kind == MouseKind::Down && e.button == MouseButton::Left &&
      divider_rect().contains(e.pos)) {
    dragging_ = true;
    hovered_ = true;
    drag_grab_ = (orientation_ == SplitOrientation::Horizontal ? e.pos.x
                                                               : e.pos.y) -
                 divider_position();
    invalidate();
    return true;
  }
  if (e.kind == MouseKind::Up && dragging_) {
    dragging_ = false;
    hovered_ = divider_rect().contains(e.pos);
    invalidate();
    return true;
  }
  return false;
}

}  // namespace kumiko
