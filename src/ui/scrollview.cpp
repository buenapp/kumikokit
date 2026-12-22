#include "kumikokit/ui/scrollview.h"

#include <algorithm>

#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/theme.h"

namespace kumiko {

ScrollView::ScrollView() = default;

View* ScrollView::set_contents(std::unique_ptr<View> contents) {
  if (contents_) remove_child(contents_);
  contents_ = add_child(std::move(contents));
  update_content_bounds();
  return contents_;
}

float ScrollView::max_scroll() const {
  if (!contents_) return 0;
  return std::max(0.0f, contents_->size().h - size().h);
}

void ScrollView::set_scroll_offset(float offset) {
  const float clamped = std::clamp(offset, 0.0f, max_scroll());
  if (clamped == scroll_offset_) return;
  scroll_offset_ = clamped;
  update_content_bounds();
  if (on_scrolled_) on_scrolled_(scroll_offset_);
  invalidate();
}

void ScrollView::layout() {
  update_content_bounds();
  View::layout();
}

void ScrollView::update_content_bounds() {
  if (!contents_) return;
  const float w = size().w;
  float content_w = w - kScrollbarWidth;  // provisional strip
  if (content_w < 0) content_w = w;
  float content_h = contents_->preferred_height_for_width(content_w);
  const bool scrollable_now = content_h > size().h;
  if (!scrollable_now) {
    content_w = w;  // no strip needed
    content_h = std::max(size().h, content_h);
  }
  scroll_offset_ =
      std::clamp(scroll_offset_, 0.0f,
                 std::max(0.0f, content_h - size().h));
  // set_bounds runs the content's layout pass when anything changed.
  contents_->set_bounds({0, -scroll_offset_, content_w, content_h});
}

Rect ScrollView::scrollbar_track_rect() const {
  if (!scrollable()) return {};
  return {size().w - kScrollbarWidth, 0, kScrollbarWidth, size().h};
}

Rect ScrollView::scrollbar_thumb_rect() const {
  const Rect track = scrollbar_track_rect();
  if (track.w == 0 || !contents_) return {};
  const float content_h = contents_->size().h;
  const float view_h = size().h;
  float thumb_h = track.h * view_h / content_h;
  thumb_h = std::clamp(thumb_h, std::min(24.0f, track.h), track.h);
  const float travel = track.h - thumb_h;
  const float t = max_scroll() > 0 ? scroll_offset_ / max_scroll() : 0;
  return {track.x, track.y + travel * t, track.w, thumb_h};
}

void ScrollView::on_paint(Canvas& canvas) {
  const ThemeColors& tc = Theme::colors();
  const Size s = size();
  canvas.fill_rect({0, 0, s.w, s.h},
                   background_ ? *background_ : tc.panel);
  if (!scrollable()) return;
  const Rect track = scrollbar_track_rect();
  canvas.fill_rect(track, mix(tc.chrome, tc.panel, 0.35f));
  canvas.stroke_line({track.x + 0.5f, track.y},
                     {track.x + 0.5f, track.bottom()}, tc.bevel_shadow, 1.0f);
  const Rect thumb = scrollbar_thumb_rect().inset(2.0f);
  if (thumb.w > 1 && thumb.h > 1) {
    canvas.fill_rounded_rect(thumb, 3.0f, tc.control_border);
    canvas.fill_rounded_rect_gradient(
        thumb.inset(1.0f), 2.0f, mix(tc.button, tc.bevel_light, 0.55f),
        tc.button);
  }
}

bool ScrollView::on_mouse(const MouseEvent& e) {
  if (e.kind == MouseKind::Wheel) {
    if (!scrollable()) return false;
    const float before = scroll_offset_;
    scroll_by(-e.wheel_delta * kWheelLinePx);
    // At the end in the scroll direction: let the event bubble to an
    // outer scroll view.
    return scroll_offset_ != before ||
           (e.wheel_delta > 0 ? before > 0 : before < max_scroll());
  }
  if (e.kind == MouseKind::Down && e.button == MouseButton::Left &&
      scrollable()) {
    const Rect thumb = scrollbar_thumb_rect();
    if (thumb.contains(e.pos)) {
      thumb_drag_ = true;
      thumb_drag_grab_y_ = e.pos.y - thumb.y;
      thumb_drag_start_off_ = scroll_offset_;
      return true;
    }
    const Rect track = scrollbar_track_rect();
    if (track.contains(e.pos)) {
      scroll_by(e.pos.y < thumb.y ? -size().h : size().h);
      return true;
    }
    return false;
  }
  if (e.kind == MouseKind::Move && thumb_drag_) {
    const Rect track = scrollbar_track_rect();
    const float thumb_h = scrollbar_thumb_rect().h;
    const float travel = track.h - thumb_h;
    if (travel > 0) {
      const float y = e.pos.y - thumb_drag_grab_y_ - track.y;
      set_scroll_offset(max_scroll() * y / travel);
    }
    return true;
  }
  if (e.kind == MouseKind::Up && thumb_drag_) {
    thumb_drag_ = false;
    return true;
  }
  return false;
}

}  // namespace kumiko
