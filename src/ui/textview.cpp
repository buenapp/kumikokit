#include "kumikokit/ui/textview.h"

#include <algorithm>

#include "highlight_ranges.h"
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
  highlight_ranges_.clear();
  has_current_highlight_ = false;
  current_highlight_begin_ = 0;
  current_highlight_end_ = 0;
  clear_selection();
  invalidate();
}

void TextView::set_plain_text(std::string text) {
  set_runs({{std::move(text),
             {layout_.base_font(), layout_.base_color(), false, {},
              std::nullopt, false}}});
}

void TextView::set_base_style(FontSpec font, Color color) {
  layout_.set_base_style(font, color);
  laid_width_ = -1;
  invalidate();
}

void TextView::set_tab_width(int width) {
  if (width < 1 || width == layout_.tab_width()) return;
  const float old_laid_width = laid_width_;
  layout_.set_tab_width(width);
  if (old_laid_width >= 0.0f && old_laid_width == size().w) {
    laid_width_ = old_laid_width;
  } else {
    laid_width_ = -1;
    if (size().w > 0.0f) {
      layout_.layout(size().w);
      laid_width_ = size().w;
    }
  }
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

void TextView::set_on_click(std::function<void(size_t)> cb) {
  on_click_ = std::move(cb);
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

void TextView::set_selection(uint32_t begin, uint32_t end) {
  if (!selectable_ || dragging_) return;
  const uint32_t limit = layout_.glyph_count();
  begin = std::min(begin, limit);
  end = std::min(end, limit);
  if (begin > end) std::swap(begin, end);
  if (begin == end) {
    const bool had_selection = has_selection_ && anchor_ != caret_;
    has_selection_ = false;
    anchor_ = caret_ = 0;
    if (had_selection) invalidate();
    return;
  }
  if (has_selection_ && selection() == std::pair{begin, end}) return;
  has_selection_ = true;
  anchor_ = begin;
  caret_ = end;
  invalidate();
}

void TextView::set_highlights(std::vector<Range> ranges, int current) {
  bool has_current = false;
  uint32_t current_begin = 0, current_end = 0;
  auto normal = ui_detail::normalize_highlights<uint32_t>(
      ranges, current, layout_.glyph_count(), &has_current, &current_begin,
      &current_end);
  const bool same_current =
      has_current == has_current_highlight_ &&
      (!has_current || (current_begin == current_highlight_begin_ &&
                        current_end == current_highlight_end_));
  if (normal == highlight_ranges_ && same_current) return;
  highlight_ranges_ = std::move(normal);
  has_current_highlight_ = has_current;
  current_highlight_begin_ = current_begin;
  current_highlight_end_ = current_end;
  invalidate();
}

void TextView::clear_highlights() {
  if (highlight_ranges_.empty() && !has_current_highlight_) return;
  highlight_ranges_.clear();
  has_current_highlight_ = false;
  current_highlight_begin_ = 0;
  current_highlight_end_ = 0;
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
  const ThemeColors& theme = Theme::colors();
  layout_.draw_backgrounds(canvas, {0, 0});
  if (!highlight_ranges_.empty() || has_current_highlight_) {
    const Rect visible = visible_rect();
    const float visible_top = visible.y;
    const float visible_bottom = visible.bottom();
    if (visible_bottom > visible_top) {
      text::Layout::HighlightWork work;
      layout_.draw_highlights(
          canvas, {0, 0}, highlight_ranges_, has_current_highlight_,
          current_highlight_begin_, current_highlight_end_,
          theme.text_highlight, theme.text_highlight_current, visible_top,
          visible_bottom, &work);
      highlight_range_visits_ += work.range_visits;
      highlight_cluster_measures_ += work.cluster_measures;
    }
  }
  auto [b, e] = selection();
  if (b != e)
    layout_.draw_selection(canvas, {0, 0}, b, e, theme.selection);
  layout_.draw(canvas, {0, 0});
}

bool TextView::on_mouse(const MouseEvent& e) {
  if (e.kind == MouseKind::Down && e.button == MouseButton::Left) {
    ensure_layout();
    armed_href_.clear();
    for (const text::Fragment* f : layout_.fragments_at(e.pos))
      if (f->link) armed_href_ = f->href;
    pressed_ = true;
    pressed_on_link_ = !armed_href_.empty();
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
    const bool had_press = pressed_;
    const bool start_on_link = pressed_on_link_;
    pressed_ = false;
    pressed_on_link_ = false;
    const bool was_dragging = dragging_;
    dragging_ = false;
    const bool selected_drag =
        selectable_ && has_selection_ && anchor_ != caret_;
    if (selectable_ && anchor_ == caret_) clear_selection();
    const std::string href = std::move(armed_href_);
    armed_href_.clear();
    if (!href.empty() && on_link_ && !(was_dragging && selected_drag)) {
      bool hit = false;
      for (const text::Fragment* f : layout_.fragments_at(e.pos))
        hit = hit || (f->link && f->href == href);
      if (hit) {
        const auto cb = on_link_;  // the handler may delete this view
        cb(href);
        return true;
      }
    }
    const bool inside = e.pos.x >= 0 && e.pos.y >= 0 &&
                        e.pos.x < size().w && e.pos.y < size().h;
    if (had_press && inside && !selected_drag && !start_on_link &&
        on_click_) {
      ensure_layout();
      const uint32_t glyph = layout_.caret_pos_for(e.pos);
      const size_t offset = layout_.byte_offset_for_glyph(glyph);
      const auto cb = on_click_;  // may replace the text or delete this view
      cb(offset);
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
