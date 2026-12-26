#include "kumikokit/ui/radio.h"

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

RadioButton::RadioButton(std::string label, bool selected)
    : label_(std::move(label)), selected_(selected) {}

void RadioButton::set_label(std::string label) {
  if (label_ == label) return;
  label_ = std::move(label);
  a11y::notify(*this, a11y::Change::Name);
  invalidate();
}

void RadioButton::set_selected(bool selected) {
  if (selected_ == selected) return;
  selected_ = selected;
  a11y::notify(*this, a11y::Change::Checked | a11y::Change::Selected |
                           a11y::Change::Value);
  invalidate();
}

void RadioButton::set_enabled(bool enabled) {
  if (enabled_ == enabled) return;
  enabled_ = enabled;
  if (!enabled_) hovered_ = false;
  a11y::notify(*this, a11y::Change::Enabled);
  invalidate();
}

void RadioButton::choose() {
  if (!enabled_) return;
  if (!selected_) {
    selected_ = true;
    a11y::notify(*this, a11y::Change::Checked | a11y::Change::Selected |
                             a11y::Change::Value);
    invalidate();
  }
  if (on_selected_) on_selected_();
}

bool RadioButton::a11y_perform(a11y::Action action, std::string_view value,
                               double number) {
  if (action == a11y::Action::Select || action == a11y::Action::Press) {
    if (!enabled_) return false;
    choose();
    return true;
  }
  return View::a11y_perform(action, value, number);
}

bool RadioButton::on_mouse(const MouseEvent& e) {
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
    choose();
    return true;
  }
  return false;
}

bool RadioButton::on_key(const KeyEvent& e) {
  if (!enabled_ || e.kind != KeyKind::Down) return false;
  if (e.vk == kKeySpace || e.vk == kKeyEnter) {
    choose();
    return true;
  }
  return false;
}

void RadioButton::on_paint(Canvas& canvas) {
  const ThemeColors& theme = Theme::colors();
  const Size s = size();
  const bool focused = root() && root()->focused() == this;
  const float by = std::floor((s.h - kBox) * 0.5f);
  const Rect box{0.0f, by, kBox, kBox};
  widget_style::paint_radio(canvas, box, selected_, enabled_, focused);
  if (hovered_ && enabled_ && !focused) {
    widget_style::stroke_circle(
        canvas, {box.x + box.w / 2, box.y + box.h / 2}, box.w / 2 - 0.5f,
        theme.selection_border, 1.0f);
  }
  const float baseline = s.h * 0.5f + kFontSize * 0.35f;
  canvas.draw_text(label_, {kLabelX, baseline}, FontSpec{kFontSize},
                   enabled_ ? theme.text : theme.text_disabled);
}

}  // namespace kumiko
