// Headless smoke test for the Haiku BView canvas: paints into the canvas
// bitmap, checks that fractional geometry lands on whole device pixels,
// that clips bound and intersect, that text and images land in the
// requested color, then writes smoke_haiku.png.
// Usage: smoke_haiku [out.png]

#include <Application.h>
#include <Bitmap.h>

#include <blend2d/blend2d.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../src/raster/haiku_canvas.h"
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
// Device pixel of the canvas bitmap as 0x00RRGGBB; the surface is opaque,
// so the alpha byte carries nothing.
constexpr uint32_t kWhite = 0x00FFFFFFu;
constexpr uint32_t kBlack = 0x00000000u;
constexpr uint32_t kGreen = 0x0000FF00u;

uint32_t pixel(kumiko::HaikuCanvas& canvas, int x, int y) {
  const uint8_t* base =
      static_cast<const uint8_t*>(canvas.bitmap()->Bits());
  const size_t stride = static_cast<size_t>(canvas.bitmap()->BytesPerRow());
  return reinterpret_cast<const uint32_t*>(base + static_cast<size_t>(y) *
                                                     stride)[x] &
         0x00FFFFFFu;
}

bool write_png(kumiko::HaikuCanvas& canvas, const char* path) {
  BBitmap* bitmap = canvas.bitmap();
  const int width = bitmap->Bounds().IntegerWidth() + 1;
  const int height = bitmap->Bounds().IntegerHeight() + 1;
  BLImage out;
  if (out.create(width, height, BL_FORMAT_PRGB32) != BL_SUCCESS) return false;
  BLImageData data;
  if (bl_image_get_data(&out, &data) != BL_SUCCESS) return false;
  const uint8_t* src = static_cast<const uint8_t*>(bitmap->Bits());
  const size_t src_stride = static_cast<size_t>(bitmap->BytesPerRow());
  for (int y = 0; y < height; ++y) {
    const uint32_t* in =
        reinterpret_cast<const uint32_t*>(src + y * src_stride);
    uint32_t* dst = reinterpret_cast<uint32_t*>(
        static_cast<uint8_t*>(data.pixel_data) + y * data.stride);
    for (int x = 0; x < width; ++x) dst[x] = in[x] | 0xFF000000u;
  }
  return out.write_to_file(path) == BL_SUCCESS;
}

}  // namespace

int main(int argc, char** argv) {
  const char* out = argc > 1 ? argv[1] : "smoke_haiku.png";

  // Offscreen bitmaps are rasterized by the app server, so the test needs
  // an application connection even though it never opens a window.
  BApplication app("application/x-vnd.kumikokit.smoke");

  kumiko::HaikuCanvas canvas;
  if (!canvas.attach(kWidth, kHeight, 2.0f)) {
    fprintf(stderr, "attach failed\n");
    return 1;
  }

  canvas.begin_frame();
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

  if (!write_png(canvas, out)) {
    fprintf(stderr, "write failed\n");
    return 1;
  }
  printf("wrote %s\n", out);

  // Snapping checks: fractional geometry must rasterize at full coverage
  // on whole pixels, never as a partial-coverage smear.
  canvas.begin_frame();
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.fill_rect({10.25f, 20.25f, 50.5f, 3.5f}, kumiko::colors::kBlack);
  canvas.stroke_rect({10.5f, 60.5f, 40.0f, 20.0f}, kumiko::colors::kBlack,
                     1.0f);
  canvas.stroke_line({10.5f, 100.25f}, {60.5f, 100.25f},
                     kumiko::colors::kBlack, 1.0f);
  canvas.end_frame();

  // Fill at logical (10.25, 20.25) size 50.5x3.5 has fractional device
  // edges on both axes: it must cover x 21..121, y 41..47 exactly.
  CHECK(pixel(canvas, 20, 41) == kWhite);
  CHECK(pixel(canvas, 21, 41) == kBlack);
  CHECK(pixel(canvas, 121, 41) == kBlack);
  CHECK(pixel(canvas, 122, 41) == kWhite);
  CHECK(pixel(canvas, 40, 40) == kWhite);
  CHECK(pixel(canvas, 40, 41) == kBlack);
  CHECK(pixel(canvas, 40, 47) == kBlack);
  CHECK(pixel(canvas, 40, 48) == kWhite);
  // 1 DIP stroke at scale 2 is a 2 px border inside the snapped rect
  // (21..101, 121..161), with an untouched interior.
  CHECK(pixel(canvas, 20, 130) == kWhite);
  CHECK(pixel(canvas, 21, 130) == kBlack);
  CHECK(pixel(canvas, 22, 130) == kBlack);
  CHECK(pixel(canvas, 23, 130) == kWhite);
  CHECK(pixel(canvas, 50, 121) == kBlack);
  CHECK(pixel(canvas, 50, 122) == kBlack);
  CHECK(pixel(canvas, 50, 123) == kWhite);
  // A 1 DIP separator covers exactly two device rows.
  CHECK(pixel(canvas, 40, 199) == kWhite);
  CHECK(pixel(canvas, 40, 200) == kBlack);
  CHECK(pixel(canvas, 40, 201) == kBlack);
  CHECK(pixel(canvas, 40, 202) == kWhite);

  // Clip checks: a pushed clip bounds every later draw, and nested clips
  // intersect. Both mirror what the view tree does around each subtree.
  canvas.begin_frame();
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.push_clip({20, 20, 40, 40});
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kBlack);
  canvas.pop_clip();
  canvas.end_frame();

  // Clip (20, 20, 40, 40) at scale 2 covers device x 40..120, y 40..120;
  // the black fill beyond it must not land on the white surround.
  CHECK(pixel(canvas, 39, 60) == kWhite);
  CHECK(pixel(canvas, 40, 60) == kBlack);
  CHECK(pixel(canvas, 119, 60) == kBlack);
  CHECK(pixel(canvas, 120, 60) == kWhite);
  CHECK(pixel(canvas, 60, 39) == kWhite);
  CHECK(pixel(canvas, 60, 40) == kBlack);
  CHECK(pixel(canvas, 60, 119) == kBlack);
  CHECK(pixel(canvas, 60, 120) == kWhite);

  canvas.begin_frame();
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
  CHECK(pixel(canvas, 59, 110) == kWhite);
  CHECK(pixel(canvas, 60, 110) == kWhite);
  CHECK(pixel(canvas, 79, 110) == kWhite);
  CHECK(pixel(canvas, 80, 110) == kBlack);
  CHECK(pixel(canvas, 139, 110) == kBlack);
  CHECK(pixel(canvas, 140, 110) == kWhite);
  CHECK(pixel(canvas, 110, 79) == kWhite);
  CHECK(pixel(canvas, 110, 80) == kBlack);
  CHECK(pixel(canvas, 110, 139) == kBlack);
  CHECK(pixel(canvas, 110, 140) == kWhite);

  // Text color check: glyphs must take the requested fill color. The
  // antialiasing mode is whatever Haiku prefers, so the test looks for
  // red-dominant coverage rather than exact pixels.
  canvas.begin_frame();
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.draw_text("HHHHHHHH", {20, 45}, 16, kumiko::Color::rgb(255, 0, 0));
  canvas.end_frame();

  int red_dominant = 0;
  for (int y = 40; y < 100; ++y) {
    for (int x = 20; x < 400; ++x) {
      const uint32_t p = pixel(canvas, x, y);
      const int r = (p >> 16) & 0xFF;
      const int g = (p >> 8) & 0xFF;
      const int b = p & 0xFF;
      if (r - std::max(g, b) > 100) ++red_dominant;
    }
  }
  CHECK(red_dominant > 0);

  // Gradient and rounded stroke checks: the two-stop gradient runs top to
  // bottom inside the rounded rect, and a 1 DIP rounded border lands as
  // two device rows inside the snapped rect.
  canvas.begin_frame();
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.fill_rounded_rect_gradient({10, 10, 60, 60}, 8,
                                    kumiko::Color::rgb(0, 0, 0),
                                    kumiko::Color::rgb(255, 255, 255));
  canvas.stroke_rounded_rect({100, 10, 60, 60}, 8, kumiko::colors::kBlack,
                             1.0f);
  canvas.end_frame();

  const uint32_t grad_top = pixel(canvas, 80, 25);
  const uint32_t grad_bottom = pixel(canvas, 80, 135);
  CHECK(((grad_top >> 16) & 0xFF) < 16);
  CHECK(((grad_bottom >> 16) & 0xFF) > 239);
  CHECK(pixel(canvas, 260, 19) == kWhite);
  CHECK(pixel(canvas, 260, 20) == kBlack);
  CHECK(pixel(canvas, 260, 21) == kBlack);
  CHECK(pixel(canvas, 260, 22) == kWhite);

  // Image checks: a decoded image blits through the canvas at the snapped
  // destination rect, and its premultiplied pixels are expanded to the
  // straight alpha Haiku composites with.
  const char* src_path = "smoke_haiku_src.png";
  {
    BLImage src;
    BLContext src_ctx;
    if (src.create(8, 8, BL_FORMAT_PRGB32) != BL_SUCCESS ||
        src_ctx.begin(src) != BL_SUCCESS) {
      fprintf(stderr, "source image creation failed\n");
      return 1;
    }
    src_ctx.set_fill_style(BLRgba32(0, 255, 0, 255));
    src_ctx.set_comp_op(BL_COMP_OP_SRC_COPY);
    src_ctx.fill_all();
    src_ctx.end();
    if (src.write_to_file(src_path) != BL_SUCCESS) {
      fprintf(stderr, "source image write failed\n");
      return 1;
    }
  }
  const std::shared_ptr<kumiko::Image> image =
      kumiko::Image::decode_file(src_path);
  remove(src_path);
  if (!image) {
    fprintf(stderr, "source image decode failed\n");
    return 1;
  }

  canvas.begin_frame();
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.draw_image(*image, {10, 10, 20, 20});
  canvas.end_frame();

  CHECK(pixel(canvas, 19, 30) == kWhite);
  CHECK(pixel(canvas, 20, 30) == kGreen);
  CHECK(pixel(canvas, 59, 30) == kGreen);
  CHECK(pixel(canvas, 60, 30) == kWhite);
  CHECK(pixel(canvas, 30, 19) == kWhite);
  CHECK(pixel(canvas, 30, 20) == kGreen);
  CHECK(pixel(canvas, 30, 59) == kGreen);
  CHECK(pixel(canvas, 30, 60) == kWhite);

  const char* alpha_path = "smoke_haiku_alpha.png";
  {
    BLImage src;
    BLContext src_ctx;
    if (src.create(8, 8, BL_FORMAT_PRGB32) != BL_SUCCESS ||
        src_ctx.begin(src) != BL_SUCCESS) {
      fprintf(stderr, "alpha image creation failed\n");
      return 1;
    }
    src_ctx.set_fill_style(BLRgba32(0, 0, 255, 128));
    src_ctx.set_comp_op(BL_COMP_OP_SRC_COPY);
    src_ctx.fill_all();
    src_ctx.end();
    if (src.write_to_file(alpha_path) != BL_SUCCESS) {
      fprintf(stderr, "alpha image write failed\n");
      return 1;
    }
  }
  const std::shared_ptr<kumiko::Image> alpha_image =
      kumiko::Image::decode_file(alpha_path);
  remove(alpha_path);
  if (!alpha_image) {
    fprintf(stderr, "alpha image decode failed\n");
    return 1;
  }

  canvas.begin_frame();
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.draw_image(*alpha_image, {10, 10, 20, 20});
  canvas.end_frame();

  // Half-alpha blue over white: (127, 127, 255). Left premultiplied it
  // would land near (127, 127, 191).
  const uint32_t blended = pixel(canvas, 40, 40);
  const int br = (blended >> 16) & 0xFF;
  const int bg = (blended >> 8) & 0xFF;
  const int bb = blended & 0xFF;
  CHECK(std::abs(br - 127) <= 3);
  CHECK(std::abs(bg - 127) <= 3);
  CHECK(std::abs(bb - 255) <= 3);

  if (g_failures) {
    printf("%d check(s) failed\n", g_failures);
    return 1;
  }
  printf("all checks passed\n");
  return 0;
}
