#include "kumikokit/ui/tabs.h"

#include <algorithm>

#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/measure.h"
#include "kumikokit/theme.h"

namespace kumiko {

namespace {
constexpr float kTabTop = 27.0f;
constexpr float kTabStartX = 0.0f;
constexpr float kTabFontSize = 12.0f;
}  // namespace

View* Tabs::add_tab(std::string label, std::unique_ptr<View> content) {
  View* raw = add_child(std::move(content));
  tabs_.push_back({std::move(label), raw});
  if (tabs_.size() == 1) selected_ = 0;
  const int index = static_cast<int>(tabs_.size()) - 1;
  raw->set_visible(index == selected_);
  if (size().w > 1 && size().h > 1) layout();
  a11y::notify(*this, a11y::Change::Structure | a11y::Change::Value);
  invalidate();
  return raw;
}

const std::string& Tabs::tab_label(int index) const {
  static const std::string empty;
  if (index < 0 || index >= static_cast<int>(tabs_.size())) return empty;
  return tabs_[index].label;
}

float Tabs::tab_width(int index) const {
  if (index < 0 || index >= static_cast<int>(tabs_.size())) return 0.0f;
  return measure_ui_text(tabs_[index].label, kTabFontSize) + 28.0f;
}

Rect Tabs::tab_rect(int index) const {
  if (index < 0 || index >= static_cast<int>(tabs_.size())) return {};
  float x = kTabStartX;
  for (int i = 0; i < index; ++i) x += tab_width(i) + 2.0f;
  const float w = tab_width(index);
  if (index == selected_) {
    return {x, 0.0f, w, 28.0f};
  }
  return {x, 2.0f, w, 26.0f};
}

Rect Tabs::panel_rect() const {
  const Size s = size();
  return {0.0f, kTabTop, s.w, s.h - kTabTop};
}

void Tabs::set_page_inset(float inset) {
  inset = std::max(0.0f, inset);
  if (page_inset_ == inset) return;
  page_inset_ = inset;
  layout();
  invalidate();
}

void Tabs::set_page_top_offset(float offset) {
  offset = std::max(0.0f, offset);
  if (page_top_offset_ == offset) return;
  page_top_offset_ = offset;
  layout();
  invalidate();
}

void Tabs::set_selected(int index) {
  if (index < 0 || index >= static_cast<int>(tabs_.size()))
    return;
  if (selected_ == index) return;
  selected_ = index;
  for (int i = 0; i < static_cast<int>(tabs_.size()); ++i) {
    tabs_[i].page->set_visible(i == selected_);
  }
  a11y::notify(*this, a11y::Change::Selection | a11y::Change::Value);
  layout();
  invalidate();
  if (on_changed_) on_changed_(selected_);
}

bool Tabs::a11y_perform(a11y::Action action, std::string_view value,
                        double number) {
  if (action == a11y::Action::Increment || action == a11y::Action::Decrement) {
    if (tabs_.empty()) return false;
    const int count = static_cast<int>(tabs_.size());
    const int delta = action == a11y::Action::Increment ? 1 : -1;
    const int next = (selected_ + delta + count) % count;
    set_selected(next);
    return true;
  }
  return View::a11y_perform(action, value, number);
}

void Tabs::layout() {
  const Size s = size();
  const Rect panel = panel_rect();
  for (int i = 0; i < static_cast<int>(tabs_.size()); ++i) {
    View* page = tabs_[i].page;
    const float px = page_inset_;
    const float py = panel.y + page_top_offset_;
    const float pw = std::max(0.0f, s.w - 2.0f * page_inset_);
    const float ph = std::max(0.0f, s.h - py - page_inset_);
    page->set_bounds({px, py, pw, ph});
  }
  View::layout();
}

void Tabs::on_paint(Canvas& canvas) {
  const ThemeColors& t = Theme::colors();
  const Size s = size();
  if (s.w <= 2 || s.h <= 2) return;
  const Rect panel = panel_rect();
  canvas.fill_rounded_rect(panel, 4.0f, t.control_border);
  canvas.fill_rounded_rect(panel.inset(1.0f), 3.0f, t.card);
  // The tab strip starts flush at x=0, so the panel's top-left corner
  // is square and joins the first tab's left edge.
  canvas.fill_rect({panel.x, panel.y, 4.0f, 4.0f}, t.control_border);
  canvas.fill_rect({panel.x + 1.0f, panel.y + 1.0f, 4.0f, 4.0f}, t.card);

  auto fill_top_rounded = [&](const Rect& rr, float radius, Color color) {
    if (rr.w <= 0 || rr.h <= 0) return;
    radius = std::min(radius, std::min(rr.w * 0.5f, rr.h * 0.5f));
    const float cap_h = std::min(rr.h, radius * 2.0f);
    canvas.fill_rounded_rect({rr.x, rr.y, rr.w, cap_h}, radius, color);
    if (rr.h > radius)
      canvas.fill_rect({rr.x, rr.y + radius, rr.w, rr.h - radius}, color);
  };

  auto paint_tab_shape = [&](const Rect& rr, Color fill) {
    fill_top_rounded(rr, 4.0f, t.control_border);
    fill_top_rounded(rr.inset(1.0f), 3.0f, fill);
  };

  auto paint_inactive = [&](int index) {
    const Rect tr = tab_rect(index);
    const Color fill = mix(t.button, t.panel, 0.55f);
    paint_tab_shape(tr, fill);
    canvas.stroke_line({tr.x + 3.0f, tr.y + 1.5f},
                       {tr.right() - 3.0f, tr.y + 1.5f},
                       with_alpha(t.bevel_light, 155), 1.0f);
  };

  auto paint_active = [&](int index) {
    const Rect tr = tab_rect(index);
    paint_tab_shape(tr, t.card);
    // Open the tab into the panel: remove its bottom border and the
    // panel's top border across the interior, keeping the side borders.
    const float seam_top = tr.y + tr.h - 3.0f;
    const float seam_bottom = panel.y + 2.0f;
    if (seam_bottom > seam_top) {
      canvas.fill_rect({tr.x + 1.0f, seam_top, tr.w - 2.0f,
                        seam_bottom - seam_top},
                       t.card);
    }
    canvas.stroke_line({tr.x + 3.0f, tr.y + 1.5f},
                       {tr.right() - 3.0f, tr.y + 1.5f},
                       with_alpha(t.bevel_light, 185), 1.0f);
  };

  for (int i = 0; i < static_cast<int>(tabs_.size()); ++i) {
    if (i != selected_) paint_inactive(i);
  }
  if (selected_ >= 0 && selected_ < static_cast<int>(tabs_.size())) {
    paint_active(selected_);
  }

  for (int i = 0; i < static_cast<int>(tabs_.size()); ++i) {
    const Rect tr = tab_rect(i);
    const bool active = i == selected_;
    const float tw = measure_ui_text(tabs_[i].label,
                                     active ? FontSpec{kTabFontSize, true}
                                            : FontSpec{kTabFontSize});
    canvas.draw_text(tabs_[i].label,
                     {tr.x + (tr.w - tw) * 0.5f, 19.0f},
                     FontSpec{kTabFontSize, active, false},
                     active ? t.text : t.text_dim);
  }
}

bool Tabs::on_mouse(const MouseEvent& e) {
  if (e.kind != MouseKind::Down || e.button != MouseButton::Left)
    return false;
  if (e.pos.y < 0 || e.pos.y > kTabTop) return false;
  for (int i = 0; i < static_cast<int>(tabs_.size()); ++i) {
    const Rect tr = tab_rect(i);
    if (e.pos.x >= tr.x && e.pos.x < tr.x + tr.w) {
      set_selected(i);
      return true;
    }
  }
  return false;
}

}  // namespace kumiko
