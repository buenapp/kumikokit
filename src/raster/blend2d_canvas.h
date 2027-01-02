#pragma once

#include <blend2d/blend2d.h>

#include <optional>
#include <string>

#include "kumikokit/canvas.h"

namespace kumiko {

namespace raster {

// Creates a face from `data` matching the requested weight and italic style.
// Single-face files always load face 0; collections fail when no face has
// the requested style so the canvas can fall back to an upright slanted face.
bool create_face_for_style(BLFontFace& face, const BLFontData& data, bool bold,
                           bool italic);

}  // namespace raster

// Canvas implementation over Blend2D. One instance per window; the platform
// backend calls attach() on resize, begin_frame() before on_paint and
// end_frame() after, then blits image() to the screen.
class Blend2DCanvas final : public Canvas {
 public:
  Blend2DCanvas();
  ~Blend2DCanvas() override;

  bool set_default_font_path(std::string path);

  // (Re)allocates the backing image at physical pixel size; `scale` maps
  // logical DIP to physical pixels (logical * scale = physical).
  bool attach(int width_px, int height_px, float scale);

  void begin_frame();
  void end_frame();

  const BLImage& image() const { return image_; }
  int width_px() const { return width_px_; }
  int height_px() const { return height_px_; }

  // Canvas
  using Canvas::draw_text;
  using Canvas::measure_text;
  using Canvas::line_height;
  void fill_rect(const Rect& r, Color c) override;
  void stroke_rect(const Rect& r, Color c, float width) override;
  void fill_rounded_rect(const Rect& r, float radius, Color c) override;
  void stroke_rounded_rect(const Rect& r, float radius, Color c,
                           float width) override;
  void fill_rounded_rect_gradient(const Rect& r, float radius, Color top,
                                  Color bottom) override;
  void stroke_line(Point a, Point b, Color c, float width) override;
  void draw_text(std::string_view utf8, Point origin, const FontSpec& font,
                 Color c) override;
  float measure_text(std::string_view utf8, const FontSpec& font) override;
  float line_height(const FontSpec& font) override;
  void draw_image(const Image& img, const Rect& dest) override;
  void push_clip(const Rect& r) override;
  void pop_clip() override;
  void save() override;
  void restore() override;
  void translate(Point d) override;
  void fill_path(const Path& path, Color c) override;
  void stroke_path(const Path& path, Color c, float width) override;

 private:
  // `scale` is the device scale glyphs are rasterized at: text is drawn
  // with the transform dropped, at a whole-pixel font size.
  struct PreparedFont {
    BLFont font;
    bool synthetic_italic = false;
  };
  PreparedFont default_font_for(const FontSpec& font, double scale);
  PreparedFont font_for(const FontSpec& font, double scale);
  const BLFontFace* default_face_for(const FontSpec& font,
                                     bool* synthetic_italic);

  BLImage image_;
  int width_px_ = 0;
  int height_px_ = 0;
  float scale_ = 1.0f;
  std::optional<BLContext> ctx_;

  // One cached face per platform::FontRole. The regular face is set
  // explicitly via set_default_font_path; the other roles load lazily.
  // Missing italic faces fall back to a slanted upright face.
  std::optional<BLFontFace> faces_[8];
  bool face_tried_[8] = {};
  bool face_ok_[8] = {};
};

}  // namespace kumiko
