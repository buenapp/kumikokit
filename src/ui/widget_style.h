#pragma once

#include <algorithm>
#include <cmath>

#include "kumikokit/canvas.h"
#include "kumikokit/color.h"
#include "kumikokit/theme.h"

// Shared classic-modern painting for owner-drawn controls. Internal to
// kumikokit-core; public widgets wrap these helpers.
namespace kumiko::widget_style {

inline constexpr float kRadius = 3.0f;
inline constexpr float kSmallRadius = 2.0f;

inline Rect snapped(const Rect& bounds) {
  return {std::floor(bounds.x + 0.5f), std::floor(bounds.y + 0.5f),
          std::max(1.0f, std::floor(bounds.w + 0.5f)),
          std::max(1.0f, std::floor(bounds.h + 0.5f))};
}

inline void fill_circle(Canvas& c, Point center, float radius, Color color) {
  c.fill_rounded_rect({center.x - radius, center.y - radius, radius * 2,
                       radius * 2},
                      radius, color);
}

inline void stroke_circle(Canvas& c, Point center, float radius, Color color,
                          float width) {
  constexpr int kSegments = 20;
  constexpr float kTau = 6.28318530718f;
  Point prev{center.x + radius, center.y};
  for (int i = 1; i <= kSegments; ++i) {
    const float angle =
        kTau * static_cast<float>(i) / static_cast<float>(kSegments);
    const Point next{center.x + radius * std::cos(angle),
                     center.y + radius * std::sin(angle)};
    c.stroke_line(prev, next, color, width);
    prev = next;
  }
}

inline void draw_check(Canvas& c, Point center, Color color) {
  c.stroke_line({center.x - 3.1f, center.y + 0.1f},
                {center.x - 0.8f, center.y + 2.4f}, color, 1.8f);
  c.stroke_line({center.x - 0.8f, center.y + 2.4f},
                {center.x + 3.4f, center.y - 2.2f}, color, 1.8f);
}

inline void draw_down_arrow(Canvas& c, Point center, float half,
                            Color color) {
  // One DIP row per step so each row snaps to a single device pixel
  // instead of overlapping partial rows.
  const int rows = std::max(1, static_cast<int>(std::lround(half)));
  const float top = std::floor(center.y - rows * 0.5f);
  for (int i = 0; i < rows; ++i) {
    const float w = half * (1.0f - static_cast<float>(i) / rows);
    c.fill_rect({center.x - w, top + i, w * 2, 1.0f}, color);
  }
}

// Win2000-style focus indicator: alternating one-DIP dots around a
// rectangle. Dots land on whole DIPs so the raster keeps them crisp.
inline void stroke_dotted_rect(Canvas& c, const Rect& r, Color color) {
  const float x0 = std::floor(r.x);
  const float y0 = std::floor(r.y);
  const float x1 = std::floor(r.x + r.w);
  const float y1 = std::floor(r.y + r.h);
  if (x1 - x0 < 4 || y1 - y0 < 4) return;
  for (float x = x0; x < x1; x += 2.0f) {
    c.fill_rect({x, y0, 1.0f, 1.0f}, color);
    c.fill_rect({x, y1 - 1.0f, 1.0f, 1.0f}, color);
  }
  for (float y = y0 + 2.0f; y < y1 - 1.0f; y += 2.0f) {
    c.fill_rect({x0, y, 1.0f, 1.0f}, color);
    c.fill_rect({x1 - 1.0f, y, 1.0f, 1.0f}, color);
  }
}

inline void paint_button(Canvas& c, const Rect& bounds, bool enabled,
                         bool hovered, bool pressed, bool focused,
                         bool emphasized, bool active = false) {
  const ThemeColors& t = Theme::colors();
  const Rect r = snapped(bounds);
  Color top;
  Color bottom;
  Color border;
  if (!enabled) {
    top = mix(t.button_disabled, t.bevel_light, 0.35f);
    bottom = t.button_disabled;
    border = t.bevel_shadow;
  } else if (pressed || active) {
    top = mix(t.button_down, t.bevel_light, 0.10f);
    bottom = t.button_down;
    border = mix(t.control_border, t.text, 0.18f);
  } else if (emphasized) {
    top = mix(colors::kWhite, t.accent, 0.02f);
    bottom = mix(colors::kWhite, t.accent, 0.14f);
    border = t.accent_strong;
  } else if (hovered) {
    top = mix(t.button_hover, t.bevel_light, 0.42f);
    bottom = t.button_hover;
    border = mix(t.control_border, t.accent, 0.35f);
  } else {
    top = mix(t.button, t.bevel_light, 0.55f);
    bottom = t.button;
    border = t.control_border;
  }
  c.fill_rounded_rect(r, kRadius, border);
  const Rect inner = r.inset(1);
  if (inner.w > 0 && inner.h > 0) {
    c.fill_rounded_rect_gradient(inner, kRadius - 1, top, bottom);
    if (enabled && !pressed && !active && inner.w > 10) {
      c.stroke_line({inner.x + 2.5f, inner.y + 0.5f},
                    {inner.right() - 2.5f, inner.y + 0.5f},
                    with_alpha(t.bevel_light, 190), 1.0f);
    }
    if ((pressed || active) && inner.w > 10) {
      c.stroke_line({inner.x + 2.5f, inner.y + 0.5f},
                    {inner.right() - 2.5f, inner.y + 0.5f},
                    with_alpha(t.bevel_shadow, 120), 1.0f);
    }
  }
  if (focused) {
    stroke_dotted_rect(c, r.inset(3.0f), t.text);
  }
}

inline void paint_sunken_field(Canvas& c, const Rect& bounds, bool focused,
                               bool enabled = true) {
  const ThemeColors& t = Theme::colors();
  const Rect r = snapped(bounds);
  const Color border =
      !enabled ? t.bevel_shadow : (focused ? t.accent : t.field_border);
  c.fill_rounded_rect(r, kRadius, border);
  const Rect inner = r.inset(1);
  if (inner.w > 0 && inner.h > 0) {
    c.fill_rounded_rect(inner, kRadius - 1,
                        enabled ? t.field_bg : t.button_disabled);
    if (inner.w > 8 && inner.h > 6) {
      c.stroke_line({inner.x + 2.5f, inner.y + 1.5f},
                    {inner.right() - 2.5f, inner.y + 1.5f},
                    with_alpha(t.bevel_shadow, enabled ? 80 : 45), 1.0f);
      c.stroke_line({inner.x + 2.5f, inner.bottom() - 1.5f},
                    {inner.right() - 2.5f, inner.bottom() - 1.5f},
                    with_alpha(t.bevel_light, enabled ? 160 : 90), 1.0f);
    }
  }
  if (focused) {
    c.stroke_rounded_rect({r.x + 0.5f, r.y + 0.5f, r.w - 1, r.h - 1},
                          kRadius, t.accent, 1.8f);
  }
}

inline void paint_check_box(Canvas& c, const Rect& box, bool checked,
                            bool mixed, bool enabled, bool focused) {
  const ThemeColors& t = Theme::colors();
  const float radius = 3.0f;
  const Color border =
      !enabled ? t.bevel_shadow : (focused ? t.accent : t.field_border);
  c.fill_rounded_rect(box, radius, border);
  const Rect inner = box.inset(1);
  const Color face_top =
      enabled ? mix(t.field_bg, t.bevel_light, 0.4f) : t.button_disabled;
  const Color face_bottom = enabled ? mix(t.field_bg, t.button, 0.35f)
                                    : mix(t.button_disabled, t.bevel_shadow, 0.2f);
  c.fill_rounded_rect_gradient(inner, radius - 1, face_top, face_bottom);
  if (focused) {
    c.stroke_rounded_rect(box, radius, t.accent, 1.6f);
  }
  const Point center{box.x + box.w / 2, box.y + box.h / 2};
  const Color mark = enabled ? t.accent_strong : t.text_disabled;
  if (mixed) {
    c.fill_rounded_rect({center.x - 3.5f, center.y - 1.0f, 7.0f, 2.0f},
                        1.0f, mark);
  } else if (checked) {
    draw_check(c, center, mark);
  }
}

inline void paint_radio(Canvas& c, const Rect& box, bool selected,
                        bool enabled, bool focused) {
  const ThemeColors& t = Theme::colors();
  const Point center{box.x + box.w / 2, box.y + box.h / 2};
  const float radius = std::min(box.w, box.h) / 2.0f - 0.5f;
  fill_circle(c, center, radius,
              !enabled ? t.bevel_shadow
                       : (focused ? t.accent : t.field_border));
  fill_circle(c, center, radius - 1.0f,
              enabled ? t.field_bg : t.button_disabled);
  if (selected) {
    const Color mark = enabled ? t.accent_strong : t.text_disabled;
    fill_circle(c, center, radius - 4.0f, mark);
  }
  if (focused) {
    stroke_circle(c, center, radius, t.accent, 1.6f);
  }
}

inline void paint_raised_panel(Canvas& c, const Rect& bounds, float radius,
                               bool fill) {
  const ThemeColors& t = Theme::colors();
  const Rect r = snapped(bounds);
  if (fill) {
    c.fill_rounded_rect(r, radius, t.card);
  }
  c.stroke_rounded_rect(r, radius, t.card_border, 1.0f);
  if (r.w > 4 && r.h > 4) {
    c.stroke_rounded_rect({r.x + 1, r.y + 1, r.w - 2, r.h - 2},
                          std::max(0.0f, radius - 1.0f),
                          with_alpha(t.bevel_light, 190), 1.0f);
  }
}

}  // namespace kumiko::widget_style
