#include "kumikokit/ui/icon_button.h"

#include "button_glyph.h"
#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/theme.h"
#include "kumikokit/ui/root_view.h"
#include "widget_style.h"

namespace kumiko {

IconButton::IconButton(ButtonIcon icon, std::string accessible_name)
    : icon_(icon), accessible_name_(std::move(accessible_name)) {}

void IconButton::set_icon(ButtonIcon icon) {
  if (icon_ == icon) return;
  icon_ = icon;
  invalidate();
}

void IconButton::set_accessible_name(std::string name) {
  if (accessible_name_ == name) return;
  accessible_name_ = std::move(name);
}

void IconButton::set_enabled(bool enabled) {
  if (enabled_ == enabled) return;
  enabled_ = enabled;
  if (!enabled_) {
    pressed_ = false;
    set_hovered(false);
  }
  invalidate();
}

void IconButton::set_hovered(bool hovered) {
  if (hovered_ == hovered) return;
  hovered_ = hovered;
  invalidate();
  if (on_hover_) on_hover_(hovered);
}

void IconButton::click() {
  if (!enabled_ || !on_click_) return;
  const auto cb = on_click_;  // the handler may delete this button
  cb();
}

bool IconButton::a11y_perform(a11y::Action action, std::string_view value,
                              double number) {
  if (action == a11y::Action::Press) {
    if (!enabled_) return false;
    click();
    return true;
  }
  return View::a11y_perform(action, value, number);
}

bool IconButton::on_mouse(const MouseEvent& e) {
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
      const bool inside = Rect{0, 0, size().w, size().h}.contains(e.pos);
      invalidate();
      if (inside) click();
      return true;
    }
    case MouseKind::Move:
      set_hovered(true);
      return true;
    case MouseKind::Leave:
      set_hovered(false);
      return true;
    case MouseKind::Wheel:
      return false;
  }
  return false;
}

bool IconButton::on_key(const KeyEvent& e) {
  if (!enabled_ || e.kind != KeyKind::Down) return false;
  if (e.vk == kKeyEnter || e.vk == kKeySpace) {
    click();
    return true;
  }
  return false;
}

void IconButton::on_paint(Canvas& canvas) {
  const ThemeColors& theme = Theme::colors();
  const Size s = size();
  const bool focused = root() && root()->focused() == this;
  widget_style::paint_button(canvas, {0, 0, s.w, s.h}, enabled_, hovered_,
                             pressed_, focused, false);
  button_glyph::paint(canvas, icon_, {s.w * 0.5f, s.h * 0.5f},
                      enabled_ ? theme.text : theme.text_disabled);
}

}  // namespace kumiko
