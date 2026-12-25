#pragma once

// Haiku native canvas: BView drawing into an offscreen BBitmap with BFont
// text.

#include <Bitmap.h>
#include <Font.h>
#include <View.h>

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

// Canvas implementation over the Be API. One instance per window; the
// platform backend calls attach() on resize, begin_frame() before on_paint
// and end_frame() after, then presents bitmap(). Everything rasterizes into
// an offscreen bitmap at physical pixel size, so geometry and glyphs land
// on whole pixels.
class HaikuCanvas final : public Canvas, private TextMeasurer {
 public:
  HaikuCanvas();
  ~HaikuCanvas() override;

  // (Re)allocates the backing bitmap at physical pixel size; `scale` maps
  // logical DIP to physical pixels (logical * scale = physical).
  bool attach(int width_px, int height_px, float scale);

  void begin_frame();
  void end_frame();

  // Surface holding the last finished frame, owned by the canvas and valid
  // until the next attach() that changes the size.
  BBitmap* bitmap() const { return bitmap_; }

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
  // TextMeasurer: event-time metrics through the same BFont faces painting
  // uses.
  float measure(std::string_view utf8, const FontSpec& font) override;

  struct TextFont {
    BFont font;
    float line_height_px = 0.0f;
  };

  const TextFont* font_for(const FontSpec& font);
  bool ready() const { return view_ != nullptr && locked_; }
  void release();
  void pop_states();
  void set_color(Color c);
  void set_pen(Color c, double width);

  BBitmap* bitmap_ = nullptr;
  BView* view_ = nullptr;
  std::map<std::tuple<int, bool, bool, bool>, TextFont> fonts_;
  std::vector<raster::DeviceSpace> saved_;
  raster::DeviceSpace space_;
  int width_px_ = 0;
  int height_px_ = 0;
  float scale_ = 1.0f;
  int state_depth_ = 0;
  bool locked_ = false;
};

}  // namespace kumiko
