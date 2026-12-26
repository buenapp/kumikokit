#include "kumikokit/ui/combobox.h"

#include <algorithm>
#include <cmath>

#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/measure.h"
#include "kumikokit/theme.h"
#include "kumikokit/ui/overlay.h"
#include "kumikokit/ui/root_view.h"
#include "widget_style.h"

namespace kumiko {

namespace {
constexpr float kRowHeight = 22.0f;
constexpr float kPopupPad = 2.0f;
constexpr float kFontSize = 12;
constexpr float kDefaultArrowWidth = 22.0f;
constexpr float kMinArrowWidth = 8.0f;
}  // namespace

class ComboBox::Popup final : public OverlayLayer {
 public:
  Popup(ComboBox* owner, int selected)
      : owner_(owner), selected_(selected), hot_(selected) {}

  void set_popup_rect(Rect rect) { rect_ = rect; }

  View* hit_content(Point p) override {
    return rect_.contains(p) ? this : nullptr;
  }
  bool dismiss_on_outside_press() const override { return true; }

  void on_paint(Canvas& canvas) override {
    const ThemeColors& t = Theme::colors();
    if (rect_.w <= 4 || rect_.h <= 4) return;
    canvas.fill_rounded_rect(rect_, 4.0f, t.control_border);
    canvas.fill_rounded_rect_gradient(rect_.inset(1.0f), 3.0f,
                                      mix(t.card, t.bevel_light, 0.6f),
                                      t.card);
    canvas.stroke_rounded_rect(rect_.inset(1.5f), 2.8f,
                               with_alpha(t.bevel_light, 180), 1.0f);
    const int count = static_cast<int>(owner_->items_.size());
    const FontSpec font{kFontSize};
    for (int i = 0; i < count; ++i) {
      const Rect row{rect_.x + kPopupPad, rect_.y + kPopupPad + i * kRowHeight,
                     rect_.w - 2 * kPopupPad, kRowHeight};
      const bool selected = i == selected_;
      const bool hot = i == hot_;
      if (selected || hot) {
        canvas.fill_rounded_rect(row.inset(1.0f), 2.5f,
                                 selected ? t.accent_strong : t.accent_soft);
      }
      const Color fg = selected ? t.titlebar_text
                       : hot    ? t.accent_strong
                                : t.text;
      canvas.draw_text(owner_->items_[i],
                       {row.x + 8.0f, row.y + 15.0f}, font, fg);
    }
  }

  bool on_mouse(const MouseEvent& e) override {
    if (e.kind == MouseKind::Move) {
      const int row = row_at(e.pos);
      if (row != hot_) {
        hot_ = row;
        invalidate();
      }
      return true;
    }
    if (e.kind == MouseKind::Down) {
      if (!rect_.contains(e.pos)) {
        return OverlayLayer::on_mouse(e);
      }
      hot_ = row_at(e.pos);
      invalidate();
      return true;
    }
    if (e.kind == MouseKind::Up) {
      if (!rect_.contains(e.pos)) return true;
      const int row = row_at(e.pos);
      if (row >= 0) {
        ComboBox* owner = owner_;
        close();
        owner->choose(row);
      }
      return true;
    }
    return true;
  }

  bool on_key(const KeyEvent& e) override {
    if (e.kind != KeyKind::Down) return true;
    const int count = static_cast<int>(owner_->items_.size());
    if (e.vk == kKeyEscape) {
      close();
      return true;
    }
    if (e.vk == kKeyUp || e.vk == kKeyDown) {
      if (count > 0) {
        const int delta = e.vk == kKeyUp ? -1 : 1;
        hot_ = hot_ < 0 ? (delta < 0 ? count - 1 : 0)
                        : (hot_ + delta + count) % count;
        invalidate();
      }
      return true;
    }
    if (e.vk == kKeyEnter || e.vk == kKeySpace) {
      if (hot_ >= 0 && hot_ < count) {
        ComboBox* owner = owner_;
        const int index = hot_;
        close();
        owner->choose(index);
      } else {
        close();
      }
      return true;
    }
    if (e.vk == kKeyTab) {
      close();
      return true;
    }
    return true;
  }

 private:
  int row_at(Point p) const {
    if (!rect_.contains(p)) return -1;
    const float local_y = p.y - (rect_.y + kPopupPad);
    if (local_y < 0) return -1;
    const int row = static_cast<int>(local_y / kRowHeight);
    const int count = static_cast<int>(owner_->items_.size());
    return row >= 0 && row < count ? row : -1;
  }

  ComboBox* owner_ = nullptr;
  int selected_ = -1;
  int hot_ = -1;
  Rect rect_;
};

ComboBox::ComboBox() = default;

ComboBox::~ComboBox() {
  if (!popup_) return;
  popup_->set_on_closed({});
  popup_->set_on_destroyed({});
  popup_->close();
}

std::string ComboBox::value() const {
  if (selected_ < 0 || selected_ >= static_cast<int>(items_.size()))
    return {};
  return items_[selected_];
}

std::string ComboBox::a11y_name() const {
  const std::string v = value();
  return v.empty() ? placeholder_ : v;
}

void ComboBox::set_items(std::vector<std::string> items) {
  items_ = std::move(items);
  if (selected_ >= static_cast<int>(items_.size())) selected_ = -1;
  a11y::notify(*this, a11y::Change::Value | a11y::Change::Name |
                           a11y::Change::Structure);
  invalidate();
}

void ComboBox::set_selected(int index) {
  if (index < 0 || index >= static_cast<int>(items_.size()))
    index = -1;
  if (selected_ == index) return;
  selected_ = index;
  a11y::notify(*this, a11y::Change::Selection | a11y::Change::Value |
                           a11y::Change::Name);
  invalidate();
}

void ComboBox::set_enabled(bool enabled) {
  if (enabled_ == enabled) return;
  enabled_ = enabled;
  if (!enabled_) {
    hovered_ = false;
    if (popup_) popup_->close();
  }
  a11y::notify(*this, a11y::Change::Enabled);
  invalidate();
}

void ComboBox::set_arrow_width(float width) {
  const float clamped =
      std::isfinite(width) ? std::max(kMinArrowWidth, width)
                           : kDefaultArrowWidth;
  if (arrow_width_ == clamped) return;
  arrow_width_ = clamped;
  invalidate();
}

Rect ComboBox::arrow_rect() const {
  const Size s = size();
  if (s.w <= 4.0f || s.h <= 4.0f) return {};
  const Rect inner{1.0f, 1.0f, s.w - 2.0f, s.h - 2.0f};
  const float arrow_x =
      std::max(inner.x + 4.0f, inner.right() - arrow_width_);
  return {arrow_x, inner.y, std::max(0.0f, inner.right() - arrow_x),
          inner.h};
}

void ComboBox::choose(int index) {
  if (!enabled_ || index < 0 || index >= static_cast<int>(items_.size()))
    return;
  const bool changed = index != selected_;
  selected_ = index;
  if (changed) {
    a11y::notify(*this, a11y::Change::Selection | a11y::Change::Value |
                             a11y::Change::Name);
  }
  invalidate();
  if (changed && on_changed_) on_changed_(selected_, items_[selected_]);
}

bool ComboBox::a11y_perform(a11y::Action action, std::string_view value,
                            double number) {
  if (!enabled_) return false;
  if (action == a11y::Action::Press || action == a11y::Action::Expand) {
    open();
    return true;
  }
  if (action == a11y::Action::Collapse) {
    if (popup_) popup_->close();
    return true;
  }
  if (action == a11y::Action::SetValue) {
    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
      if (items_[i] == value) {
        choose(i);
        return true;
      }
    }
    return false;
  }
  return View::a11y_perform(action, value, number);
}

void ComboBox::open() {
  if (!enabled_ || items_.empty() || popup_) return;
  RootView* r = root();
  if (!r) return;
  const Point origin = point_to_root({0, 0});
  const float w = std::max(80.0f, size().w);
  const float h =
      static_cast<float>(items_.size()) * kRowHeight + 2 * kPopupPad;
  float x = origin.x;
  float y = origin.y + size().h + 2.0f;
  if (y + h > r->size().h)
    y = std::max(0.0f, origin.y - h - 2.0f);
  if (x + w > r->size().w)
    x = std::max(0.0f, r->size().w - w);
  auto layer = std::make_unique<Popup>(this, selected_);
  layer->set_popup_rect({x, y, w, h});
  popup_ = layer.get();
  popup_->set_on_destroyed([this] {
    popup_ = nullptr;
    a11y::notify(*this, a11y::Change::Expanded);
  });
  popup_->set_bounds({0, 0, r->size().w, r->size().h});
  r->add_child(std::move(layer));
  popup_->grab_focus();
  a11y::notify(*this, a11y::Change::Expanded);
  invalidate();
}

bool ComboBox::on_mouse(const MouseEvent& e) {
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
    open();
    return true;
  }
  return false;
}

bool ComboBox::on_key(const KeyEvent& e) {
  if (!enabled_ || e.kind != KeyKind::Down) return false;
  const int count = static_cast<int>(items_.size());
  if (e.vk == kKeyEnter || e.vk == kKeySpace) {
    open();
    return true;
  }
  if (count > 0 && (e.vk == kKeyUp || e.vk == kKeyDown)) {
    const int delta = e.vk == kKeyUp ? -1 : 1;
    const int current = selected_ < 0 ? (delta < 0 ? count : -1) : selected_;
    const int next = (current + delta + count) % count;
    choose(next);
    return true;
  }
  return false;
}

void ComboBox::on_paint(Canvas& canvas) {
  const ThemeColors& t = Theme::colors();
  const Size s = size();
  if (s.w <= 4 || s.h <= 4) return;
  const bool focused = popup_ || (root() && root()->focused() == this);
  const Rect r{0.0f, 0.0f, s.w, s.h};
  const Color border = !enabled_ ? t.bevel_shadow
                       : focused ? t.accent
                       : hovered_ ? mix(t.field_border, t.accent, 0.35f)
                                  : t.field_border;
  canvas.fill_rounded_rect(r, 3.0f, border);
  const Rect inner = r.inset(1.0f);
  canvas.fill_rounded_rect_gradient(
      inner, 2.0f,
      enabled_ ? mix(t.field_bg, t.bevel_light, 0.4f) : t.button_disabled,
      enabled_ ? mix(t.field_bg, t.button, 0.35f) : t.button_disabled);
  if (focused) {
    canvas.stroke_rounded_rect(r, 3.0f, t.accent, 1.8f);
  }
  // Raised arrow button on the right.
  const Rect arrow = arrow_rect();
  canvas.fill_rounded_rect(arrow, 2.0f,
                           enabled_ ? mix(t.control_border, t.bevel_light, 0.35f)
                                    : t.bevel_shadow);
  const Rect arrow_in = arrow.inset(1.0f);
  if (arrow_in.w > 2 && arrow_in.h > 2) {
    canvas.fill_rounded_rect_gradient(
        {arrow_in.x, arrow_in.y, arrow_in.w + 1.0f, arrow_in.h}, 1.5f,
        enabled_ ? mix(t.button, t.bevel_light, 0.55f) : t.button_disabled,
        enabled_ ? t.button : t.button_disabled);
  }
  canvas.stroke_line({arrow.x, inner.y + 2.0f}, {arrow.x, inner.bottom() - 2.0f},
                     mix(t.control_border, t.bevel_shadow, 0.35f), 1.0f);
  const float glyph_half =
      4.0f * std::clamp(arrow_width_ / kDefaultArrowWidth, 0.5f, 1.5f);
  widget_style::draw_down_arrow(
      canvas, {arrow.x + arrow.w * 0.5f, arrow.y + arrow.h * 0.5f},
      glyph_half, enabled_ ? t.text : t.text_disabled);

  const std::string shown = value();
  const float baseline = s.h * 0.5f + kFontSize * 0.35f;
  const Color fg = !enabled_ ? t.text_disabled
                   : shown.empty() ? t.text_dim
                                   : t.text;
  canvas.save();
  canvas.push_clip({6.0f, 1.0f, std::max(0.0f, arrow.x - 10.0f), s.h - 2.0f});
  canvas.draw_text(shown.empty() ? placeholder_ : shown, {8.0f, baseline},
                   FontSpec{kFontSize}, fg);
  canvas.pop_clip();
  canvas.restore();
}

}  // namespace kumiko
