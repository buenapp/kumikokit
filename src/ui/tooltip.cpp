#include "kumikokit/ui/tooltip.h"

#include <algorithm>

#include "kumikokit/canvas.h"
#include "kumikokit/measure.h"

namespace kumiko {

namespace {
constexpr float kFontSize = 12;
constexpr float kPadX = 7.0f;
constexpr float kHeight = 21.0f;
}  // namespace

Tooltip::Tooltip(std::string text) : text_(std::move(text)) {}

void Tooltip::set_text(std::string text) {
  if (text_ == text) return;
  text_ = std::move(text);
  invalidate();
}

Size Tooltip::preferred_size() const {
  return {measure_ui_text(text_, kFontSize) + 2.0f * kPadX, kHeight};
}

void Tooltip::on_paint(Canvas& canvas) {
  const Size s = size();
  if (s.w <= 2 || s.h <= 2) return;
  const Rect outer{0, 0, s.w, s.h};
  canvas.fill_rounded_rect(outer, 3.0f, Color::rgb(0x6c, 0x6c, 0x5b));
  canvas.fill_rounded_rect(outer.inset(1.0f), 2.0f,
                           Color::rgb(0xff, 0xff, 0xe1));
  canvas.draw_text(text_, {kPadX, s.h * 0.5f + kFontSize * 0.35f},
                   FontSpec{kFontSize}, Color::rgb(0x22, 0x22, 0x22));
}

}  // namespace kumiko
