#pragma once

#include <string_view>

#include "kumikokit/color.h"
#include "kumikokit/geometry.h"

namespace kumiko {

class Image;

// Font selection for text drawing/measuring. Bold, italic and monospace
// combine freely and map to the platform's real faces. When an italic face
// is not installed, all four raster backends fall back to a slanted upright
// face (synthetic shear or oblique style), so drawing never fails.
struct FontSpec {
  float size = 13.0f;
  bool bold = false;
  bool monospace = false;
  bool italic = false;
};

// Rasterization target handed to WindowDelegate::on_paint.
// All coordinates are logical (DIP); text uses the platform UI font.
class Canvas {
 public:
  virtual ~Canvas() = default;

  virtual void fill_rect(const Rect& r, Color c) = 0;
  virtual void stroke_rect(const Rect& r, Color c, float width = 1.0f) = 0;
  virtual void fill_rounded_rect(const Rect& r, float radius, Color c) = 0;
  virtual void stroke_rounded_rect(const Rect& r, float radius, Color c,
                                   float width = 1.0f) {
    (void)radius;
    stroke_rect(r, c, width);
  }
  // Vertical two-stop gradient inside a rounded rectangle. Backends
  // without gradients fall back to a flat midpoint fill.
  virtual void fill_rounded_rect_gradient(const Rect& r, float radius,
                                          Color top, Color bottom) {
    fill_rounded_rect(r, radius, mix(top, bottom, 0.5f));
  }
  virtual void stroke_line(Point a, Point b, Color c, float width = 1.0f) = 0;

  // origin is the text baseline start.
  virtual void draw_text(std::string_view utf8, Point origin,
                         const FontSpec& font, Color c) = 0;
  virtual float measure_text(std::string_view utf8, const FontSpec& font) = 0;
  virtual float line_height(const FontSpec& font) = 0;

  // Regular-weight proportional UI font convenience overloads.
  void draw_text(std::string_view utf8, Point origin, float size, Color c) {
    draw_text(utf8, origin, FontSpec{size}, c);
  }
  float measure_text(std::string_view utf8, float size) {
    return measure_text(utf8, FontSpec{size});
  }
  float line_height(float size) { return line_height(FontSpec{size}); }

  // Scales `img` into `dest` (source aspect is not preserved; see
  // ui::ImageView for aspect-fit).
  virtual void draw_image(const Image& img, const Rect& dest) = 0;

  // Clips nest; every push_clip needs a matching pop_clip.
  virtual void push_clip(const Rect& r) = 0;
  virtual void pop_clip() = 0;

  // Transform stack, for painting translated sub-trees (view hierarchy).
  // save/restore nest with push_clip/pop_clip.
  virtual void save() = 0;
  virtual void restore() = 0;
  virtual void translate(Point d) = 0;
};

}  // namespace kumiko
