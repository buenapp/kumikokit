#include "kumikokit/ui/switch.h"

#include <cmath>

#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/theme.h"
#include "kumikokit/ui/root_view.h"
#include "widget_style.h"

namespace kumiko {

namespace {
constexpr float kTrackW = 36.0f;
constexpr float kTrackH = 18.0f;
constexpr float kLabelX = 44.0f;
constexpr float kFontSize = 12;
}  // namespace

Switch::Switch(std::string label, bool on)
    : label_(std::move(label)), on_(on) {}

void Switch::set_label(std::string label) {
  if (label_ == label) return;
  label_ = std::move(label);
  a11y::notify(*this, a11y::Change::Name);
  invalidate();
}

void Switch::set_on(bool on) {
  if (on_ == on) return;
  on_ = on;
  a11y::notify(*this, a11y::Change::Checked | a11y::Change::Value);
  invalidate();
}

void Switch::set_enabled(bool enabled) {
  if (enabled_ == enabled) return;
  enabled_ = enabled;
  if (!enabled_) hovered_ = false;
  a11y::notify(*this, a11y::Change::Enabled);
  invalidate();
}

void Switch::toggle() {
  if (!enabled_) return;
  on_ = !on_;
  a11y::notify(*this, a11y::Change::Checked | a11y::Change::Value);
  invalidate();
  if (on_toggled_) on_toggled_(on_);
}

bool Switch::a11y_perform(a11y::Action action, std::string_view value,
                          double number) {
  if (action == a11y::Action::Toggle) {
    if (!enabled_) return false;
    toggle();
    return true;
  }
  return View::a11y_perform(action, value, number);
}

bool Switch::on_mouse(const MouseEvent& e) {
  if (!enabled_) return false;
  if (e.kind == MouseKind::Move) {
    if (!hovered_) {
      hovered_ = true;
      invalidate();
    }
    return true;
  }
  if (e.kind == MouseKind::Leave) {
    if (hovered_) {
      hovered_ = false;
      invalidate();
    }
    return true;
  }
  if (e.kind == MouseKind::Down && e.button == MouseButton::Left) {
    toggle();
    return true;
  }
  return false;
}

bool Switch::on_key(const KeyEvent& e) {
  if (!enabled_ || e.kind != KeyKind::Down) return false;
  if (e.vk == kKeySpace || e.vk == kKeyEnter) {
    toggle();
    return true;
  }
  return false;
}

void Switch::on_paint(Canvas& canvas) {
  const ThemeColors& theme = Theme::colors();
  const Size s = size();
  const bool focused = root() && root()->focused() == this;
  const Rect track{2.0f, std::floor((s.h - kTrackH) * 0.5f), kTrackW, kTrackH};
  const float radius = kTrackH * 0.5f;
  const Color border = enabled_ ? (on_ ? theme.accent_strong
                                        : theme.control_border)
                                : theme.bevel_shadow;
  canvas.fill_rounded_rect(track, radius, border);
  const Rect inner = track.inset(1.0f);
  if (on_ && enabled_) {
    canvas.fill_rounded_rect_gradient(inner, radius - 1.0f, theme.accent,
                                      theme.accent_strong);
  } else {
    canvas.fill_rounded_rect_gradient(
        inner, radius - 1.0f,
        enabled_ ? mix(theme.button, theme.bevel_light, 0.45f)
                 : theme.button_disabled,
        enabled_ ? mix(theme.button, theme.panel, 0.35f)
                 : theme.button_disabled);
  }
  if (focused) {
    canvas.stroke_rounded_rect(
        {0.5f, track.y - 1.5f, kTrackW + 3.0f, kTrackH + 3.0f}, radius + 1.5f,
        theme.accent, 1.3f);
  }
  const float knob_d = 12.0f;
  const float knob_x =
      on_ ? track.right() - knob_d - 2.0f : track.x + 2.0f;
  const float knob_y = track.y + (track.h - knob_d) * 0.5f;
  const Point knob_center{knob_x + knob_d * 0.5f, knob_y + knob_d * 0.5f};
  widget_style::fill_circle(canvas, knob_center, knob_d * 0.5f,
                            theme.control_border);
  widget_style::fill_circle(canvas, knob_center, knob_d * 0.5f - 1.0f,
                            enabled_ ? theme.bevel_light : theme.button);
  const float baseline = s.h * 0.5f + kFontSize * 0.35f;
  canvas.draw_text(label_, {kLabelX, baseline}, FontSpec{kFontSize},
                   enabled_ ? theme.text : theme.text_disabled);
}

}  // namespace kumiko
