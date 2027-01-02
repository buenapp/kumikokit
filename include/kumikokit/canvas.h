#pragma once

#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "kumikokit/color.h"
#include "kumikokit/geometry.h"
#include "kumikokit/path.h"

namespace kumiko {

class Image;

// A font family by name, or a list tried in order. A small handle to a
// process-lifetime name table: copying and comparing never touch strings.
// Names compare ASCII case-insensitively and empty names are dropped; an
// empty list is the default family. The first installed family is used and
// the default family when none is installed. Only real family names count,
// not generic aliases such as "serif" or "monospace". Fonts installed while
// the program runs are visible after a restart.
class FontFamily {
 public:
  constexpr FontFamily() = default;  // the platform default
  explicit FontFamily(std::string_view name);
  FontFamily(std::initializer_list<std::string_view> names);
  constexpr bool is_default() const { return id_ == 0; }
  std::vector<std::string> names() const;
  constexpr bool operator==(const FontFamily&) const = default;

  // Stable id for backends and caches; 0 is the default family.
  constexpr uint32_t id() const { return id_; }

 private:
  uint32_t id_ = 0;
};

// Font selection for text drawing/measuring. Bold, italic and monospace
// combine freely and map to the platform's real faces. When an italic face
// is not installed, all four raster backends fall back to a slanted upright
// face (synthetic shear or oblique style), so drawing never fails.
//
// A named family is tried in order; the first installed family wins and
// monospace no longer selects the face (it still sets tab stops). Bold and
// italic use that family's real faces; without a bold face the nearest face
// is used, and without an italic face the upright face is slanted. If no
// family in the list is installed, the default for the style (including
// monospace) is used. Characters a named family lacks use the system
// fallback on Windows, macOS and Haiku, and the Kit's default face for the
// same style on X11 and Wayland. Line height always comes from the chosen
// family. Measuring and drawing share the same resolution path. Default
// text is unchanged.
struct FontSpec {
  float size = 13.0f;
  bool bold = false;
  bool monospace = false;
  bool italic = false;
  FontFamily family{};  // last: existing initializers keep working
  bool operator==(const FontSpec&) const = default;
};

static_assert(std::is_trivially_copyable_v<FontFamily>);
static_assert(std::is_trivially_copyable_v<FontSpec>);

// True when `name` is an installed real font family (case-insensitive;
// generic aliases such as "serif" never count). On X11 and Wayland families
// are looked up with fontconfig when the build has it, and without it no
// named family is installed. Blend2D builds on Windows, macOS and Haiku
// (native canvas off) support the default font only. Fonts installed while
// the program runs are visible after a restart.
bool font_family_installed(std::string_view name);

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

  // Paths are in logical units and are not rounded to pixels. Fill is
  // nonzero winding and closes open parts. Stroke is antialiased with round
  // joins and butt caps; width is width * scale in device pixels, at least
  // one device pixel, and width <= 0 draws nothing. Colors with alpha blend
  // once per call.
  //
  // The base versions are coarse fallbacks for custom canvases, so adding
  // paths does not break existing Canvas subclasses. They flatten each cubic
  // to 0.25 logical-unit flatness with a depth limit of 8 (at most 256 pieces
  // per cubic); line steps are never dropped. Stroke draws the flattened
  // pieces with stroke_line. Fill draws nonzero winding rows clipped to the
  // path bounds: up to 256 logical units of height each row is one unit high,
  // taller fills use taller rows, and at most 256 rows cover the whole height.
  virtual void fill_path(const Path& path, Color c);
  virtual void stroke_path(const Path& path, Color c, float width = 1.0f);
};

}  // namespace kumiko
