#include "kumikokit/ui/tab_strip.h"

#include <algorithm>
#include <cmath>
#include <string_view>

#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/measure.h"
#include "kumikokit/theme.h"
#include "kumikokit/ui/root_view.h"
#include "widget_style.h"

namespace kumiko {

namespace {

constexpr float kFontSize = 12.0f;
constexpr float kTabGap = 2.0f;
constexpr float kEdgePad = 4.0f;
constexpr float kTabMinWidth = 72.0f;
constexpr float kTabMaxWidth = 200.0f;
constexpr float kTabPadLeft = 8.0f;
constexpr float kTabPadRight = 8.0f;
constexpr float kTextCloseGap = 4.0f;
constexpr float kCloseSize = 16.0f;
constexpr float kCloseMargin = 4.0f;
constexpr float kAddSize = 24.0f;
constexpr float kAddGap = 4.0f;
constexpr float kScrollButtonSize = 18.0f;
constexpr float kWheelStep = 48.0f;
constexpr float kScrollStep = 48.0f;
constexpr float kTabOverhead =
    kTabPadLeft + kTextCloseGap + kCloseSize + kCloseMargin;
constexpr float kTabNoCloseOverhead = kTabPadLeft + kTabPadRight;

float tab_overhead(bool has_close) {
  return has_close ? kTabOverhead : kTabNoCloseOverhead;
}

constexpr uint32_t kCloseVirtualFlag = 0x40000000u;
constexpr uint32_t kAddVirtualId = 0x80000000u;
constexpr uint32_t kScrollLeftVirtualId = 0x80000001u;
constexpr uint32_t kScrollRightVirtualId = 0x80000002u;

std::string ellipsize(Canvas& canvas, std::string_view text,
                      const FontSpec& font, float max_width) {
  if (max_width <= 0.0f) return {};
  if (canvas.measure_text(text, font) <= max_width)
    return std::string(text);
  const std::string_view ellipsis = "\xE2\x80\xA6";
  const float ellipsis_w = canvas.measure_text(ellipsis, font);
  if (max_width <= ellipsis_w) return {};
  size_t low = 0, high = text.size(), best = 0;
  while (low < high) {
    size_t mid = low + (high - low + 1) / 2;
    if (mid < text.size()) {
      while (mid > low &&
             (static_cast<unsigned char>(text[mid]) & 0xC0) == 0x80)
        --mid;
    }
    if (mid == low) break;
    const float width =
        canvas.measure_text(text.substr(0, mid), font) + ellipsis_w;
    if (width <= max_width) {
      best = mid;
      low = mid;
    } else {
      high = mid - 1;
    }
  }
  std::string result(text.substr(0, best));
  result.append(ellipsis);
  return result;
}

void fill_top_rounded(Canvas& canvas, const Rect& r, float radius,
                      Color color) {
  if (r.w <= 0 || r.h <= 0) return;
  radius = std::min(radius, std::min(r.w * 0.5f, r.h * 0.5f));
  const float cap_h = std::min(r.h, radius * 2.0f);
  canvas.fill_rounded_rect({r.x, r.y, r.w, cap_h}, radius, color);
  if (r.h > radius)
    canvas.fill_rect({r.x, r.y + radius, r.w, r.h - radius}, color);
}

}  // namespace

TabStrip::TabStrip() = default;

void TabStrip::set_items(std::vector<std::string> titles) {
  set_items(std::move(titles), selected_);
}

void TabStrip::set_items(std::vector<std::string> titles, int selected) {
  const int new_count = static_cast<int>(titles.size());
  int next_selected = -1;
  if (new_count > 0)
    next_selected = std::clamp(selected, 0, new_count - 1);
  if (titles == items_ && next_selected == selected_) return;
  const bool keep_visible = selected_tab_visible();
  const bool focused = root() && root()->focused() == this;
  const int old_selected = selected_;
  const std::vector<std::string> old_items = items_;
  items_ = std::move(titles);
  selected_ = next_selected;
  pressed_ = {};
  update_geometry();
  const bool selection_changed = selected_ != old_selected;
  if (selection_changed || keep_visible) ensure_selected_visible();
  if (selection_changed) notify_selection_change(old_selected);
  for (int i = 0; i < new_count; ++i) {
    const bool added = i >= static_cast<int>(old_items.size());
    if (!added && old_items[i] == items_[i]) continue;
    a11y::notify_node(tab_virtual_id(i), a11y::Change::Name);
    if (on_close_)
      a11y::notify_node(close_virtual_id(i), a11y::Change::Name);
  }
  if (focused) {
    if (selected_ >= 0 && selected_ < new_count) {
      a11y::notify_node(tab_virtual_id(selected_), a11y::Change::Focused);
    } else {
      a11y::notify_node(a11y_id(), a11y::Change::Focused);
    }
  }
  a11y::Change changes = a11y::Change::Structure | a11y::Change::Value;
  if (selection_changed) changes = changes | a11y::Change::Selection;
  a11y::notify(*this, changes);
  invalidate();
}

const std::string& TabStrip::title(int index) const {
  static const std::string empty;
  if (index < 0 || index >= static_cast<int>(items_.size())) return empty;
  return items_[index];
}

void TabStrip::set_selected(int index) {
  if (index < 0 || index >= item_count() || selected_ == index) return;
  const int old_selected = selected_;
  selected_ = index;
  update_geometry();
  ensure_selected_visible();
  notify_selection_change(old_selected);
  a11y::notify(*this, a11y::Change::Selection | a11y::Change::Value);
  invalidate();
}

void TabStrip::set_accessible_name(std::string name) {
  if (accessible_name_ == name) return;
  accessible_name_ = std::move(name);
  a11y::notify(*this, a11y::Change::Name);
}

void TabStrip::set_on_add(std::function<void()> cb) {
  const bool had = static_cast<bool>(on_add_);
  on_add_ = std::move(cb);
  if (had != static_cast<bool>(on_add_)) {
    const bool keep_visible = selected_tab_visible();
    update_geometry();
    if (keep_visible) ensure_selected_visible();
    a11y::notify(*this, a11y::Change::Structure);
    invalidate();
  }
}

void TabStrip::set_on_close(std::function<void(int)> cb) {
  const bool had = static_cast<bool>(on_close_);
  on_close_ = std::move(cb);
  if (had != static_cast<bool>(on_close_)) {
    const bool keep_visible = selected_tab_visible();
    update_geometry();
    if (keep_visible) ensure_selected_visible();
    a11y::notify(*this, a11y::Change::Structure);
    invalidate();
  }
}

void TabStrip::set_on_context(std::function<void(int, Point)> cb) {
  on_context_ = std::move(cb);
}

void TabStrip::set_on_changed(std::function<void(int)> cb) {
  on_changed_ = std::move(cb);
}

Rect TabStrip::tab_rect(int index) const {
  if (index < 0 || index >= static_cast<int>(tab_rects_.size())) return {};
  return tab_rects_[index];
}

Rect TabStrip::close_rect(int index) const {
  if (index < 0 || index >= static_cast<int>(close_rects_.size())) return {};
  return close_rects_[index];
}

Rect TabStrip::add_rect() const { return add_rect_; }
Rect TabStrip::scroll_left_rect() const { return scroll_left_rect_; }
Rect TabStrip::scroll_right_rect() const { return scroll_right_rect_; }
Rect TabStrip::viewport_rect() const { return viewport_rect_; }

void TabStrip::set_scroll_offset(float offset) {
  if (!std::isfinite(offset)) return;
  update_geometry();
  const float next = std::clamp(offset, 0.0f, max_scroll_);
  if (next == scroll_offset_) return;
  scroll_offset_ = next;
  update_geometry();
  invalidate();
}

void TabStrip::layout() {
  const bool was_overflow = overflow_;
  const bool keep_visible = selected_tab_visible();
  update_geometry();
  if (keep_visible) ensure_selected_visible();
  if (overflow_ != was_overflow && root())
    a11y::notify(*this, a11y::Change::Structure);
  View::layout();
}

bool TabStrip::selected_tab_visible() const {
  if (selected_ < 0 || selected_ >= static_cast<int>(tab_rects_.size()))
    return false;
  if (viewport_rect_.w <= 0.0f || viewport_rect_.h <= 0.0f) return true;
  const Rect tr = tab_rects_[selected_];
  return tr.right() > viewport_rect_.x && tr.x < viewport_rect_.right();
}

void TabStrip::update_geometry() {
  const Size s = size();
  const int count = static_cast<int>(items_.size());
  add_rect_ = {};
  scroll_left_rect_ = {};
  scroll_right_rect_ = {};
  viewport_rect_ = {};
  overflow_ = false;
  max_scroll_ = 0.0f;
  tab_rects_.assign(static_cast<size_t>(count), Rect{});
  close_rects_.assign(static_cast<size_t>(count), Rect{});
  if (s.w <= 0.0f || s.h <= 0.0f) {
    scroll_offset_ = 0.0f;
    pressed_ = {};
    hover_ = {};
    return;
  }

  if (on_add_) {
    const float add_size =
        std::min(kAddSize, std::max(0.0f, s.h - 4.0f));
    if (add_size > 0.0f) {
      add_rect_ = {s.w - kEdgePad - add_size, (s.h - add_size) * 0.5f,
                   add_size, add_size};
    }
  }
  const float base_left = kEdgePad;
  const float base_right =
      add_rect_.w > 0.0f ? add_rect_.x - kAddGap : s.w - kEdgePad;
  const float base_w = std::max(0.0f, base_right - base_left);
  const float gaps =
      count > 1 ? static_cast<float>(count - 1) * kTabGap : 0.0f;
  const float min_total =
      count > 0 ? static_cast<float>(count) * kTabMinWidth + gaps : 0.0f;
  std::vector<float> widths(static_cast<size_t>(count), 0.0f);

  if (count > 0 && min_total > base_w + 0.01f) {
    overflow_ = true;
    const float button =
        std::min(kScrollButtonSize, std::max(0.0f, s.h - 4.0f));
    scroll_left_rect_ = {base_left, (s.h - button) * 0.5f, button, button};
    scroll_right_rect_ = {base_right - button, (s.h - button) * 0.5f,
                          button, button};
    const float view_left = scroll_left_rect_.right() + kTabGap;
    const float view_right = scroll_right_rect_.x - kTabGap;
    const float view_w = std::max(0.0f, view_right - view_left);
    viewport_rect_ = {view_left, 0.0f, view_w, s.h};
    for (float& width : widths) width = kTabMinWidth;
    max_scroll_ = std::max(0.0f, min_total - view_w);
  } else {
    const float view_left = base_left;
    const float view_right = std::max(base_left, base_right);
    const float view_w = std::max(0.0f, view_right - view_left);
    viewport_rect_ = {view_left, 0.0f, view_w, s.h};
    if (count > 0) {
      const float overhead = tab_overhead(static_cast<bool>(on_close_));
      const FontSpec bold_font{kFontSize, true};
      std::vector<float> pref(static_cast<size_t>(count), kTabMinWidth);
      float total_pref = gaps;
      for (int i = 0; i < count; ++i) {
        const float natural =
            measure_ui_text(items_[i], bold_font) + overhead;
        pref[i] = std::clamp(natural, kTabMinWidth, kTabMaxWidth);
        total_pref += pref[i];
        widths[i] = pref[i];
      }
      if (total_pref > view_w + 0.01f) {
        const float target = std::max(0.0f, view_w - gaps);
        const float min_sum =
            static_cast<float>(count) * kTabMinWidth;
        const float extra = std::max(0.0f, target - min_sum);
        float pool = 0.0f;
        for (int i = 0; i < count; ++i)
          pool += pref[i] - kTabMinWidth;
        const float factor =
            pool > 0.0f ? std::min(1.0f, extra / pool) : 0.0f;
        for (int i = 0; i < count; ++i)
          widths[i] = kTabMinWidth + (pref[i] - kTabMinWidth) * factor;
      }
    }
  }

  scroll_offset_ = std::clamp(scroll_offset_, 0.0f, max_scroll_);
  float x = viewport_rect_.x - scroll_offset_;
  const float close_y = std::max(0.0f, (s.h - kCloseSize) * 0.5f);
  for (int i = 0; i < count; ++i) {
    tab_rects_[i] = {x, 0.0f, widths[i], s.h};
    if (on_close_) {
      close_rects_[i] = {x + widths[i] - kCloseMargin - kCloseSize, close_y,
                         kCloseSize, kCloseSize};
    } else {
      close_rects_[i] = {};
    }
    x += widths[i] + kTabGap;
  }

  if ((hover_.kind == HitKind::Tab || hover_.kind == HitKind::Close) &&
      (hover_.index < 0 || hover_.index >= count))
    hover_ = {};
  if (hover_.kind == HitKind::Close && !on_close_) hover_ = {};
  if (hover_.kind == HitKind::Add && add_rect_.w <= 0.0f) hover_ = {};
  if ((hover_.kind == HitKind::ScrollLeft ||
       hover_.kind == HitKind::ScrollRight) &&
      !overflow_)
    hover_ = {};
  if (pressed_.kind == HitKind::Close || pressed_.kind == HitKind::Tab) {
    if (pressed_.index < 0 || pressed_.index >= count) pressed_ = {};
  }
  if (pressed_.kind == HitKind::Close && !on_close_) pressed_ = {};
  if (pressed_.kind == HitKind::Add && add_rect_.w <= 0.0f) pressed_ = {};
  if ((pressed_.kind == HitKind::ScrollLeft ||
       pressed_.kind == HitKind::ScrollRight) &&
      !overflow_)
    pressed_ = {};
}

void TabStrip::ensure_selected_visible() {
  if (selected_ < 0 || selected_ >= static_cast<int>(tab_rects_.size()) ||
      max_scroll_ <= 0.0f)
    return;
  const Rect tr = tab_rects_[selected_];
  const float left = viewport_rect_.x;
  const float right = viewport_rect_.right();
  float next = scroll_offset_;
  if (tr.x < left)
    next -= left - tr.x;
  else if (tr.right() > right)
    next += tr.right() - right;
  next = std::clamp(next, 0.0f, max_scroll_);
  if (next != scroll_offset_) {
    scroll_offset_ = next;
    update_geometry();
  }
}

void TabStrip::notify_selection_change(int old_selected) {
  const bool focused = root() && root()->focused() == this;
  const a11y::Change changes =
      focused ? (a11y::Change::Selected | a11y::Change::Focused)
              : a11y::Change::Selected;
  if (old_selected >= 0)
    a11y::notify_node(tab_virtual_id(old_selected), changes);
  if (selected_ >= 0)
    a11y::notify_node(tab_virtual_id(selected_), changes);
}

void TabStrip::select_from_input(int index) {
  if (index < 0 || index >= item_count() || selected_ == index) return;
  const int old_selected = selected_;
  selected_ = index;
  update_geometry();
  ensure_selected_visible();
  notify_selection_change(old_selected);
  a11y::notify(*this, a11y::Change::Selection | a11y::Change::Value);
  invalidate();
  if (on_changed_) {
    const auto cb = on_changed_;
    const int now = selected_;
    cb(now);
  }
}

bool TabStrip::scroll_by(float delta) {
  update_geometry();
  const float next =
      std::clamp(scroll_offset_ + delta, 0.0f, max_scroll_);
  if (next == scroll_offset_) return false;
  scroll_offset_ = next;
  update_geometry();
  invalidate();
  return true;
}

uint64_t TabStrip::tab_virtual_id(int index) const {
  return a11y::make_virtual_id(a11y_id(), static_cast<uint32_t>(index));
}

uint64_t TabStrip::close_virtual_id(int index) const {
  return a11y::make_virtual_id(
      a11y_id(), kCloseVirtualFlag | static_cast<uint32_t>(index));
}

TabStrip::HitTarget TabStrip::hit_target(Point p) const {
  const Size s = size();
  if (!Rect{0.0f, 0.0f, s.w, s.h}.contains(p)) return {};
  if (add_rect_.w > 0.0f && add_rect_.contains(p))
    return {HitKind::Add, -1};
  if (overflow_) {
    if (scroll_left_rect_.w > 0.0f && scroll_left_rect_.contains(p))
      return {HitKind::ScrollLeft, -1};
    if (scroll_right_rect_.w > 0.0f && scroll_right_rect_.contains(p))
      return {HitKind::ScrollRight, -1};
  }
  if (!viewport_rect_.contains(p)) return {};
  for (int i = 0; i < static_cast<int>(tab_rects_.size()); ++i) {
    if (!tab_rects_[i].contains(p)) continue;
    if (close_rects_[i].contains(p)) return {HitKind::Close, i};
    return {HitKind::Tab, i};
  }
  return {};
}

bool TabStrip::on_mouse(const MouseEvent& e) {
  const auto set_hover = [&](HitTarget hit) {
    if (hover_.kind == hit.kind && hover_.index == hit.index) return;
    hover_ = hit;
    invalidate();
  };
  switch (e.kind) {
    case MouseKind::Move: {
      const HitTarget hit = hit_target(e.pos);
      set_hover(hit);
      if (pressed_.kind != HitKind::None &&
          (hit.kind != pressed_.kind || hit.index != pressed_.index)) {
        pressed_ = {};
        invalidate();
      }
      return true;
    }
    case MouseKind::Leave: {
      const bool had_hover = hover_.kind != HitKind::None;
      const bool had_press = pressed_.kind != HitKind::None;
      if (had_hover) hover_ = {};
      if (had_press) pressed_ = {};
      if (had_hover || had_press) invalidate();
      return had_hover || had_press;
    }
    case MouseKind::Down: {
      const HitTarget hit = hit_target(e.pos);
      set_hover(hit);
      if (e.button == MouseButton::Left) {
        if (hit.kind == HitKind::Tab) {
          select_from_input(hit.index);
          return true;
        }
        if (hit.kind == HitKind::Close || hit.kind == HitKind::Add ||
            hit.kind == HitKind::ScrollLeft ||
            hit.kind == HitKind::ScrollRight) {
          if (pressed_.kind != HitKind::None &&
              pressed_.button != e.button)
            return true;
          pressed_ = {hit.kind, hit.index, e.button};
          invalidate();
          return true;
        }
        pressed_ = {};
        return false;
      }
      if (e.button == MouseButton::Middle) {
        if (hit.kind == HitKind::Tab || hit.kind == HitKind::Close) {
          if (!on_close_) return true;
          if (pressed_.kind != HitKind::None &&
              pressed_.button != e.button)
            return true;
          pressed_ = {hit.kind, hit.index, e.button};
          invalidate();
          return true;
        }
        return false;
      }
      if (e.button == MouseButton::Right) {
        if (hit.kind == HitKind::Tab || hit.kind == HitKind::Close) {
          const int index = hit.index;
          const Point root_point = point_to_root(e.pos);
          if (on_context_) {
            const auto cb = on_context_;
            cb(index, root_point);
          }
          return true;
        }
        return false;
      }
      return false;
    }
    case MouseKind::Up: {
      const PressState press = pressed_;
      if (press.kind == HitKind::None) return false;
      if (e.button != press.button) return true;
      const HitTarget hit = hit_target(e.pos);
      pressed_ = {};
      invalidate();
      if (hit.kind != press.kind || hit.index != press.index) return true;
      switch (press.kind) {
        case HitKind::Tab:
        case HitKind::Close: {
          const int index = press.index;
          if (on_close_) {
            const auto cb = on_close_;
            cb(index);
          }
          return true;
        }
        case HitKind::Add: {
          if (on_add_) {
            const auto cb = on_add_;
            cb();
          }
          return true;
        }
        case HitKind::ScrollLeft:
          scroll_by(-kScrollStep);
          return true;
        case HitKind::ScrollRight:
          scroll_by(kScrollStep);
          return true;
        case HitKind::None:
          return true;
      }
      return true;
    }
    case MouseKind::Wheel: {
      if (max_scroll_ <= 0.0f) return false;
      const float before = scroll_offset_;
      scroll_by(-e.wheel_delta * kWheelStep);
      return scroll_offset_ != before ||
             (e.wheel_delta > 0.0f ? before > 0.0f
                                   : before < max_scroll_);
    }
  }
  return false;
}

bool TabStrip::on_key(const KeyEvent& e) {
  if (e.kind != KeyKind::Down) return false;
  if (e.ctrl || e.alt || e.accel) return false;
  const int count = item_count();
  if (count <= 0) return false;
  switch (e.vk) {
    case kKeyLeft: {
      if (selected_ < 0) return false;
      const int next = (selected_ - 1 + count) % count;
      if (next != selected_) select_from_input(next);
      return true;
    }
    case kKeyRight: {
      if (selected_ < 0) return false;
      const int next = (selected_ + 1) % count;
      if (next != selected_) select_from_input(next);
      return true;
    }
    case kKeyHome:
      if (selected_ != 0) select_from_input(0);
      return true;
    case kKeyEnd:
      if (selected_ != count - 1) select_from_input(count - 1);
      return true;
    case kKeyDelete:
      if (selected_ < 0 || selected_ >= count) return false;
      if (on_close_) {
        const int index = selected_;
        const auto cb = on_close_;
        cb(index);
      }
      return true;
    default:
      return false;
  }
}

void TabStrip::on_focus() {
  if (selected_ >= 0 && selected_ < item_count())
    a11y::notify_node(tab_virtual_id(selected_), a11y::Change::Focused);
  else
    a11y::notify_node(a11y_id(), a11y::Change::Focused);
}

void TabStrip::on_blur() {
  pressed_ = {};
  if (selected_ >= 0 && selected_ < item_count())
    a11y::notify_node(tab_virtual_id(selected_), a11y::Change::Focused);
}

void TabStrip::on_paint(Canvas& canvas) {
  const ThemeColors& t = Theme::colors();
  const Size s = size();
  if (s.w <= 0.0f || s.h <= 0.0f) return;
  const Color bar_bg = mix(t.chrome, t.bevel_shadow, 0.16f);
  canvas.fill_rect({0.0f, 0.0f, s.w, s.h}, bar_bg);
  canvas.fill_rect({0.0f, s.h - 1.0f, s.w, 1.0f}, t.card_border);

  if (viewport_rect_.w > 0.0f && viewport_rect_.h > 0.0f) {
    canvas.save();
    canvas.push_clip(viewport_rect_);
    for (int i = 0; i < item_count(); ++i) {
      const Rect tr = i < static_cast<int>(tab_rects_.size())
                          ? tab_rects_[i]
                          : Rect{};
      if (tr.is_empty() || tr.right() <= viewport_rect_.x ||
          tr.x >= viewport_rect_.right())
        continue;
      const bool active = i == selected_;
      const bool hover_tab =
          hover_.kind == HitKind::Tab && hover_.index == i;
      const Rect vr = active
                          ? tr
                          : Rect{tr.x, tr.y + 2.0f, tr.w,
                                 std::max(0.0f, tr.h - 2.0f)};
      if (vr.w <= 0.0f || vr.h <= 0.0f) continue;
      const Color fill =
          active
              ? t.card
              : (hover_tab ? mix(t.button_hover, t.panel, 0.55f)
                           : mix(t.button, t.panel, 0.55f));
      fill_top_rounded(canvas, vr, 4.0f, t.control_border);
      fill_top_rounded(canvas, vr.inset(1.0f), 3.0f, fill);

      const FontSpec font{kFontSize, active, false};
      const float max_text_w =
          std::max(0.0f,
                   tr.w - tab_overhead(static_cast<bool>(on_close_)));
      const std::string shown =
          ellipsize(canvas, items_[i], font, max_text_w);
      if (!shown.empty()) {
        const float baseline = tr.y + tr.h * 0.5f + kFontSize * 0.35f;
        canvas.draw_text(shown, {tr.x + kTabPadLeft, baseline}, font,
                         active ? t.text : t.text_dim);
      }

      if (on_close_) {
        const Rect cr = i < static_cast<int>(close_rects_.size())
                            ? close_rects_[i]
                            : Rect{};
        if (cr.w > 0.0f && cr.h > 0.0f) {
          const bool hot_close =
              hover_.kind == HitKind::Close && hover_.index == i;
          if (hot_close)
            canvas.fill_rounded_rect(
                cr, 3.0f, mix(t.button_hover, t.danger, 0.18f));
          const Color x_color = hot_close ? t.danger : t.text_dim;
          const Point center{cr.x + cr.w * 0.5f, cr.y + cr.h * 0.5f};
          canvas.stroke_line({center.x - 3.2f, center.y - 3.2f},
                             {center.x + 3.2f, center.y + 3.2f}, x_color,
                             1.4f);
          canvas.stroke_line({center.x + 3.2f, center.y - 3.2f},
                             {center.x - 3.2f, center.y + 3.2f}, x_color,
                             1.4f);
        }
      }
    }
    const bool focused = root() && root()->focused() == this;
    if (focused) {
      if (selected_ >= 0 &&
          selected_ < static_cast<int>(tab_rects_.size())) {
        const Rect tr = tab_rects_[selected_];
        if (tr.w > 6.0f && tr.h > 6.0f) {
          widget_style::stroke_dotted_rect(
              canvas, {tr.x + 3.0f, tr.y + 3.0f, tr.w - 6.0f, tr.h - 6.0f},
              t.text);
        }
      } else if (viewport_rect_.w > 6.0f && viewport_rect_.h > 6.0f) {
        widget_style::stroke_dotted_rect(canvas, viewport_rect_.inset(3.0f),
                                         t.text);
      }
    }
    canvas.pop_clip();
    canvas.restore();
  }

  if (overflow_) {
    const auto paint_scroll = [&](const Rect& r, bool left, bool enabled,
                                  bool hovered, bool pressed) {
      widget_style::paint_button(canvas, r, enabled, hovered, pressed, false,
                                 false);
      const Color arrow =
          enabled ? (hovered ? t.accent_strong : t.text_dim)
                  : t.text_disabled;
      const Point c{r.x + r.w * 0.5f, r.y + r.h * 0.5f};
      const float dx = left ? 2.0f : -2.0f;
      canvas.stroke_line({c.x + dx, c.y - 3.5f}, {c.x - dx, c.y}, arrow,
                         1.5f);
      canvas.stroke_line({c.x - dx, c.y}, {c.x + dx, c.y + 3.5f}, arrow,
                         1.5f);
    };
    paint_scroll(scroll_left_rect_, true, scroll_offset_ > 0.5f,
                 hover_.kind == HitKind::ScrollLeft,
                 pressed_.kind == HitKind::ScrollLeft);
    paint_scroll(scroll_right_rect_, false,
                 scroll_offset_ < max_scroll_ - 0.5f,
                 hover_.kind == HitKind::ScrollRight,
                 pressed_.kind == HitKind::ScrollRight);
  }

  if (add_rect_.w > 0.0f) {
    const bool hovered = hover_.kind == HitKind::Add;
    const bool pressed = pressed_.kind == HitKind::Add;
    widget_style::paint_button(canvas, add_rect_, true, hovered, pressed,
                               false, false);
    const Color plus = hovered ? t.accent_strong : t.text_dim;
    const Point c{add_rect_.x + add_rect_.w * 0.5f,
                  add_rect_.y + add_rect_.h * 0.5f};
    canvas.stroke_line({c.x - 4.5f, c.y}, {c.x + 4.5f, c.y}, plus, 1.5f);
    canvas.stroke_line({c.x, c.y - 4.5f}, {c.x, c.y + 4.5f}, plus, 1.5f);
  }
}

std::string TabStrip::a11y_name() const {
  return accessible_name_.empty() ? "Tabs" : accessible_name_;
}

std::string TabStrip::a11y_value() const {
  if (selected_ < 0 || selected_ >= item_count()) return {};
  return items_[selected_];
}

a11y::Action TabStrip::a11y_actions() const {
  return a11y::Action::Increment | a11y::Action::Decrement;
}

bool TabStrip::a11y_perform(a11y::Action action, std::string_view value,
                            double number) {
  if (action == a11y::Action::Increment || action == a11y::Action::Decrement) {
    const int count = item_count();
    if (count <= 0 || selected_ < 0) return false;
    const int delta = action == a11y::Action::Increment ? 1 : -1;
    const int next = (selected_ + delta + count) % count;
    if (next != selected_) select_from_input(next);
    return true;
  }
  return View::a11y_perform(action, value, number);
}

void TabStrip::a11y_virtual_children(const RootView& root, Point origin,
                                     std::vector<a11y::Node>& out) const {
  const int count = item_count();
  const bool focused = root.focused() == this;
  for (int i = 0; i < count; ++i) {
    const Rect tr = i < static_cast<int>(tab_rects_.size())
                        ? tab_rects_[i]
                        : Rect{};
    a11y::Node tab;
    tab.id = tab_virtual_id(i);
    tab.role = a11y::Role::Tab;
    tab.name = items_[i];
    tab.bounds = {origin.x + tr.x, origin.y + tr.y, tr.w, tr.h};
    tab.enabled = true;
    tab.selected = i == selected_;
    tab.focused = focused && i == selected_;
    tab.index_in_set = static_cast<size_t>(i);
    tab.item_count = static_cast<size_t>(count);
    tab.actions = a11y::Action::Select | a11y::Action::Press;
    out.push_back(std::move(tab));

    if (on_close_) {
      const Rect cr = i < static_cast<int>(close_rects_.size())
                          ? close_rects_[i]
                          : Rect{};
      a11y::Node close;
      close.id = close_virtual_id(i);
      close.role = a11y::Role::Button;
      close.name = items_[i].empty() ? "Close tab" : "Close " + items_[i];
      close.bounds = {origin.x + cr.x, origin.y + cr.y, cr.w, cr.h};
      close.enabled = true;
      close.actions = a11y::Action::Press;
      out.push_back(std::move(close));
    }
  }
  if (overflow_) {
    const auto add_scroll = [&](uint64_t id, const char* name,
                                const Rect& r, bool enabled) {
      a11y::Node node;
      node.id = id;
      node.role = a11y::Role::Button;
      node.name = name;
      node.bounds = {origin.x + r.x, origin.y + r.y, r.w, r.h};
      node.enabled = enabled;
      node.actions = enabled ? a11y::Action::Press : a11y::Action::None;
      out.push_back(std::move(node));
    };
    add_scroll(a11y::make_virtual_id(a11y_id(), kScrollLeftVirtualId),
               "Scroll tabs left", scroll_left_rect_,
               scroll_offset_ > 0.5f);
    add_scroll(a11y::make_virtual_id(a11y_id(), kScrollRightVirtualId),
               "Scroll tabs right", scroll_right_rect_,
               scroll_offset_ < max_scroll_ - 0.5f);
  }
  if (add_rect_.w > 0.0f) {
    a11y::Node node;
    node.id = a11y::make_virtual_id(a11y_id(), kAddVirtualId);
    node.role = a11y::Role::Button;
    node.name = "Add tab";
    node.bounds = {origin.x + add_rect_.x, origin.y + add_rect_.y,
                   add_rect_.w, add_rect_.h};
    node.enabled = true;
    node.actions = a11y::Action::Press;
    out.push_back(std::move(node));
  }
}

bool TabStrip::a11y_perform_virtual(uint64_t id, a11y::Action action,
                                    std::string_view value, double number) {
  (void)value;
  (void)number;
  if (!a11y::is_virtual_id(id)) return false;
  const uint32_t low = static_cast<uint32_t>(id & 0xffffffffu);
  if (low == kAddVirtualId) {
    if (action != a11y::Action::Press || !on_add_ || add_rect_.w <= 0.0f)
      return false;
    const auto cb = on_add_;
    cb();
    return true;
  }
  if (low == kScrollLeftVirtualId || low == kScrollRightVirtualId) {
    if (action != a11y::Action::Press || !overflow_ || max_scroll_ <= 0.0f)
      return false;
    const bool left = low == kScrollLeftVirtualId;
    if (left ? scroll_offset_ <= 0.5f
             : scroll_offset_ >= max_scroll_ - 0.5f)
      return false;
    scroll_by(left ? -kScrollStep : kScrollStep);
    return true;
  }
  if (low & kCloseVirtualFlag) {
    if (action != a11y::Action::Press) return false;
    const int index = static_cast<int>(low & ~kCloseVirtualFlag);
    if (index < 0 || index >= item_count() || !on_close_) return false;
    const auto cb = on_close_;
    cb(index);
    return true;
  }
  const int index = static_cast<int>(low);
  if (index < 0 || index >= item_count()) return false;
  if (action != a11y::Action::Press && action != a11y::Action::Select)
    return false;
  if (selected_ != index) select_from_input(index);
  return true;
}

}  // namespace kumiko
