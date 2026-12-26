#include "kumikokit/ui/slider.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/theme.h"
#include "kumikokit/ui/root_view.h"
#include "widget_style.h"

namespace kumiko {

namespace {
constexpr float kTrackH = 5.0f;
constexpr float kThumbW = 13.0f;
constexpr float kThumbH = 19.0f;
}  // namespace

Slider::Slider() = default;

void Slider::set_range(double min_value, double max_value) {
  if (max_value < min_value) std::swap(min_value, max_value);
  min_ = min_value;
  max_ = max_value == min_value ? min_value + 1.0 : max_value;
  set_value(value_);
  a11y::notify(*this, a11y::Change::Value);
}

void Slider::set_value(double value) {
  const double clamped = std::clamp(value, min_, max_);
  if (value_ == clamped) return;
  value_ = clamped;
  a11y::notify(*this, a11y::Change::Value);
  invalidate();
}

void Slider::set_enabled(bool enabled) {
  if (enabled_ == enabled) return;
  enabled_ = enabled;
  if (!enabled_) dragging_ = false;
  a11y::notify(*this, a11y::Change::Enabled);
  invalidate();
}

std::string Slider::a11y_value() const {
  char text[32];
  std::snprintf(text, sizeof(text), "%.6g", value_);
  return text;
}

bool Slider::a11y_range(double* min_value, double* max_value, double* step,
                        double* value) const {
  if (!min_value || !max_value || !step || !value) return false;
  *min_value = min_;
  *max_value = max_;
  *step = step_;
  *value = value_;
  return true;
}

bool Slider::a11y_perform(a11y::Action action, std::string_view value,
                          double number) {
  if (!enabled_) return false;
  const double before = value_;
  if (action == a11y::Action::Increment) {
    set_value(value_ + step_);
  } else if (action == a11y::Action::Decrement) {
    set_value(value_ - step_);
  } else if (action == a11y::Action::SetValue) {
    set_value(number);
  } else {
    return View::a11y_perform(action, value, number);
  }
  if (value_ != before && on_changed_) on_changed_(value_);
  return true;
}

float Slider::value_to_x(double value) const {
  const float w = size().w;
  const float usable = std::max(0.0f, w - 2.0f * kThumbMargin);
  const double t = max_ > min_ ? (value - min_) / (max_ - min_) : 0.0;
  return kThumbMargin + static_cast<float>(t) * usable;
}

double Slider::x_to_value(float x) const {
  const float usable = std::max(1.0f, size().w - 2.0f * kThumbMargin);
  const float t = std::clamp((x - kThumbMargin) / usable, 0.0f, 1.0f);
  double value = min_ + static_cast<double>(t) * (max_ - min_);
  if (step_ > 0.0)
    value = min_ + std::round((value - min_) / step_) * step_;
  return std::clamp(value, min_, max_);
}

void Slider::set_from_x(float x, bool notify) {
  const double before = value_;
  set_value(x_to_value(x));
  if (notify && value_ != before && on_changed_) on_changed_(value_);
}

bool Slider::on_mouse(const MouseEvent& e) {
  if (!enabled_) return false;
  if (e.kind == MouseKind::Down && e.button == MouseButton::Left) {
    dragging_ = true;
    set_from_x(e.pos.x, true);
    return true;
  }
  if (e.kind == MouseKind::Move && dragging_) {
    set_from_x(e.pos.x, true);
    return true;
  }
  if (e.kind == MouseKind::Up && dragging_) {
    dragging_ = false;
    return true;
  }
  return false;
}

bool Slider::on_key(const KeyEvent& e) {
  if (!enabled_ || e.kind != KeyKind::Down) return false;
  const double before = value_;
  switch (e.vk) {
    case kKeyLeft:
    case kKeyDown:
      set_value(value_ - step_ * (e.shift ? 10.0 : 1.0));
      break;
    case kKeyRight:
    case kKeyUp:
      set_value(value_ + step_ * (e.shift ? 10.0 : 1.0));
      break;
    case kKeyHome:
      set_value(min_);
      break;
    case kKeyEnd:
      set_value(max_);
      break;
    default:
      return false;
  }
  if (value_ != before && on_changed_) on_changed_(value_);
  return true;
}

void Slider::on_paint(Canvas& canvas) {
  const ThemeColors& t = Theme::colors();
  const Size s = size();
  const float cy = s.h * 0.5f;
  const float track_x = kThumbMargin;
  const float track_w = std::max(0.0f, s.w - 2.0f * kThumbMargin);
  const Rect track{track_x, cy - kTrackH * 0.5f, track_w, kTrackH};
  if (track.w > 0) {
    canvas.fill_rounded_rect(track, 3.0f,
                             enabled_ ? t.field_border : t.bevel_shadow);
    const Rect inner = track.inset(1.0f);
    const float thumb_x = value_to_x(value_);
    const float fill_w =
        std::clamp(thumb_x - inner.x, 0.0f, std::max(0.0f, inner.w));
    canvas.fill_rounded_rect(inner, 2.0f,
                             enabled_ ? mix(t.button_down, t.panel, 0.4f)
                                      : t.button_disabled);
    if (fill_w > 0.5f) {
      canvas.fill_rounded_rect(
          {inner.x, inner.y, fill_w, inner.h},
          std::min(2.0f, fill_w * 0.5f),
          enabled_ ? t.accent : t.text_disabled);
    }
  }

  const float thumb_x = value_to_x(value_);
  const Rect thumb{thumb_x - kThumbW * 0.5f, cy - kThumbH * 0.5f, kThumbW,
                   kThumbH};
  const bool focused = root() && root()->focused() == this;
  const Color border = !enabled_ ? t.bevel_shadow
                       : focused ? t.accent
                                 : t.control_border;
  canvas.fill_rounded_rect(thumb, 4.0f, border);
  const Rect inner = thumb.inset(1.0f);
  canvas.fill_rounded_rect_gradient(
      inner, 3.0f,
      enabled_ ? mix(t.button, t.bevel_light, 0.6f) : t.button_disabled,
      enabled_ ? t.button : t.button_disabled);
  if (focused) {
    canvas.stroke_rounded_rect(thumb, 4.0f, t.accent, 2.0f);
  }
}

}  // namespace kumiko
