#include "kumikokit/ui/codeview.h"

#include <algorithm>

#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/measure.h"
#include "kumikokit/theme.h"

namespace kumiko {

CodeView::CodeView() : clipboard_(&Clipboard::instance()) {
  layout_.set_base_style({13, false, true}, Theme::colors().text);
}

void CodeView::set_runs(std::vector<text::Run> runs) {
  layout_.set_runs(std::move(runs));
  laid_view_width_ = -1;
  laid_code_width_ = -1;
  clear_selection();
  invalidate();
}

void CodeView::set_plain_text(std::string text) {
  const FontSpec font = layout_.base_font();
  const Color color = layout_.base_color();
  set_runs({{std::move(text),
             {font, color, false, {}, std::nullopt, false}}});
}

void CodeView::set_base_style(FontSpec font, Color color) {
  layout_.set_base_style(font, color);
  laid_view_width_ = -1;
  laid_code_width_ = -1;
  invalidate();
}

void CodeView::set_tab_width(int width) {
  if (width < 1 || width == layout_.tab_width()) return;
  const float old_view_width = laid_view_width_;
  const float old_code_width = laid_code_width_;
  layout_.set_tab_width(width);
  if (old_view_width >= 0.0f && old_view_width == size().w &&
      old_code_width >= 0.0f) {
    laid_view_width_ = old_view_width;
    laid_code_width_ = old_code_width;
  } else {
    laid_view_width_ = -1;
    laid_code_width_ = -1;
    if (size().w > 0.0f) ensure_layout(size().w);
  }
  invalidate();
}

void CodeView::set_selectable(bool selectable) {
  selectable_ = selectable;
  if (!selectable_) clear_selection();
}

void CodeView::set_line_numbers(bool enabled) {
  if (line_numbers_ == enabled) return;
  line_numbers_ = enabled;
  laid_view_width_ = -1;
  laid_code_width_ = -1;
  invalidate();
}

void CodeView::set_padding(float padding) {
  padding = std::max(0.0f, padding);
  if (padding_ == padding) return;
  padding_ = padding;
  laid_view_width_ = -1;
  laid_code_width_ = -1;
  invalidate();
}

void CodeView::set_selection_color(Color color) {
  selection_color_ = color;
  invalidate();
}

void CodeView::set_gutter_color(Color color) {
  gutter_color_ = color;
  invalidate();
}

void CodeView::set_gutter_text_color(Color color) {
  gutter_text_color_ = color;
  invalidate();
}

void CodeView::set_gutter_separator_color(Color color) {
  gutter_separator_color_ = color;
  invalidate();
}

std::pair<uint32_t, uint32_t> CodeView::selection() const {
  if (!has_selection_ || anchor_ == caret_) return {0, 0};
  return anchor_ < caret_ ? std::pair{anchor_, caret_}
                          : std::pair{caret_, anchor_};
}

std::string CodeView::selected_text() const {
  auto [b, e] = selection();
  return layout_.text_range(b, e);
}

void CodeView::select_all() {
  has_selection_ = true;
  anchor_ = 0;
  caret_ = layout_.glyph_count();
  invalidate();
}

void CodeView::clear_selection() {
  if (!has_selection_ && anchor_ == 0 && caret_ == 0) return;
  has_selection_ = false;
  anchor_ = caret_ = 0;
  invalidate();
}

FontSpec CodeView::number_font() const {
  const FontSpec base = layout_.base_font();
  return {std::max(9.0f, base.size - 1.0f), false, true, false,
          base.family};
}

int CodeView::digits_for_lines() const {
  int lines = 1;
  for (char c : layout_.text())
    if (c == '\n') ++lines;
  int digits = 1;
  while (lines >= 10) {
    lines /= 10;
    ++digits;
  }
  return digits;
}

float CodeView::gutter_right() const {
  return padding_ +
         static_cast<float>(digits_for_lines()) *
             measure_ui_text("0", number_font());
}

float CodeView::separator_x() const {
  return line_numbers_ ? gutter_right() + 10.0f : 0.0f;
}

float CodeView::code_x() const {
  return line_numbers_ ? separator_x() + 12.0f : padding_;
}

float CodeView::code_width_for(float view_width) const {
  return std::max(1.0f, view_width - code_x() - padding_);
}

void CodeView::ensure_layout(float view_width) const {
  const float code_w = code_width_for(view_width);
  if (laid_view_width_ == view_width && laid_code_width_ == code_w) return;
  layout_.layout(code_w);
  laid_view_width_ = view_width;
  laid_code_width_ = code_w;
}

float CodeView::preferred_height_for_width(float width) const {
  ensure_layout(width);
  float h = layout_.height();
  if (h <= 0) h = ui_line_height(layout_.base_font());
  return h + 2.0f * padding_;
}

void CodeView::layout() {
  ensure_layout(size().w);
  View::layout();
}

void CodeView::on_paint(Canvas& canvas) {
  const ThemeColors& tc = Theme::colors();
  const Size s = size();
  ensure_layout(s.w);
  const Color surface = background_.value_or(tc.field_bg);
  canvas.fill_rect({0, 0, s.w, s.h}, surface);

  const Color gutter_background =
      gutter_color_.value_or(mix(surface, tc.panel, 0.55f));
  const Color gutter_separator =
      gutter_separator_color_.value_or(tc.bevel_shadow);
  const Color gutter_text = gutter_text_color_.value_or(tc.text_disabled);
  if (line_numbers_) {
    const float sx = separator_x();
    canvas.fill_rect({0, 0, sx, s.h}, gutter_background);
    canvas.stroke_line({sx + 0.5f, 0}, {sx + 0.5f, s.h}, gutter_separator,
                       1.0f);
  }

  const Point origin{code_x(), padding_};
  layout_.draw_backgrounds(canvas, origin);
  auto [b, e] = selection();
  if (b != e)
    layout_.draw_selection(canvas, origin, b, e,
                           selection_color_.value_or(tc.selection));
  layout_.draw(canvas, origin);

  if (line_numbers_) {
    const FontSpec nf = number_font();
    const float right = gutter_right();
    const auto& lines = layout_.lines();
    int logical = 1;
    uint32_t prev_start = 0;
    bool first_visual = true;
    for (size_t i = 0; i < lines.size(); ++i) {
      const auto& line = lines[i];
      if (i > 0) {
        const std::string gap =
            layout_.text_range(prev_start, line.glyph_start);
        if (gap.find('\n') != std::string::npos) {
          ++logical;
          first_visual = true;
        } else {
          first_visual = false;
        }
      } else {
        first_visual = true;
      }
      prev_start = line.glyph_start;
      if (!first_visual) continue;
      const std::string label = std::to_string(logical);
      const float tw = measure_ui_text(label, nf);
      const float baseline =
          padding_ + line.y + line.height * 0.8f;
      canvas.draw_text(label, {right - tw, baseline}, nf, gutter_text);
    }
  }
}

bool CodeView::on_mouse(const MouseEvent& e) {
  if (e.kind == MouseKind::Down && e.button == MouseButton::Left) {
    ensure_layout(size().w);
    if (selectable_) {
      const Point local{e.pos.x - code_x(), e.pos.y - padding_};
      anchor_ = caret_ = layout_.caret_pos_for(local);
      has_selection_ = true;
      dragging_ = true;
      invalidate();
    }
    return true;
  }
  if (e.kind == MouseKind::Move && dragging_) {
    ensure_layout(size().w);
    const Point local{e.pos.x - code_x(), e.pos.y - padding_};
    caret_ = layout_.caret_pos_for(local);
    invalidate();
    return true;
  }
  if (e.kind == MouseKind::Up && e.button == MouseButton::Left) {
    dragging_ = false;
    if (selectable_ && anchor_ == caret_) clear_selection();
    return true;
  }
  return false;
}

bool CodeView::on_key(const KeyEvent& e) {
  if (e.kind != KeyKind::Down || !e.accel) return false;
  if (e.vk == 'C' || e.vk == 'c') {
    const std::string sel = selected_text();
    if (!sel.empty()) clipboard_->set_text(sel);
    return true;
  }
  if (e.vk == 'A' || e.vk == 'a') {
    if (selectable_) select_all();
    return true;
  }
  return false;
}

}  // namespace kumiko
