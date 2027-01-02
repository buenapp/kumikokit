#pragma once

// Win32 native canvas: Direct2D rasterization with DirectWrite text.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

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

// Canvas implementation over Direct2D + DirectWrite. One instance per
// window; the platform backend calls attach() with the window DC, then
// begin_frame() before on_paint and end_frame() after. Everything is
// rasterized in device pixels with the render target transform left at
// identity, so geometry and glyphs land on whole pixels.
class D2DCanvas final : public Canvas {
 public:
  D2DCanvas();
  ~D2DCanvas() override;

  // Binds the canvas to `hdc` for the frame about to be painted; `scale`
  // maps logical DIP to physical pixels (logical * scale = physical).
  bool attach(HDC hdc, int width_px, int height_px, float scale);

  void begin_frame();
  // False when the graphics device was lost: the frame did not reach the
  // window and has to be painted again on the target attach() rebuilds.
  bool end_frame();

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
  struct TextFormat {
    Microsoft::WRL::ComPtr<IDWriteTextFormat> format;
    // Baseline offset from the layout box top, in device pixels.
    float ascent_px = 0.0f;
    float line_height_px = 0.0f;
    bool synthetic_italic = false;
  };

  const TextFormat* format_for(const FontSpec& font);
  ID2D1SolidColorBrush* brush(Color c);
  Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap_for(const Image& img);

  Microsoft::WRL::ComPtr<ID2D1Factory> factory_;
  Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> rt_;
  Microsoft::WRL::ComPtr<ID2D1StrokeStyle> stroke_style_;
  Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
  Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_;
  std::map<std::tuple<int, bool, bool, bool, uint32_t>, TextFormat> formats_;
  std::vector<raster::DeviceSpace> saved_;
  raster::DeviceSpace space_;
  std::vector<uint8_t> image_scratch_;
  float scale_ = 1.0f;
};

}  // namespace kumiko
