// Headless smoke test for the Direct2D canvas: paints into a memory DC,
// checks that fractional geometry lands on whole device pixels, that clips
// bound and intersect, and that images blit, then writes smoke_d2d.png.
// Usage: smoke_d2d [out.png]

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <blend2d/blend2d.h>

#include <cstdio>
#include <cstring>

#include "../src/raster/d2d_canvas.h"
#include "kumikokit/image.h"

namespace {

int g_failures = 0;

#define CHECK(cond)                                          \
  do {                                                       \
    if (!(cond)) {                                           \
      ++g_failures;                                          \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                        \
  } while (0)

constexpr int kWidth = 480;
constexpr int kHeight = 240;
constexpr uint32_t kWhite = 0xFFFFFFFFu;
constexpr uint32_t kBlack = 0xFF000000u;
constexpr uint32_t kGreen = 0xFF00FF00u;

// Device pixel of the memory surface, as a packed 0xAARRGGBB value.
uint32_t pixel(const uint8_t* bits, int x, int y) {
  return reinterpret_cast<const uint32_t*>(bits +
                                           static_cast<size_t>(y) * kWidth *
                                               4)[x];
}

bool write_png(const uint8_t* bits, const char* path) {
  BLImage image;
  if (image.create(kWidth, kHeight, BL_FORMAT_PRGB32) != BL_SUCCESS)
    return false;
  BLImageData data;
  if (bl_image_get_data(&image, &data) != BL_SUCCESS) return false;
  for (int y = 0; y < kHeight; ++y)
    std::memcpy(static_cast<uint8_t*>(data.pixel_data) +
                    static_cast<size_t>(y) * data.stride,
                bits + static_cast<size_t>(y) * kWidth * 4,
                static_cast<size_t>(kWidth) * 4);
  return image.write_to_file(path) == BL_SUCCESS;
}

}  // namespace

int main(int argc, char** argv) {
  const char* out = argc > 1 ? argv[1] : "smoke_d2d.png";

  // Top-down 32bpp DIB section: the canvas renders straight into `bits`.
  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = kWidth;
  bmi.bmiHeader.biHeight = -kHeight;
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  void* surface = nullptr;
  HBITMAP dib = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &surface,
                                 nullptr, 0);
  HDC hdc = CreateCompatibleDC(nullptr);
  if (!dib || !hdc || !surface) {
    fprintf(stderr, "surface creation failed\n");
    return 1;
  }
  SelectObject(hdc, dib);
  const uint8_t* bits = static_cast<const uint8_t*>(surface);

  kumiko::D2DCanvas canvas;
  auto begin = [&] {
    if (!canvas.attach(hdc, kWidth, kHeight, 2.0f)) {
      fprintf(stderr, "attach failed\n");
      exit(1);
    }
    canvas.begin_frame();
  };

  begin();
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.fill_rounded_rect({10, 10, 220, 60}, 8,
                           kumiko::Color::rgb(11, 87, 208));
  canvas.stroke_rect({10, 80, 220, 30}, kumiko::Color::rgb(200, 200, 200),
                     1.0f);
  canvas.stroke_line({10, 115}, {230, 115}, kumiko::colors::kBlack, 1.0f);
  canvas.draw_text("Kumiko Kit raster smoke", {20, 45}, 16,
                   kumiko::colors::kWhite);
  printf("measure_text(\"measure me\", 12) = %.2f\n",
         canvas.measure_text("measure me", 12));
  printf("line_height(13) = %.2f\n", canvas.line_height(13));
  canvas.push_clip({0, 0, 120, 120});
  canvas.fill_rect({0, 0, 240, 120}, kumiko::Color::rgba(255, 0, 0, 64));
  canvas.pop_clip();
  canvas.end_frame();

  if (!write_png(bits, out)) {
    fprintf(stderr, "write failed\n");
    return 1;
  }
  printf("wrote %s\n", out);

  // Snapping checks: fractional geometry must rasterize at full coverage
  // on whole pixels, never as a partial-coverage smear.
  begin();
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.fill_rect({10.25f, 20.25f, 50.5f, 3.5f}, kumiko::colors::kBlack);
  canvas.stroke_rect({10.5f, 60.5f, 40.0f, 20.0f}, kumiko::colors::kBlack,
                     1.0f);
  canvas.stroke_line({10.5f, 100.25f}, {60.5f, 100.25f},
                     kumiko::colors::kBlack, 1.0f);
  canvas.end_frame();

  // Fill at logical (10.25, 20.25) size 50.5x3.5 has fractional device
  // edges on both axes: it must cover x 21..121, y 41..47 exactly.
  CHECK(pixel(bits, 20, 41) == kWhite);
  CHECK(pixel(bits, 21, 41) == kBlack);
  CHECK(pixel(bits, 121, 41) == kBlack);
  CHECK(pixel(bits, 122, 41) == kWhite);
  CHECK(pixel(bits, 40, 40) == kWhite);
  CHECK(pixel(bits, 40, 41) == kBlack);
  CHECK(pixel(bits, 40, 47) == kBlack);
  CHECK(pixel(bits, 40, 48) == kWhite);
  // 1 DIP stroke at scale 2 is a 2 px border inside the snapped rect
  // (21..101, 121..161), with an untouched interior.
  CHECK(pixel(bits, 20, 130) == kWhite);
  CHECK(pixel(bits, 21, 130) == kBlack);
  CHECK(pixel(bits, 22, 130) == kBlack);
  CHECK(pixel(bits, 23, 130) == kWhite);
  CHECK(pixel(bits, 50, 121) == kBlack);
  CHECK(pixel(bits, 50, 122) == kBlack);
  CHECK(pixel(bits, 50, 123) == kWhite);
  // A 1 DIP separator covers exactly two device rows.
  CHECK(pixel(bits, 40, 199) == kWhite);
  CHECK(pixel(bits, 40, 200) == kBlack);
  CHECK(pixel(bits, 40, 201) == kBlack);
  CHECK(pixel(bits, 40, 202) == kWhite);

  // Clip checks: a pushed clip bounds every later draw, and nested clips
  // intersect. Both mirror what the view tree does around each subtree.
  begin();
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.push_clip({20, 20, 40, 40});
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kBlack);
  canvas.pop_clip();
  canvas.end_frame();

  // Clip (20, 20, 40, 40) at scale 2 covers device x 40..120, y 40..120;
  // the black fill beyond it must not land on the white surround.
  CHECK(pixel(bits, 39, 60) == kWhite);
  CHECK(pixel(bits, 40, 60) == kBlack);
  CHECK(pixel(bits, 119, 60) == kBlack);
  CHECK(pixel(bits, 120, 60) == kWhite);
  CHECK(pixel(bits, 60, 39) == kWhite);
  CHECK(pixel(bits, 60, 40) == kBlack);
  CHECK(pixel(bits, 60, 119) == kBlack);
  CHECK(pixel(bits, 60, 120) == kWhite);

  begin();
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.save();
  canvas.translate({10, 10});
  canvas.push_clip({20, 20, 40, 40});
  canvas.translate({10, 10});
  canvas.push_clip({20, 20, 40, 40});
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kBlack);
  canvas.pop_clip();
  canvas.pop_clip();
  canvas.restore();
  canvas.end_frame();

  // The outer clip covers device 60..140 and the inner one 80..160, so
  // only their intersection 80..140 may be painted.
  CHECK(pixel(bits, 59, 110) == kWhite);
  CHECK(pixel(bits, 60, 110) == kWhite);
  CHECK(pixel(bits, 79, 110) == kWhite);
  CHECK(pixel(bits, 80, 110) == kBlack);
  CHECK(pixel(bits, 139, 110) == kBlack);
  CHECK(pixel(bits, 140, 110) == kWhite);
  CHECK(pixel(bits, 110, 79) == kWhite);
  CHECK(pixel(bits, 110, 80) == kBlack);
  CHECK(pixel(bits, 110, 139) == kBlack);
  CHECK(pixel(bits, 110, 140) == kWhite);

  // Gradient and rounded stroke checks: the two-stop gradient runs top to
  // bottom inside the rounded rect, and a 1 DIP rounded border lands as
  // two device rows inside the snapped rect.
  begin();
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.fill_rounded_rect_gradient({10, 10, 60, 60}, 8,
                                    kumiko::Color::rgb(0, 0, 0),
                                    kumiko::Color::rgb(255, 255, 255));
  canvas.stroke_rounded_rect({100, 10, 60, 60}, 8, kumiko::colors::kBlack,
                             1.0f);
  canvas.end_frame();

  const uint32_t grad_top = pixel(bits, 80, 25);
  const uint32_t grad_bottom = pixel(bits, 80, 135);
  CHECK(((grad_top >> 16) & 0xFF) < 16);
  CHECK(((grad_bottom >> 16) & 0xFF) > 239);
  CHECK(pixel(bits, 260, 19) == kWhite);
  CHECK(pixel(bits, 260, 20) == kBlack);
  CHECK(pixel(bits, 260, 21) == kBlack);
  CHECK(pixel(bits, 260, 22) == kWhite);

  // Image check: a decoded image blits through the canvas at the snapped
  // destination rect.
  const char* src_path = "smoke_d2d_src.png";
  {
    BLImage src;
    BLContext ctx;
    if (src.create(8, 8, BL_FORMAT_PRGB32) != BL_SUCCESS ||
        ctx.begin(src) != BL_SUCCESS) {
      fprintf(stderr, "source image creation failed\n");
      return 1;
    }
    ctx.set_fill_style(BLRgba32(0, 255, 0, 255));
    ctx.set_comp_op(BL_COMP_OP_SRC_COPY);
    ctx.fill_all();
    ctx.end();
    if (src.write_to_file(src_path) != BL_SUCCESS) {
      fprintf(stderr, "source image write failed\n");
      return 1;
    }
  }
  const std::shared_ptr<kumiko::Image> image =
      kumiko::Image::decode_file(src_path);
  DeleteFileA(src_path);
  if (!image) {
    fprintf(stderr, "source image decode failed\n");
    return 1;
  }

  begin();
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.draw_image(*image, {10, 10, 20, 20});
  canvas.end_frame();

  CHECK(pixel(bits, 19, 30) == kWhite);
  CHECK(pixel(bits, 20, 30) == kGreen);
  CHECK(pixel(bits, 59, 30) == kGreen);
  CHECK(pixel(bits, 60, 30) == kWhite);
  CHECK(pixel(bits, 30, 19) == kWhite);
  CHECK(pixel(bits, 30, 20) == kGreen);
  CHECK(pixel(bits, 30, 59) == kGreen);
  CHECK(pixel(bits, 30, 60) == kWhite);

  DeleteDC(hdc);
  DeleteObject(dib);
  if (g_failures) {
    printf("%d check(s) failed\n", g_failures);
    return 1;
  }
  printf("all checks passed\n");
  return 0;
}
