#include "kumikokit/ui/icon_button.h"

#include <cmath>

#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/theme.h"
#include "kumikokit/ui/root_view.h"
#include "widget_style.h"

namespace kumiko {

namespace {

void stroke_arc(Canvas& c, Point center, float radius, float start_deg,
                float end_deg, Color color, float width) {
  constexpr float kDeg = 3.14159265359f / 180.0f;
  Point prev{center.x + radius * std::cos(start_deg * kDeg),
             center.y + radius * std::sin(start_deg * kDeg)};
  constexpr int kSteps = 12;
  for (int i = 1; i <= kSteps; ++i) {
    const float angle =
        (start_deg + (end_deg - start_deg) * i / kSteps) * kDeg;
    const Point next{center.x + radius * std::cos(angle),
                     center.y + radius * std::sin(angle)};
    c.stroke_line(prev, next, color, width);
    prev = next;
  }
}

void paint_icon(Canvas& c, ButtonIcon icon, Point center, Color color) {
  switch (icon) {
    case ButtonIcon::Search:
      widget_style::stroke_circle(c, {center.x - 1.5f, center.y - 1.5f},
                                  4.0f, color, 1.5f);
      c.stroke_line({center.x + 1.5f, center.y + 1.5f},
                    {center.x + 5.5f, center.y + 5.5f}, color, 1.7f);
      break;
    case ButtonIcon::Refresh:
      stroke_arc(c, center, 4.5f, -60.0f, 220.0f, color, 1.5f);
      c.stroke_line({center.x + 1.5f, center.y - 5.0f},
                    {center.x + 5.0f, center.y - 3.2f}, color, 1.5f);
      c.stroke_line({center.x + 5.0f, center.y - 3.2f},
                    {center.x + 3.0f, center.y - 0.5f}, color, 1.5f);
      break;
    case ButtonIcon::Plus:
      c.stroke_line({center.x - 4.5f, center.y}, {center.x + 4.5f, center.y},
                    color, 1.6f);
      c.stroke_line({center.x, center.y - 4.5f}, {center.x, center.y + 4.5f},
                    color, 1.6f);
      break;
    case ButtonIcon::Close:
      c.stroke_line({center.x - 4.0f, center.y - 4.0f},
                    {center.x + 4.0f, center.y + 4.0f}, color, 1.6f);
      c.stroke_line({center.x + 4.0f, center.y - 4.0f},
                    {center.x - 4.0f, center.y + 4.0f}, color, 1.6f);
      break;
  }
}

}  // namespace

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
  paint_icon(canvas, icon_, {s.w * 0.5f, s.h * 0.5f},
             enabled_ ? theme.text : theme.text_disabled);
}

}  // namespace kumiko
