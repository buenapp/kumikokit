#include "kumikokit/ui/scrollview.h"

#include <algorithm>
#include <cmath>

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

void ScrollView::scroll_to_bottom() {
  bottom_request_ = true;
  const float target = max_scroll();
  if (target == scroll_offset_) {
    // The content may have estimated rows below the provisional end.
    update_content_bounds();
  } else {
    set_scroll_offset(target);
  }
  bottom_request_ = false;
}

bool ScrollView::take_bottom_scroll_request() {
  const bool requested = bottom_request_;
  bottom_request_ = false;
  return requested;
}

void ScrollView::set_scrollbar_width(float width) {
  width = std::max(0.0f, width);
  if (scrollbar_width_ == width) return;
  scrollbar_width_ = width;
  update_content_bounds();
  invalidate();
}

void ScrollView::set_scrollbar_track_color(Color color) {
  scrollbar_track_color_ = color;
  invalidate();
}

void ScrollView::set_scrollbar_track_edge_color(Color color) {
  scrollbar_track_edge_color_ = color;
  invalidate();
}

void ScrollView::set_scrollbar_thumb_color(Color color) {
  scrollbar_thumb_color_ = color;
  invalidate();
}

void ScrollView::set_scrollbar_colors(Color track, Color thumb) {
  scrollbar_track_color_ = track;
  scrollbar_thumb_color_ = thumb;
  invalidate();
}

void ScrollView::layout() {
  update_content_bounds();
  View::layout();
}

void ScrollView::update_content_bounds() {
  if (!contents_) return;
  const float vw = size().w;
  const float vh = size().h;
  float strip_w = vw - scrollbar_width_;
  if (strip_w < 0.0f) strip_w = vw;
  const bool has_strip = strip_w < vw;

  const bool last_valid =
      last_layout_w_ >= 0.0f && last_layout_h_ >= 0.0f;
  const float old_vw = last_valid ? last_layout_w_ : vw;
  const float old_vh = last_valid ? last_layout_h_ : vh;
  const float old_scroll = scroll_offset_;
  const float old_max =
      std::max(0.0f, contents_->size().h - old_vh);
  const bool viewport_changed =
      last_valid && (old_vw != vw || old_vh != vh);
  if (viewport_changed)
    contents_->prepare_scroll_viewport({old_vw, old_vh}, {vw, vh});
  // Decide the old bottom state once, against the viewport the last layout
  // had, before any preferred-height probe can touch the content.
  const bool pin_bottom =
      viewport_changed && contents_->keeps_scroll_at_bottom() &&
      old_scroll >= old_max - 0.5f;

  auto read_pref = [&](float width) {
    return contents_->preferred_height_for_width(width);
  };

  // Reuse the settled width while the viewport width is unchanged. This
  // keeps a height-only change from re-probing a width the content is not
  // laid out at, which would discard measured row heights.
  bool state_ok = last_layout_w_ == vw && last_layout_h_ >= 0.0f;
  if (state_ok) {
    const float expected_w =
        has_strip && !chosen_full_ ? strip_w : vw;
    if (contents_->size().w != expected_w) state_ok = false;
  }

  bool chosen_full = chosen_full_;
  float final_pref = chosen_pref_h_;
  bool alt_valid = false;
  float alt_pref = 0.0f;

  if (!has_strip) {
    chosen_full = true;
    final_pref = read_pref(vw);
  } else if (state_ok) {
    const float current_w = chosen_full_ ? vw : strip_w;
    const float pref = read_pref(current_w);
    if (std::fabs(pref - chosen_pref_h_) > 0.01f) alt_pref_valid_ = false;
    alt_valid = alt_pref_valid_;
    alt_pref = alt_pref_h_;
    if (chosen_full_) {
      if (pref <= vh + 0.001f) {
        chosen_full = true;
        final_pref = pref;
        alt_valid = false;
      } else {
        chosen_full = false;
        final_pref = read_pref(strip_w);
        alt_valid = true;
        alt_pref = pref;
      }
    } else if (pref <= vh + 0.001f) {
      float full_pref = alt_pref;
      bool probed_full = false;
      if (!alt_valid) {
        full_pref = read_pref(vw);
        probed_full = true;
        alt_valid = true;
        alt_pref = full_pref;
      }
      if (full_pref <= vh + 0.001f) {
        if (!probed_full) full_pref = read_pref(vw);
        chosen_full = true;
        final_pref = full_pref;
        alt_valid = false;
      } else {
        final_pref = probed_full ? read_pref(strip_w) : pref;
        chosen_full = false;
      }
    } else if (alt_valid && alt_pref <= vh + 0.001f) {
      // The cached full-width measurement fits the new viewport even
      // though the strip width still overflows.
      chosen_full = true;
      final_pref = read_pref(vw);
      alt_valid = false;
    } else {
      chosen_full = false;
      final_pref = pref;
    }
  } else {
    // Fresh viewport width: probe the strip width first, then the full
    // width only when the strip width fits. When full overflows, settle
    // on the strip width and restore the content to it rather than
    // oscillating between the two widths.
    const float strip_pref = read_pref(strip_w);
    if (strip_pref <= vh + 0.001f) {
      const float full_pref = read_pref(vw);
      if (full_pref <= vh + 0.001f) {
        chosen_full = true;
        final_pref = full_pref;
      } else {
        chosen_full = false;
        final_pref = read_pref(strip_w);
        alt_valid = true;
        alt_pref = full_pref;
      }
    } else {
      chosen_full = false;
      final_pref = strip_pref;
    }
  }

  float content_w = has_strip && !chosen_full ? strip_w : vw;
  final_pref =
      contents_->prepare_height_for_width(content_w, vh);
  if (chosen_full && has_strip && final_pref > vh + 0.001f) {
    // Measuring at the chosen full width pushed it past the viewport.
    chosen_full = false;
    content_w = strip_w;
    final_pref = contents_->prepare_height_for_width(content_w, vh);
    alt_valid = false;
  }

  last_layout_w_ = final_pref > 0.0f ? vw : -1.0f;
  last_layout_h_ = vh;
  chosen_full_ = chosen_full;
  chosen_pref_h_ = final_pref;
  alt_pref_valid_ = alt_valid;
  alt_pref_h_ = alt_pref;

  const float content_h = std::max(vh, final_pref);
  const float new_max = std::max(0.0f, content_h - vh);
  scroll_offset_ =
      pin_bottom ? new_max : std::clamp(old_scroll, 0.0f, new_max);

  const Rect new_bounds{0, -scroll_offset_, content_w, content_h};
  const Rect& old_bounds = contents_->bounds();
  const bool bounds_changed =
      old_bounds.x != new_bounds.x || old_bounds.y != new_bounds.y ||
      old_bounds.w != new_bounds.w || old_bounds.h != new_bounds.h;
  if (bounds_changed) {
    contents_->set_bounds(new_bounds);
  } else {
    // The content may have been probed at another width or height; make
    // sure it lays out at the bounds it really has.
    contents_->layout();
  }
}

Rect ScrollView::scrollbar_track_rect() const {
  if (!scrollable() || scrollbar_width_ <= 0.0f) return {};
  return {size().w - scrollbar_width_, 0, scrollbar_width_, size().h};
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
  if (!scrollable() || scrollbar_width_ <= 0.0f) return;
  const Rect track = scrollbar_track_rect();
  const Color track_fill =
      scrollbar_track_color_.value_or(mix(tc.chrome, tc.panel, 0.35f));
  const Color track_edge = scrollbar_track_edge_color_.value_or(
      scrollbar_track_color_
          ? mix(*scrollbar_track_color_, tc.bevel_shadow, 0.35f)
          : tc.bevel_shadow);
  canvas.fill_rect(track, track_fill);
  canvas.stroke_line({track.x + 0.5f, track.y},
                     {track.x + 0.5f, track.bottom()}, track_edge, 1.0f);
  const Rect thumb = scrollbar_thumb_rect().inset(2.0f);
  if (thumb.w > 1 && thumb.h > 1) {
    const Color thumb_border =
        scrollbar_thumb_color_.value_or(tc.control_border);
    const Color thumb_top =
        scrollbar_thumb_color_.value_or(
            mix(tc.button, tc.bevel_light, 0.55f));
    const Color thumb_bottom = scrollbar_thumb_color_.value_or(tc.button);
    canvas.fill_rounded_rect(thumb, 3.0f, thumb_border);
    canvas.fill_rounded_rect_gradient(thumb.inset(1.0f), 2.0f, thumb_top,
                                      thumb_bottom);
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
      const float maximum = max_scroll();
      const bool at_bottom = y >= travel - 0.001f ||
                             maximum * y / travel >= maximum - 0.001f;
      bottom_request_ = at_bottom;
      const float before = scroll_offset_;
      set_scroll_offset(maximum * y / travel);
      if (bottom_request_) {
        if (scroll_offset_ == before) update_content_bounds();
        bottom_request_ = false;
      }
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
