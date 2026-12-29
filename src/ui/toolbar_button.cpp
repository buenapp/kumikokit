#include "kumikokit/ui/toolbar_button.h"

#include <algorithm>

#include "button_glyph.h"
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
constexpr float kIconSize = 16;
constexpr float kIconGap = 5;
constexpr float kEdgePad = 4;
constexpr float kBaselineFactor = 0.35f;
constexpr uint8_t kDisabledImageAlpha = 170;

float overflow_start(float available, float extent) {
  return std::max(0.0f, std::min(kEdgePad, available - extent));
}

struct LabelMetrics {
  float text_w = 0;
  float line_h = 0;
};

enum class ContentKind { None, LabelOnly, IconOnly, Beside, Below };

struct ContentGeometry {
  ContentKind kind = ContentKind::None;
  float content_w = 0;
  float content_h = 0;
};

ContentGeometry content_geometry(bool has_icon, bool has_label,
                                 ToolbarButton::LabelPlacement placement,
                                 const LabelMetrics& label) {
  if (!has_icon) {
    if (!has_label) return {};
    return {ContentKind::LabelOnly, label.text_w, label.line_h};
  }
  if (!has_label)
    return {ContentKind::IconOnly, kIconSize, kIconSize};
  if (placement == ToolbarButton::LabelPlacement::Beside)
    return {ContentKind::Beside, kIconSize + kIconGap + label.text_w,
            std::max(kIconSize, label.line_h)};
  return {ContentKind::Below, std::max(kIconSize, label.text_w),
          kIconSize + kIconGap + label.line_h};
}

Size natural_size_for(const ContentGeometry& geometry) {
  return {geometry.content_w + 2 * kEdgePad,
          geometry.content_h + 2 * kEdgePad};
}
}  // namespace

ToolbarButton::ToolbarButton() = default;

ToolbarButton::ToolbarButton(ButtonIcon icon, std::string label)
    : label_(std::move(label)),
      icon_source_(IconSource::Builtin),
      glyph_(icon) {}

ToolbarButton::ToolbarButton(std::shared_ptr<const Image> image,
                             std::string label)
    : label_(std::move(label)),
      icon_source_(IconSource::Image),
      image_(std::move(image)) {}

ToolbarButton::ToolbarButton(IconDraw draw, std::string label)
    : label_(std::move(label)),
      icon_source_(IconSource::Draw),
      draw_(std::move(draw)) {}

void ToolbarButton::set_label(std::string label) {
  if (label_ == label) return;
  const std::string old_name = a11y_name();
  label_ = std::move(label);
  if (a11y_name() != old_name) a11y::notify(*this, a11y::Change::Name);
  invalidate();
}

void ToolbarButton::set_accessible_name(std::string name) {
  if (accessible_name_ == name) return;
  const std::string old_name = a11y_name();
  accessible_name_ = std::move(name);
  if (a11y_name() != old_name) a11y::notify(*this, a11y::Change::Name);
}

void ToolbarButton::set_label_placement(LabelPlacement placement) {
  if (label_placement_ == placement) return;
  label_placement_ = placement;
  invalidate();
}

void ToolbarButton::set_icon(ButtonIcon icon) {
  if (icon_source_ == IconSource::Builtin && glyph_ == icon) return;
  icon_source_ = IconSource::Builtin;
  glyph_ = icon;
  image_.reset();
  draw_ = {};
  invalidate();
}

void ToolbarButton::set_icon(std::shared_ptr<const Image> image) {
  if (icon_source_ == IconSource::Image && image_ == image) return;
  icon_source_ = IconSource::Image;
  image_ = std::move(image);
  draw_ = {};
  invalidate();
}

void ToolbarButton::set_icon(IconDraw draw) {
  icon_source_ = IconSource::Draw;
  draw_ = std::move(draw);
  image_.reset();
  invalidate();
}

void ToolbarButton::set_checkable(bool checkable) {
  if (checkable_ == checkable) return;
  const std::string old_value = a11y_value();
  const bool old_checked = checked_;
  checkable_ = checkable;
  if (!checkable_) checked_ = false;
  a11y::Change changes = a11y::Change::None;
  if (a11y_value() != old_value) changes = changes | a11y::Change::Value;
  if (checked_ != old_checked) changes = changes | a11y::Change::Checked;
  if (changes != a11y::Change::None) a11y::notify(*this, changes);
  invalidate();
}

void ToolbarButton::set_checked(bool checked) {
  if (!checkable_ || checked_ == checked) return;
  checked_ = checked;
  a11y::notify(*this, a11y::Change::Checked | a11y::Change::Value);
  invalidate();
}

void ToolbarButton::set_emphasized(bool emphasized) {
  if (emphasized_ == emphasized) return;
  emphasized_ = emphasized;
  invalidate();
}

void ToolbarButton::set_enabled(bool enabled) {
  if (enabled_ == enabled) return;
  enabled_ = enabled;
  if (!enabled_) {
    pressed_ = false;
    hovered_ = false;
    space_down_ = false;
  }
  a11y::notify(*this, a11y::Change::Enabled);
  invalidate();
}

Size ToolbarButton::preferred_size() const {
  const bool has_label = !label_.empty();
  LabelMetrics label;
  if (has_label) {
    label.text_w = measure_ui_text(label_, kLabelFont);
    label.line_h = ui_line_height(kLabelFont);
  }
  return natural_size_for(
      content_geometry(has_icon(), has_label, label_placement_, label));
}

void ToolbarButton::click() {
  if (!enabled_) return;
  space_down_ = false;
  if (checkable_) {
    checked_ = !checked_;
    a11y::notify(*this, a11y::Change::Checked | a11y::Change::Value);
    invalidate();
  }
  const auto cb = on_click_;  // the handler may delete this button or window
  if (cb) cb();
}

bool ToolbarButton::on_mouse(const MouseEvent& e) {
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

bool ToolbarButton::on_key(const KeyEvent& e) {
  if (!enabled_) return false;
  if (e.kind == KeyKind::Down) {
    if (e.vk == kKeyEnter) {
      space_down_ = false;
      click();
      return true;
    }
    if (e.vk == kKeySpace) {
      space_down_ = true;
      return true;
    }
    space_down_ = false;
    return false;
  }
  if (e.kind == KeyKind::Char) {
    const bool space = e.ch == ' ' && !e.ctrl && !e.alt && !e.accel;
    const bool armed = space_down_;
    space_down_ = false;
    if (space) {
      if (armed) click();
      return true;
    }
    return false;
  }
  if (e.kind == KeyKind::Up) {
    space_down_ = false;
    return e.vk == kKeyEnter || e.vk == kKeySpace;
  }
  return false;
}

void ToolbarButton::on_blur() { space_down_ = false; }

bool ToolbarButton::has_icon() const {
  switch (icon_source_) {
    case IconSource::None:
      return false;
    case IconSource::Builtin:
      return true;
    case IconSource::Image:
      return image_ && !image_->empty();
    case IconSource::Draw:
      return static_cast<bool>(draw_);
  }
  return false;
}

void ToolbarButton::paint_icon(Canvas& canvas, const Rect& bounds,
                               Color color) const {
  switch (icon_source_) {
    case IconSource::None:
      return;
    case IconSource::Builtin:
      button_glyph::paint(canvas, glyph_,
                          {bounds.x + bounds.w * 0.5f,
                           bounds.y + bounds.h * 0.5f},
                          color);
      return;
    case IconSource::Image: {
      if (!image_ || image_->empty()) return;
      const Size natural = image_->size();
      if (natural.w <= 0 || natural.h <= 0) return;
      const float scale = std::min(bounds.w / natural.w, bounds.h / natural.h);
      const float w = natural.w * scale;
      const float h = natural.h * scale;
      const Rect dest{bounds.x + (bounds.w - w) * 0.5f,
                      bounds.y + (bounds.h - h) * 0.5f, w, h};
      canvas.draw_image(*image_, dest);
      if (!enabled_) {
        const ThemeColors& theme = Theme::colors();
        canvas.fill_rect(
            dest, with_alpha(theme.button_disabled, kDisabledImageAlpha));
      }
      return;
    }
    case IconSource::Draw:
      if (draw_) draw_(canvas, bounds, color);
      return;
  }
}

void ToolbarButton::on_paint(Canvas& canvas) {
  const ThemeColors& theme = Theme::colors();
  const Size s = size();
  const bool focused = root() && root()->focused() == this;
  widget_style::paint_button(canvas, {0, 0, s.w, s.h}, enabled_, hovered_,
                             pressed_, focused, emphasized_,
                             checkable_ && checked_);
  const Color foreground = enabled_ ? theme.text : theme.text_disabled;
  const bool has_label = !label_.empty();
  LabelMetrics label;
  if (has_label) {
    label.text_w = canvas.measure_text(label_, kLabelFont);
    label.line_h = canvas.line_height(kLabelFont);
  }
  const ContentGeometry geometry =
      content_geometry(has_icon(), has_label, label_placement_, label);
  switch (geometry.kind) {
    case ContentKind::None:
      return;
    case ContentKind::LabelOnly: {
      const float baseline = s.h * 0.5f + kFontSize * kBaselineFactor;
      const float x = label.text_w <= s.w
                          ? (s.w - label.text_w) * 0.5f
                          : overflow_start(s.w, 1.0f);
      canvas.draw_text(label_, {x, baseline}, kLabelFont, foreground);
      return;
    }
    case ContentKind::IconOnly: {
      const float x = std::max(0.0f, (s.w - kIconSize) * 0.5f);
      const float y = std::max(0.0f, (s.h - kIconSize) * 0.5f);
      paint_icon(canvas, {x, y, kIconSize, kIconSize}, foreground);
      return;
    }
    case ContentKind::Beside: {
      const float x0 = geometry.content_w <= s.w
                           ? (s.w - geometry.content_w) * 0.5f
                           : overflow_start(s.w, kIconSize);
      const float y0 = std::max(0.0f, (s.h - kIconSize) * 0.5f);
      paint_icon(canvas, {x0, y0, kIconSize, kIconSize}, foreground);
      const float baseline = s.h * 0.5f + kFontSize * kBaselineFactor;
      canvas.draw_text(label_, {x0 + kIconSize + kIconGap, baseline},
                       kLabelFont, foreground);
      return;
    }
    case ContentKind::Below: {
      const float y0 = geometry.content_h <= s.h
                           ? (s.h - geometry.content_h) * 0.5f
                           : overflow_start(s.h, kIconSize);
      const float icon_x = std::max(0.0f, (s.w - kIconSize) * 0.5f);
      paint_icon(canvas, {icon_x, y0, kIconSize, kIconSize}, foreground);
      const float text_x = label.text_w <= s.w
                               ? (s.w - label.text_w) * 0.5f
                               : overflow_start(s.w, 1.0f);
      const float baseline = y0 + kIconSize + kIconGap +
                             label.line_h * 0.5f +
                             kFontSize * kBaselineFactor;
      canvas.draw_text(label_, {text_x, baseline}, kLabelFont, foreground);
      return;
    }
  }
}

std::string ToolbarButton::a11y_name() const {
  return accessible_name_.empty() ? label_ : accessible_name_;
}

std::string ToolbarButton::a11y_value() const {
  if (!checkable_) return {};
  return checked_ ? "checked" : "unchecked";
}

a11y::Action ToolbarButton::a11y_actions() const {
  if (checkable_) return a11y::Action::Press | a11y::Action::Toggle;
  return a11y::Action::Press;
}

bool ToolbarButton::a11y_perform(a11y::Action action, std::string_view value,
                                 double number) {
  if (action == a11y::Action::Press ||
      (action == a11y::Action::Toggle && checkable_)) {
    if (!enabled_) return false;
    click();
    return true;
  }
  return View::a11y_perform(action, value, number);
}

}  // namespace kumiko
