#pragma once

// macOS native canvas: Core Graphics rasterization with Core Text.

#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>

#include <cstdint>
#include <map>
#include <string_view>
#include <tuple>
#include <vector>

#include "device_space.h"
#include "kumikokit/canvas.h"
#include "kumikokit/measure.h"

namespace kumiko {

class Image;

// Canvas implementation over Core Graphics + Core Text. One instance per
// window; the platform backend calls attach() on resize, begin_frame()
// before on_paint and end_frame() after, then presents image().
// Everything is rasterized into a bitmap context at physical pixel size
// with a top-left origin, so geometry and glyphs land on whole pixels.
class CGCanvas final : public Canvas, private TextMeasurer {
 public:
  CGCanvas();
  ~CGCanvas() override;

  // (Re)allocates the backing bitmap at physical pixel size; `scale` maps
  // logical DIP to physical pixels (logical * scale = physical).
  bool attach(int width_px, int height_px, float scale);

  void begin_frame();
  void end_frame();

  // Snapshot of the last finished frame, owned by the canvas and valid
  // until the next begin_frame().
  CGImageRef image() const { return image_; }
  CGContextRef context() const { return ctx_; }

  // Writes the last finished frame as a PNG (headless CI aid).
  bool write_png(const char* path) const;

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

 private:
  // TextMeasurer: event-time metrics through the same Core Text fonts
  // painting uses.
  float measure(std::string_view utf8, const FontSpec& font) override;

  struct TextFont {
    CTFontRef font = nullptr;  // owned
    float line_height_px = 0.0f;
    bool synthetic_italic = false;
  };

  const TextFont* font_for(const FontSpec& font);
  void set_fill(Color c);
  void set_stroke(Color c, double width);

  CGContextRef ctx_ = nullptr;
  CGColorSpaceRef cs_ = nullptr;
  CGImageRef image_ = nullptr;
  std::vector<uint8_t> data_;
  std::map<std::tuple<int, bool, bool, bool>, TextFont> fonts_;
  std::vector<raster::DeviceSpace> saved_;
  raster::DeviceSpace space_;
  int width_px_ = 0;
  int height_px_ = 0;
  float scale_ = 1.0f;
};

}  // namespace kumiko
