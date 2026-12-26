#include "kumikokit/ui/label.h"

#include "kumikokit/measure.h"
#include "kumikokit/theme.h"

namespace kumiko {

Label::Label(std::string text) : text_(std::move(text)) {}

void Label::set_text(std::string text) {
  if (text == text_) return;
  text_ = std::move(text);
  laid_width_ = -1;
  a11y::notify(*this, a11y::Change::Name);
  invalidate();
}

Size Label::preferred_size() const {
  return {measure_ui_text(text_, font_), ui_line_height(font_)};
}

float Label::preferred_height_for_width(float width) const {
  if (!wrap_) return ui_line_height(font_);
  ensure_wrap_layout(width, has_color_ ? color_ : Theme::colors().text);
  return layout_.height();
}

void Label::on_paint(Canvas& canvas) {
  const Color c = has_color_ ? color_ : Theme::colors().text;
  if (wrap_) {
    ensure_wrap_layout(size().w, c);
    layout_.draw(canvas, {0, 0});
    return;
  }
  const float baseline = size().h / 2 + font_.size * 0.35f;
  canvas.draw_text(text_, {0, baseline}, font_, c);
}

void Label::ensure_wrap_layout(float width, Color c) const {
  if (laid_width_ == width && laid_color_ == c) return;
  layout_.set_base_style(font_, c);
  layout_.set_runs({{text_, {font_, c, false, {}}}});
  layout_.layout(width);
  laid_width_ = width;
  laid_color_ = c;
}

}  // namespace kumiko
