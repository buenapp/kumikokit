#include "kumikokit/ui/textview.h"

#include "kumikokit/canvas.h"
#include "kumikokit/clipboard.h"
#include "kumikokit/events.h"
#include "kumikokit/theme.h"

namespace kumiko {

TextView::TextView() : clipboard_(&Clipboard::instance()) {
  layout_.set_base_style({13}, Theme::colors().text);
}

void TextView::set_runs(std::vector<text::Run> runs) {
  layout_.set_runs(std::move(runs));
  laid_width_ = -1;
  clear_selection();
  invalidate();
}

void TextView::set_plain_text(std::string text) {
  set_runs({{std::move(text),
             {layout_.base_font(), layout_.base_color(), false, {}}}});
}

void TextView::set_base_style(FontSpec font, Color color) {
  layout_.set_base_style(font, color);
  laid_width_ = -1;
  invalidate();
}

void TextView::set_selectable(bool selectable) {
  selectable_ = selectable;
  if (!selectable_) clear_selection();
}

void TextView::set_on_link_clicked(
    std::function<void(std::string_view href)> cb) {
  on_link_ = std::move(cb);
}

std::pair<uint32_t, uint32_t> TextView::selection() const {
  if (!has_selection_ || anchor_ == caret_) return {0, 0};
  return anchor_ < caret_ ? std::pair{anchor_, caret_}
                          : std::pair{caret_, anchor_};
}

std::string TextView::selected_text() const {
  auto [b, e] = selection();
  return layout_.text_range(b, e);
}

void TextView::select_all() {
  has_selection_ = true;
  anchor_ = 0;
  caret_ = layout_.glyph_count();
  invalidate();
}

void TextView::clear_selection() {
  has_selection_ = false;
  anchor_ = caret_ = 0;
  invalidate();
}

float TextView::preferred_height_for_width(float width) const {
  auto* self = const_cast<TextView*>(this);
  if (self->laid_width_ != width) {
    self->layout_.layout(width);
    self->laid_width_ = width;
  }
  return layout_.height();
}

void TextView::layout() {
  ensure_layout();
  View::layout();
}

void TextView::ensure_layout() {
  const float w = size().w;
  if (laid_width_ != w) {
    layout_.layout(w);
    laid_width_ = w;
  }
}

void TextView::on_paint(Canvas& canvas) {
  ensure_layout();
  auto [b, e] = selection();
  if (b != e)
    layout_.draw_selection(canvas, {0, 0}, b, e, Theme::colors().selection);
  layout_.draw(canvas, {0, 0});
}

bool TextView::on_mouse(const MouseEvent& e) {
  if (e.kind == MouseKind::Down && e.button == MouseButton::Left) {
    ensure_layout();
    armed_href_.clear();
    for (const text::Fragment* f : layout_.fragments_at(e.pos))
      if (f->link) armed_href_ = f->href;
    if (selectable_) {
      anchor_ = caret_ = layout_.caret_pos_for(e.pos);
      has_selection_ = true;
      dragging_ = true;
    }
    return true;
  }
  if (e.kind == MouseKind::Move && dragging_) {
    caret_ = layout_.caret_pos_for(e.pos);
    invalidate();
    return true;
  }
  if (e.kind == MouseKind::Up && e.button == MouseButton::Left) {
    const bool was_dragging = dragging_;
    dragging_ = false;
    if (selectable_ && anchor_ == caret_) clear_selection();
    const std::string href = std::move(armed_href_);
    armed_href_.clear();
    if (href.empty() || !on_link_ || (was_dragging && anchor_ != caret_))
      return true;
    bool hit = false;
    for (const text::Fragment* f : layout_.fragments_at(e.pos))
      hit = hit || (f->link && f->href == href);
    if (hit) {
      const auto cb = on_link_;  // the handler may delete this view
      cb(href);
    }
    return true;
  }
  return false;
}

bool TextView::on_key(const KeyEvent& e) {
  if (e.kind == KeyKind::Down && e.accel && (e.vk == 'C' || e.vk == 'c')) {
    const std::string sel = selected_text();
    if (!sel.empty()) clipboard_->set_text(sel);
    return true;
  }
  return false;
}

}  // namespace kumiko
