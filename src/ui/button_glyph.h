#pragma once

#include <cmath>

#include "kumikokit/canvas.h"
#include "kumikokit/ui/icon_button.h"
#include "widget_style.h"

namespace kumiko::button_glyph {

inline void stroke_arc(Canvas& c, Point center, float radius, float start_deg,
                       float end_deg, Color color, float width) {
  constexpr float kDeg = 3.14159265359f / 180.0f;
  Point prev{center.x + radius * std::cos(start_deg * kDeg),
             center.y + radius * std::sin(start_deg * kDeg)};
  constexpr int kSteps = 12;
  for (int i = 1; i <= kSteps; ++i) {
    const float angle =
        (start_deg + (end_deg - start_deg) * i / kSteps) * kDeg;
    const Point next{center.x + radius * std::cos(angle),
                     center.y + radius * std::sin(angle)};
    c.stroke_line(prev, next, color, width);
    prev = next;
  }
}

inline void paint(Canvas& c, ButtonIcon icon, Point center, Color color) {
  switch (icon) {
    case ButtonIcon::Search:
      widget_style::stroke_circle(c, {center.x - 1.5f, center.y - 1.5f},
                                  4.0f, color, 1.5f);
      c.stroke_line({center.x + 1.5f, center.y + 1.5f},
                    {center.x + 5.5f, center.y + 5.5f}, color, 1.7f);
      break;
    case ButtonIcon::Refresh:
      stroke_arc(c, center, 4.5f, -60.0f, 220.0f, color, 1.5f);
      c.stroke_line({center.x + 1.5f, center.y - 5.0f},
                    {center.x + 5.0f, center.y - 3.2f}, color, 1.5f);
      c.stroke_line({center.x + 5.0f, center.y - 3.2f},
                    {center.x + 3.0f, center.y - 0.5f}, color, 1.5f);
      break;
    case ButtonIcon::Plus:
      c.stroke_line({center.x - 4.5f, center.y}, {center.x + 4.5f, center.y},
                    color, 1.6f);
      c.stroke_line({center.x, center.y - 4.5f}, {center.x, center.y + 4.5f},
                    color, 1.6f);
      break;
    case ButtonIcon::Close:
      c.stroke_line({center.x - 4.0f, center.y - 4.0f},
                    {center.x + 4.0f, center.y + 4.0f}, color, 1.6f);
      c.stroke_line({center.x + 4.0f, center.y - 4.0f},
                    {center.x - 4.0f, center.y + 4.0f}, color, 1.6f);
      break;
  }
}

}  // namespace kumiko::button_glyph
