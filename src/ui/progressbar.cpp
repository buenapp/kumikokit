#include "kumikokit/ui/progressbar.h"

#include <algorithm>
#include <cmath>

#include "kumikokit/canvas.h"
#include "kumikokit/theme.h"

namespace kumiko {

ProgressBar::ProgressBar(float value) : value_(std::clamp(value, 0.0f, 1.0f)) {}

void ProgressBar::set_value(float value) {
  const float clamped = std::clamp(value, 0.0f, 1.0f);
  if (value_ == clamped) return;
  value_ = clamped;
  a11y::notify(*this, a11y::Change::Value);
  invalidate();
}

std::string ProgressBar::a11y_value() const {
  return std::to_string(static_cast<int>(std::lround(value_ * 100.0f))) + "%";
}

bool ProgressBar::a11y_range(double* min_value, double* max_value,
                             double* step, double* value) const {
  if (!min_value || !max_value || !step || !value) return false;
  *min_value = 0.0;
  *max_value = 1.0;
  *step = 0.0;
  *value = value_;
  return true;
}

void ProgressBar::on_paint(Canvas& canvas) {
  const ThemeColors& t = Theme::colors();
  const Size s = size();
  if (s.w <= 4 || s.h <= 4) return;
  const Rect outer{0.0f, 0.0f, s.w, s.h};
  canvas.fill_rounded_rect(outer, 4.0f, t.field_border);
  const Rect inner = outer.inset(1.0f);
  canvas.fill_rounded_rect_gradient(inner, 3.0f, mix(t.button_down, t.panel, 0.5f),
                                    mix(t.button_down, t.bevel_light, 0.4f));
  const Rect well = inner.inset(2.0f);
  if (well.w <= 0 || well.h <= 0) return;
  const float extent = well.w * value_;
  const float seg_w = 9.0f;
  const float gap = 2.0f;
  for (float x = well.x; x + seg_w <= well.x + extent + 0.01f;
       x += seg_w + gap) {
    canvas.fill_rounded_rect({x, well.y, seg_w, well.h}, 1.5f, t.accent);
    if (x > well.x) {
      canvas.stroke_line({x, well.y}, {x, well.bottom()},
                         with_alpha(t.bevel_light, 50), 1.0f);
    }
  }
}

}  // namespace kumiko
