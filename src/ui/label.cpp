#include "kumikokit/ui/label.h"

#include <algorithm>

#include "kumikokit/measure.h"
#include "kumikokit/theme.h"

namespace kumiko {

namespace {

constexpr float kSingleLineTabLayoutWidth = 1.0e9f;

}  // namespace

Label::Label(std::string text) : text_(std::move(text)) {}

void Label::set_text(std::string text) {
  if (text == text_) return;
  text_ = std::move(text);
  laid_width_ = -1;
  a11y::notify(*this, a11y::Change::Name);
  invalidate();
}

Size Label::preferred_size() const {
  if (!has_tab()) return {measure_ui_text(text_, font_), ui_line_height(font_)};
  const Color c = has_color_ ? color_ : Theme::colors().text;
  ensure_layout(kSingleLineTabLayoutWidth, c);
  float width = 0;
  for (const text::Fragment& fragment : layout_.fragments())
    width = std::max(width, fragment.bounds.x + fragment.bounds.w);
  return {width, ui_line_height(font_)};
}

float Label::preferred_height_for_width(float width) const {
  if (!wrap_) return ui_line_height(font_);
  ensure_layout(width, has_color_ ? color_ : Theme::colors().text);
  return layout_.height();
}

void Label::on_paint(Canvas& canvas) {
  const Color c = has_color_ ? color_ : Theme::colors().text;
  if (wrap_) {
    ensure_layout(size().w, c);
    layout_.draw_backgrounds(canvas, {0, 0});
    layout_.draw(canvas, {0, 0});
    return;
  }
  const float baseline = size().h / 2 + font_.size * 0.35f;
  if (has_tab()) {
    ensure_layout(kSingleLineTabLayoutWidth, c);
    const float line_height = layout_.lines().empty()
                                  ? ui_line_height(font_)
                                  : layout_.lines()[0].height;
    const Point origin{0, baseline - line_height * 0.8f};
    layout_.draw_backgrounds(canvas, origin);
    layout_.draw(canvas, origin);
    return;
  }
  canvas.draw_text(text_, {0, baseline}, font_, c);
}

void Label::ensure_layout(float width, Color c) const {
  if (laid_width_ == width && laid_color_ == c) return;
  layout_.set_base_style(font_, c);
  layout_.set_tab_width(4);
  layout_.set_runs(
      {{text_, {font_, c, false, {}, std::nullopt, false}}});
  layout_.layout(width);
  laid_width_ = width;
  laid_color_ = c;
}

}  // namespace kumiko
