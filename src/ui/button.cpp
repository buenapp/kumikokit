#include "kumikokit/ui/button.h"

#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/measure.h"
#include "kumikokit/theme.h"
#include "kumikokit/ui/root_view.h"
#include "widget_style.h"

namespace kumiko {

namespace {
constexpr float kFontSize = 12;
constexpr FontSpec kLabelFont{kFontSize};
constexpr float kPadX = 12.0f;
constexpr float kPadY = 5.0f;
}  // namespace

Button::Button(std::string label) : label_(std::move(label)) {}

void Button::set_label(std::string label) {
  if (label_ == label) return;
  label_ = std::move(label);
  a11y::notify(*this, a11y::Change::Name);
  invalidate();
}

void Button::set_enabled(bool enabled) {
  if (enabled_ == enabled) return;
  enabled_ = enabled;
  if (!enabled_) hovered_ = pressed_ = false;
  a11y::notify(*this, a11y::Change::Enabled);
  invalidate();
}

Size Button::preferred_size() const {
  if (label_.empty()) return {2.0f * kPadX, 2.0f * kPadY};
  return {measure_ui_text(label_, kLabelFont) + 2.0f * kPadX,
          ui_line_height(kLabelFont) + 2.0f * kPadY};
}

void Button::click() {
  if (!enabled_ || !on_click_) return;
  const auto cb = on_click_;  // the handler may delete this button
  cb();
}

bool Button::a11y_perform(a11y::Action action, std::string_view value,
                          double number) {
  if (action == a11y::Action::Press) {
    if (!enabled_) return false;
    click();
    return true;
  }
  return View::a11y_perform(action, value, number);
}

bool Button::on_mouse(const MouseEvent& e) {
  if (!enabled_) return false;
  switch (e.kind) {
    case MouseKind::Down:
      if (e.button != MouseButton::Left) return false;
      pressed_ = true;
      invalidate();
      return true;
    case MouseKind::Up: {
      if (!pressed_) return false;
      pressed_ = false;
      bool inside = Rect{0, 0, size().w, size().h}.contains(e.pos);
      invalidate();
      if (inside) click();
      return true;
    }
    case MouseKind::Move:
      if (!hovered_) {
        hovered_ = true;
        invalidate();
      }
      return true;
    case MouseKind::Leave:
      if (hovered_) {
        hovered_ = false;
        invalidate();
      }
      return true;
    case MouseKind::Wheel:
      return false;
  }
  return false;
}

bool Button::on_key(const KeyEvent& e) {
  if (!enabled_ || e.kind != KeyKind::Down) return false;
  if (e.vk == kKeyEnter || e.vk == kKeySpace) {
    click();
    return true;
  }
  return false;
}

void Button::on_paint(Canvas& canvas) {
  const ThemeColors& theme = Theme::colors();
  const Size s = size();
  const bool focused = root() && root()->focused() == this;
  widget_style::paint_button(canvas, {0, 0, s.w, s.h}, enabled_, hovered_,
                             pressed_, focused, default_);
  const float tw = canvas.measure_text(label_, kLabelFont);
  const float baseline = s.h / 2 + kFontSize * 0.35f;
  canvas.draw_text(label_, {(s.w - tw) / 2, baseline}, kLabelFont,
                   enabled_ ? theme.text : theme.text_disabled);
}

}  // namespace kumiko
