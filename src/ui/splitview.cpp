#include "kumikokit/ui/splitview.h"

#include <algorithm>
#include <cmath>

#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/theme.h"

namespace kumiko {

namespace {

struct SplitGeometry {
  float first = 0.0f;
  float strip = 0.0f;
  float second = 0.0f;
  bool both_minimums_fit = false;
};

// Single main-axis calculation shared by layout, divider geometry, paint
// and mouse handling. See splitview.h for the order in which space is
// taken when the minimums do not fit.
SplitGeometry solve_split(float extent, float requested_first,
                          float min_first, float min_second,
                          float divider_hit) {
  const float total = std::max(0.0f, extent);
  const float m1 = std::max(0.0f, min_first);
  const float m2 = std::max(0.0f, min_second);
  const float avail = total - divider_hit;
  if (avail >= m1) {
    const float hi = std::max(m1, avail - m2);
    const float pos = std::clamp(requested_first, m1, hi);
    return {pos, divider_hit, avail - pos, avail >= m1 + m2};
  }
  if (avail >= 0.0f) return {avail, divider_hit, 0.0f, false};
  return {0.0f, total, 0.0f, false};
}

SplitGeometry split_for_sizing(float extent, SplitSizing sizing, float ratio,
                               float fixed_size, float min_first,
                               float min_second, float divider_hit) {
  const float avail = std::max(0.0f, extent) - divider_hit;
  float requested_first = avail * ratio;
  if (sizing == SplitSizing::FixedFirst) {
    requested_first = fixed_size;
  } else if (sizing == SplitSizing::FixedSecond) {
    requested_first = avail - fixed_size;
  }
  return solve_split(extent, requested_first, min_first, min_second,
                     divider_hit);
}

float clean_fixed_size(float value) {
  return std::isfinite(value) && value > 0.0f ? value : 0.0f;
}

constexpr float kDragTolerance = 1.0f / 64.0f;

}  // namespace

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

float SplitView::divider_position() const {
  return split_for_sizing(main_extent(), sizing_, ratio_, fixed_size_,
                          min_first_, min_second_, kDividerHit)
      .first;
}

void SplitView::set_position(float pos) {
  const float extent = std::max(0.0f, main_extent());
  const SplitGeometry current =
      split_for_sizing(extent, sizing_, ratio_, fixed_size_, min_first_,
                       min_second_, kDividerHit);
  const SplitGeometry next =
      solve_split(extent, pos, min_first_, min_second_, kDividerHit);
  const float avail = extent - kDividerHit;
  if (!next.both_minimums_fit || avail <= 0.0f) return;
  if (std::fabs(next.first - current.first) <= kDragTolerance) return;

  const float remembered_ratio =
      sizing_ == SplitSizing::Ratio ? drag_remembered_value_ : ratio_;
  const float remembered_fixed =
      sizing_ == SplitSizing::Ratio ? fixed_size_ : drag_remembered_value_;
  const SplitGeometry remembered =
      split_for_sizing(extent, sizing_, remembered_ratio, remembered_fixed,
                       min_first_, min_second_, kDividerHit);
  if (std::fabs(next.first - remembered.first) <= kDragTolerance) {
    if (sizing_ == SplitSizing::Ratio) {
      ratio_ = drag_remembered_value_;
    } else {
      fixed_size_ = drag_remembered_value_;
    }
    layout();
    invalidate();
    return;
  }

  switch (sizing_) {
    case SplitSizing::Ratio:
      ratio_ = next.first / avail;
      break;
    case SplitSizing::FixedFirst:
      fixed_size_ = next.first;
      break;
    case SplitSizing::FixedSecond:
      fixed_size_ = next.second;
      break;
  }
  layout();
  invalidate();
}

void SplitView::set_ratio(float r) {
  sizing_ = SplitSizing::Ratio;
  fixed_size_ = 0.0f;
  ratio_ = std::clamp(r, 0.0f, 1.0f);
  if (dragging_) drag_remembered_value_ = ratio_;
  layout();
  invalidate();
}

void SplitView::set_fixed_first(float px) {
  sizing_ = SplitSizing::FixedFirst;
  fixed_size_ = clean_fixed_size(px);
  if (dragging_) drag_remembered_value_ = fixed_size_;
  layout();
  invalidate();
}

void SplitView::set_fixed_second(float px) {
  sizing_ = SplitSizing::FixedSecond;
  fixed_size_ = clean_fixed_size(px);
  if (dragging_) drag_remembered_value_ = fixed_size_;
  layout();
  invalidate();
}

Rect SplitView::divider_rect() const {
  const SplitGeometry parts =
      split_for_sizing(main_extent(), sizing_, ratio_, fixed_size_,
                       min_first_, min_second_, kDividerHit);
  return orientation_ == SplitOrientation::Horizontal
             ? Rect{parts.first, 0, parts.strip, size().h}
             : Rect{0, parts.first, size().w, parts.strip};
}

void SplitView::layout() {
  const SplitGeometry parts =
      split_for_sizing(main_extent(), sizing_, ratio_, fixed_size_,
                       min_first_, min_second_, kDividerHit);
  if (orientation_ == SplitOrientation::Horizontal) {
    if (first_) first_->set_bounds({0, 0, parts.first, size().h});
    if (second_)
      second_->set_bounds(
          {parts.first + parts.strip, 0, parts.second, size().h});
  } else {
    if (first_) first_->set_bounds({0, 0, size().w, parts.first});
    if (second_)
      second_->set_bounds(
          {0, parts.first + parts.strip, size().w, parts.second});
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
    const float shown = divider_position();
    drag_grab_ =
        (orientation_ == SplitOrientation::Horizontal ? e.pos.x : e.pos.y) -
        shown;
    drag_remembered_value_ =
        sizing_ == SplitSizing::Ratio ? ratio_ : fixed_size_;
    invalidate();
    return true;
  }
  if (e.kind == MouseKind::Up && dragging_) {
    dragging_ = false;
    hovered_ = divider_rect().contains(e.pos);
    invalidate();
    const float stored =
        sizing_ == SplitSizing::Ratio ? ratio_ : fixed_size_;
    const bool notify = stored != drag_remembered_value_;
    if (notify) {
      auto callback = on_divider_dragged_;
      if (callback) callback();
    }
    return true;
  }
  return false;
}

}  // namespace kumiko
