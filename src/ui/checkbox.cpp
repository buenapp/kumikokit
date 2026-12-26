#include "kumikokit/ui/checkbox.h"

#include <cmath>

#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/theme.h"
#include "kumikokit/ui/root_view.h"
#include "widget_style.h"

namespace kumiko {

namespace {
constexpr float kBox = 15.0f;
constexpr float kLabelX = 23.0f;
constexpr float kFontSize = 12;
}  // namespace

CheckBox::CheckBox(std::string label, bool checked)
    : label_(std::move(label)), checked_(checked) {}

void CheckBox::set_label(std::string label) {
  if (label_ == label) return;
  label_ = std::move(label);
  a11y::notify(*this, a11y::Change::Name);
  invalidate();
}

void CheckBox::set_checked(bool checked) {
  if (checked_ == checked && !mixed_) return;
  checked_ = checked;
  mixed_ = false;
  a11y::notify(*this, a11y::Change::Checked | a11y::Change::Value);
  invalidate();
}

void CheckBox::set_indeterminate(bool mixed) {
  if (mixed_ == mixed) return;
  mixed_ = mixed;
  if (mixed) checked_ = false;
  a11y::notify(*this, a11y::Change::Checked | a11y::Change::Value);
  invalidate();
}

void CheckBox::set_enabled(bool enabled) {
  if (enabled_ == enabled) return;
  enabled_ = enabled;
  if (!enabled_) hovered_ = false;
  a11y::notify(*this, a11y::Change::Enabled);
  invalidate();
}

void CheckBox::toggle() {
  if (!enabled_) return;
  if (mixed_) {
    mixed_ = false;
    checked_ = true;
  } else {
    checked_ = !checked_;
  }
  a11y::notify(*this, a11y::Change::Checked | a11y::Change::Value);
  invalidate();
  if (on_toggled_) on_toggled_(checked_);
}

bool CheckBox::a11y_perform(a11y::Action action, std::string_view value,
                            double number) {
  if (action == a11y::Action::Toggle) {
    if (!enabled_) return false;
    toggle();
    return true;
  }
  return View::a11y_perform(action, value, number);
}

bool CheckBox::on_mouse(const MouseEvent& e) {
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

bool CheckBox::on_key(const KeyEvent& e) {
  if (!enabled_ || e.kind != KeyKind::Down) return false;
  if (e.vk == kKeySpace || e.vk == kKeyEnter) {
    toggle();
    return true;
  }
  return false;
}

void CheckBox::on_paint(Canvas& canvas) {
  const ThemeColors& theme = Theme::colors();
  const Size s = size();
  const bool focused = root() && root()->focused() == this;
  const float by = std::floor((s.h - kBox) * 0.5f);
  const Rect box{0.0f, by, kBox, kBox};
  widget_style::paint_check_box(canvas, box, checked_, mixed_, enabled_,
                                focused);
  if (hovered_ && enabled_ && !focused) {
    canvas.stroke_rounded_rect(box, 3.0f, theme.selection_border, 1.0f);
  }
  const float baseline = s.h * 0.5f + kFontSize * 0.35f;
  canvas.draw_text(label_, {kLabelX, baseline}, FontSpec{kFontSize},
                   enabled_ ? theme.text : theme.text_disabled);
}

std::string CheckBox::a11y_value() const {
  if (mixed_) return "mixed";
  return checked_ ? "checked" : "unchecked";
}

}  // namespace kumiko
