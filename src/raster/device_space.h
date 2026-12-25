#pragma once

// Backend-neutral device-space geometry shared by the canvas
// implementations. The view tree only applies uniform scale and
// translation, so mapping logical points through the current transform is
// all painting needs to place geometry on whole device pixels.

#include <cmath>

#include "kumikokit/geometry.h"

namespace kumiko::raster {

// Whole-pixel rectangle in device space.
struct PixelRect {
  double x0 = 0, y0 = 0, x1 = 0, y1 = 0;

  double w() const { return x1 - x0; }
  double h() const { return y1 - y0; }
  bool empty() const { return x1 <= x0 || y1 <= y0; }
};

// Device-space view of a canvas transform: device = scale * logical + offset.
struct DeviceSpace {
  double sx = 1.0, sy = 1.0, tx = 0.0, ty = 0.0;

  double scale() const { return std::sqrt(std::fabs(sx * sy)); }
  double x(double lx, double) const { return sx * lx + tx; }
  double y(double, double ly) const { return sy * ly + ty; }

  // Applies one view translation with the same whole-device-pixel rounding
  // the canvases use while painting the view tree.
  void translate(Point d) {
    tx += std::round(sx * d.x);
    ty += std::round(sy * d.y);
  }

  // Edges snap to the nearest pixel: a fill on a fractional edge covers
  // two rows at partial coverage and reads as a blurred edge.
  PixelRect snap(const Rect& r) const {
    return {std::round(x(r.x, r.y)), std::round(y(r.x, r.y)),
            std::round(x(r.right(), r.bottom())),
            std::round(y(r.right(), r.bottom()))};
  }

  // Clips grow outward so snapping never cuts painted content.
  PixelRect snap_out(const Rect& r) const {
    return {std::floor(x(r.x, r.y)), std::floor(y(r.x, r.y)),
            std::ceil(x(r.right(), r.bottom())),
            std::ceil(y(r.right(), r.bottom()))};
  }
};

// Stroke widths and font sizes are whole device pixels: a fractional
// width smears a border across two rows and a fractional font size
// rasterizes every glyph at a non-integral size.
inline double device_stroke_width(float width, double scale) {
  const double px = static_cast<double>(width) * scale;
  return px < 1.0 ? 1.0 : std::round(px);
}

inline float device_font_size(float size, double scale) {
  const double px = static_cast<double>(size) * scale;
  return static_cast<float>(px < 1.0 ? 1.0 : std::round(px));
}

}  // namespace kumiko::raster
