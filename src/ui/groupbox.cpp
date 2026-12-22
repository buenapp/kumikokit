#include "kumikokit/ui/groupbox.h"

#include "kumikokit/canvas.h"
#include "kumikokit/theme.h"

namespace kumiko {

GroupBox::GroupBox(std::string title) : title_(std::move(title)) {}

void GroupBox::set_title(std::string title) {
  if (title_ == title) return;
  title_ = std::move(title);
  invalidate();
}

void GroupBox::on_paint(Canvas& canvas) {
  const ThemeColors& t = Theme::colors();
  const Size s = size();
  if (s.w <= 2 || s.h <= 2) return;
  const Rect outer{0.0f, 0.0f, s.w, s.h};
  canvas.fill_rounded_rect(outer, 6.0f, t.card_border);
  canvas.fill_rounded_rect(outer.inset(1.0f), 5.0f, t.card);
  canvas.stroke_rounded_rect(outer.inset(1.5f), 4.5f,
                             with_alpha(t.bevel_light, 170), 1.0f);
  if (!title_.empty()) {
    const FontSpec font{12.0f, true, false};
    const float tw = canvas.measure_text(title_, font);
    canvas.fill_rect({12.0f, 0.0f, tw + 12.0f, 16.0f},
                     legend_background_ ? *legend_background_ : t.card);
    canvas.draw_text(title_, {18.0f, 11.0f}, font, t.text);
  }
}

}  // namespace kumiko
