// Headless smoke test for the Blend2D raster layer: attaches an offscreen
// canvas, draws the M1 demo primitives, writes smoke_raster.png, and
// checks that fractional geometry lands on whole device pixels.
// Usage: smoke_raster <font.ttf> [out.png]

#include <cstdio>

#include "../src/raster/blend2d_canvas.h"

namespace {

int g_failures = 0;

#define CHECK(cond)                                          \
  do {                                                       \
    if (!(cond)) {                                           \
      ++g_failures;                                          \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                        \
  } while (0)

// Device pixel of the test canvas (scale 2), as a packed 0xAARRGGBB value.
uint32_t pixel(const BLImageData& data, int x, int y) {
  const auto* row = static_cast<const uint8_t*>(data.pixel_data) +
                    static_cast<ptrdiff_t>(y) * data.stride;
  return reinterpret_cast<const uint32_t*>(row)[x];
}

constexpr uint32_t kWhite = 0xFFFFFFFFu;
constexpr uint32_t kBlack = 0xFF000000u;

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s <font.ttf> [out.png]\n", argv[0]);
    return 2;
  }
  const char* out = argc > 2 ? argv[2] : "smoke_raster.png";

  kumiko::Blend2DCanvas canvas;
  if (!canvas.set_default_font_path(argv[1])) {
    fprintf(stderr, "font load failed: %s\n", argv[1]);
    return 1;
  }
  if (!canvas.attach(480, 240, 2.0f)) {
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
  float w = canvas.measure_text("measure me", 12);
  printf("measure_text(\"measure me\", 12) = %.2f\n", w);
  printf("line_height(13) = %.2f\n", canvas.line_height(13));
  canvas.push_clip({0, 0, 120, 120});
  canvas.fill_rect({0, 0, 240, 120}, kumiko::Color::rgba(255, 0, 0, 64));
  canvas.pop_clip();

  // Snapping checks: fractional geometry must rasterize at full coverage
  // on whole pixels, never as a partial-coverage smear.
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.fill_rect({10.25f, 20.25f, 50.5f, 3.5f}, kumiko::colors::kBlack);
  canvas.stroke_rect({10.5f, 60.5f, 40.0f, 20.0f}, kumiko::colors::kBlack,
                     1.0f);
  canvas.stroke_line({10.5f, 100.25f}, {60.5f, 100.25f},
                     kumiko::colors::kBlack, 1.0f);
  canvas.end_frame();

  BLImageData data;
  bl_image_get_data(&canvas.image(), &data);
  printf("image %dx%d stride %td\n", data.size.w, data.size.h,
         static_cast<ptrdiff_t>(data.stride));

  // Fill at logical (10.25, 20.25) size 50.5x3.5 has fractional device
  // edges on both axes: it must cover x 21..121, y 41..47 exactly.
  CHECK(pixel(data, 20, 41) == kWhite);
  CHECK(pixel(data, 21, 41) == kBlack);
  CHECK(pixel(data, 121, 41) == kBlack);
  CHECK(pixel(data, 122, 41) == kWhite);
  CHECK(pixel(data, 40, 40) == kWhite);
  CHECK(pixel(data, 40, 41) == kBlack);
  CHECK(pixel(data, 40, 47) == kBlack);
  CHECK(pixel(data, 40, 48) == kWhite);
  // 1 DIP stroke at scale 2 is a 2 px border inside the snapped rect
  // (21..101, 121..161), with an untouched interior.
  CHECK(pixel(data, 20, 130) == kWhite);
  CHECK(pixel(data, 21, 130) == kBlack);
  CHECK(pixel(data, 22, 130) == kBlack);
  CHECK(pixel(data, 23, 130) == kWhite);
  CHECK(pixel(data, 50, 121) == kBlack);
  CHECK(pixel(data, 50, 122) == kBlack);
  CHECK(pixel(data, 50, 123) == kWhite);
  // A 1 DIP separator covers exactly two device rows.
  CHECK(pixel(data, 40, 199) == kWhite);
  CHECK(pixel(data, 40, 200) == kBlack);
  CHECK(pixel(data, 40, 201) == kBlack);
  CHECK(pixel(data, 40, 202) == kWhite);

  // Clip checks: a pushed clip bounds every later draw, and nested clips
  // intersect. Both mirror what the view tree does around each subtree.
  canvas.begin_frame();
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.push_clip({20, 20, 40, 40});
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kBlack);
  canvas.pop_clip();
  canvas.end_frame();
  bl_image_get_data(&canvas.image(), &data);

  // Clip (20, 20, 40, 40) at scale 2 covers device x 40..120, y 40..120;
  // the black fill beyond it must not land on the white surround.
  CHECK(pixel(data, 39, 60) == kWhite);
  CHECK(pixel(data, 40, 60) == kBlack);
  CHECK(pixel(data, 119, 60) == kBlack);
  CHECK(pixel(data, 120, 60) == kWhite);
  CHECK(pixel(data, 60, 39) == kWhite);
  CHECK(pixel(data, 60, 40) == kBlack);
  CHECK(pixel(data, 60, 119) == kBlack);
  CHECK(pixel(data, 60, 120) == kWhite);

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
  bl_image_get_data(&canvas.image(), &data);

  // The outer clip covers device 60..140 and the inner one 80..160, so
  // only their intersection 80..140 may be painted.
  CHECK(pixel(data, 59, 110) == kWhite);
  CHECK(pixel(data, 60, 110) == kWhite);
  CHECK(pixel(data, 79, 110) == kWhite);
  CHECK(pixel(data, 80, 110) == kBlack);
  CHECK(pixel(data, 139, 110) == kBlack);
  CHECK(pixel(data, 140, 110) == kWhite);
  CHECK(pixel(data, 110, 79) == kWhite);
  CHECK(pixel(data, 110, 80) == kBlack);
  CHECK(pixel(data, 110, 139) == kBlack);
  CHECK(pixel(data, 110, 140) == kWhite);

  if (canvas.image().write_to_file(out) != BL_SUCCESS) {
    fprintf(stderr, "write failed\n");
    return 1;
  }
  printf("wrote %s\n", out);
  if (g_failures) {
    printf("%d check(s) failed\n", g_failures);
    return 1;
  }
  return 0;
}
