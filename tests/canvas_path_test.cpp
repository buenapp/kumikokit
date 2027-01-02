// Canvas path tests shared by every raster backend. The test runs on the
// system's own canvas at scales 1, 1.25 and 2, checking exact fill areas and
// sample points, stroke geometry, clips, transforms, alpha and clean path
// recording. The base Canvas fallbacks are checked with a recording canvas.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#if defined(__HAIKU__)
#include <Application.h>
#endif

#if defined(_WIN32)
# if !defined(KUMIKOKIT_TEST_NATIVE_CANVAS) || KUMIKOKIT_TEST_NATIVE_CANVAS
#  ifndef WIN32_LEAN_AND_MEAN
#   define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#   define NOMINMAX
#  endif
#  include <windows.h>
#  include "../src/raster/d2d_canvas.h"
#  define KUMIKOKIT_CANVAS_IS_D2D 1
# endif
#elif defined(__APPLE__)
# if !defined(KUMIKOKIT_TEST_NATIVE_CANVAS) || KUMIKOKIT_TEST_NATIVE_CANVAS
#  include "../src/raster/cg_canvas.h"
#  define KUMIKOKIT_CANVAS_IS_CG 1
# endif
#elif defined(__HAIKU__)
# if !defined(KUMIKOKIT_TEST_NATIVE_CANVAS) || KUMIKOKIT_TEST_NATIVE_CANVAS
#  include <Bitmap.h>
#  include "../src/raster/haiku_canvas.h"
#  define KUMIKOKIT_CANVAS_IS_HAIKU 1
# endif
#endif

#if !defined(KUMIKOKIT_CANVAS_IS_D2D) && \
    !defined(KUMIKOKIT_CANVAS_IS_CG) && \
    !defined(KUMIKOKIT_CANVAS_IS_HAIKU)
# include "../src/raster/blend2d_canvas.h"
# define KUMIKOKIT_CANVAS_IS_BLEND2D 1
#endif

#include "kumikokit/canvas.h"
#include "kumikokit/image.h"
#include "kumikokit/path.h"

namespace {

using namespace kumiko;
using kumiko::Point;
using kumiko::Rect;

int g_failures = 0;

#define CHECK(cond)                                          \
  do {                                                       \
    if (!(cond)) {                                           \
      ++g_failures;                                          \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                        \
  } while (0)

void failf(const char* fmt, const char* what, float scale, double a,
           double b) {
  ++g_failures;
  printf("FAIL %s scale %.2f: ", what, static_cast<double>(scale));
  printf(fmt, a, b);
  printf("\n");
}

constexpr float kScales[] = {1.0f, 1.25f, 2.0f};
constexpr int kCanvasWidthLogical = 160;
constexpr int kCanvasHeightLogical = 120;
constexpr uint32_t kWhitePixel = 0x00FFFFFFu;
constexpr uint32_t kBlackPixel = 0x00000000u;
const Color kWhite = Color::rgb(255, 255, 255);
const Color kBlack = Color::rgb(0, 0, 0);

// Total coverage tolerance shared by every backend and scale: 1.5 device
// pixels plus 0.4% of the exact device area for straight shapes, and 1% for
// filled shapes with cubic curves (Direct2D flattens curves at 0.25).
constexpr double kStraightAreaFraction = 0.004;
constexpr double kCurvedFillAreaFraction = 0.01;

double area_tolerance(double expected_device_area, double fraction) {
  return 1.5 + expected_device_area * fraction;
}

double pixel_darkness(uint32_t px) {
  const double r = static_cast<double>((px >> 16) & 0xFF);
  const double g = static_cast<double>((px >> 8) & 0xFF);
  const double b = static_cast<double>(px & 0xFF);
  return 1.0 - (r + g + b) / (3.0 * 255.0);
}

double total_coverage(const std::vector<uint32_t>& pixels) {
  double total = 0.0;
  for (uint32_t px : pixels) total += pixel_darkness(px);
  return total;
}

class TestCanvas final {
 public:
  explicit TestCanvas(float scale) : scale_(scale) {
    width_ = static_cast<int>(
        std::lround(static_cast<double>(kCanvasWidthLogical) * scale_));
    height_ = static_cast<int>(
        std::lround(static_cast<double>(kCanvasHeightLogical) * scale_));
#if defined(KUMIKOKIT_CANVAS_IS_D2D)
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width_;
    bmi.bmiHeader.biHeight = -height_;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* surface = nullptr;
    dib_ = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &surface, nullptr,
                            0);
    hdc_ = CreateCompatibleDC(nullptr);
    if (dib_) SelectObject(hdc_, dib_);
    bits_ = static_cast<const uint8_t*>(surface);
    attached_ = dib_ && hdc_ && bits_ &&
                canvas_.attach(hdc_, width_, height_, scale_);
#else
    attached_ = canvas_.attach(width_, height_, scale_);
#endif
  }

  ~TestCanvas() {
#if defined(KUMIKOKIT_CANVAS_IS_D2D)
    if (hdc_) DeleteDC(hdc_);
    if (dib_) DeleteObject(dib_);
#endif
  }

  TestCanvas(const TestCanvas&) = delete;
  TestCanvas& operator=(const TestCanvas&) = delete;

  bool valid() const { return attached_; }
  float scale() const { return scale_; }
  int width() const { return width_; }
  int height() const { return height_; }
  Canvas& c() { return canvas_; }

  void begin(Color background = kWhite) {
#if defined(KUMIKOKIT_CANVAS_IS_D2D)
    canvas_.attach(hdc_, width_, height_, scale_);
#endif
    canvas_.begin_frame();
    canvas_.fill_rect(
        {0.0f, 0.0f, static_cast<float>(kCanvasWidthLogical),
         static_cast<float>(kCanvasHeightLogical)},
        background);
  }

  void end_frame() {
#if defined(KUMIKOKIT_CANVAS_IS_D2D)
    (void)canvas_.end_frame();
#else
    canvas_.end_frame();
#endif
  }

  std::vector<uint32_t> pixels() const {
    std::vector<uint32_t> out(static_cast<size_t>(width_) *
                              static_cast<size_t>(height_));
#if defined(KUMIKOKIT_CANVAS_IS_D2D)
    for (int y = 0; y < height_; ++y) {
      const uint32_t* row = reinterpret_cast<const uint32_t*>(
          bits_ + static_cast<size_t>(y) * width_ * 4);
      for (int x = 0; x < width_; ++x)
        out[static_cast<size_t>(y) * width_ + x] = row[x] & 0x00FFFFFFu;
    }
#elif defined(KUMIKOKIT_CANVAS_IS_CG)
    const uint8_t* base =
        static_cast<const uint8_t*>(CGBitmapContextGetData(canvas_.context()));
    const size_t stride =
        CGBitmapContextGetBytesPerRow(canvas_.context());
    for (int y = 0; y < height_; ++y) {
      const uint32_t* row = reinterpret_cast<const uint32_t*>(
          base + static_cast<size_t>(y) * stride);
      for (int x = 0; x < width_; ++x)
        out[static_cast<size_t>(y) * width_ + x] = row[x] & 0x00FFFFFFu;
    }
#elif defined(KUMIKOKIT_CANVAS_IS_HAIKU)
    const uint8_t* base =
        static_cast<const uint8_t*>(canvas_.bitmap()->Bits());
    const size_t stride =
        static_cast<size_t>(canvas_.bitmap()->BytesPerRow());
    for (int y = 0; y < height_; ++y) {
      const uint32_t* row = reinterpret_cast<const uint32_t*>(
          base + static_cast<size_t>(y) * stride);
      for (int x = 0; x < width_; ++x)
        out[static_cast<size_t>(y) * width_ + x] = row[x] & 0x00FFFFFFu;
    }
#else
    BLImageData data;
    if (bl_image_get_data(&canvas_.image(), &data) != BL_SUCCESS) return {};
    for (int y = 0; y < height_; ++y) {
      const uint32_t* row = reinterpret_cast<const uint32_t*>(
          static_cast<const uint8_t*>(data.pixel_data) +
          static_cast<size_t>(y) * data.stride);
      for (int x = 0; x < width_; ++x)
        out[static_cast<size_t>(y) * width_ + x] = row[x] & 0x00FFFFFFu;
    }
#endif
    return out;
  }

 private:
#if defined(KUMIKOKIT_CANVAS_IS_D2D)
  D2DCanvas canvas_;
  HDC hdc_ = nullptr;
  HBITMAP dib_ = nullptr;
  const uint8_t* bits_ = nullptr;
#elif defined(KUMIKOKIT_CANVAS_IS_CG)
  CGCanvas canvas_;
#elif defined(KUMIKOKIT_CANVAS_IS_HAIKU)
  HaikuCanvas canvas_;
#else
  Blend2DCanvas canvas_;
#endif
  bool attached_ = false;
  float scale_ = 1.0f;
  int width_ = 0;
  int height_ = 0;
};

uint32_t pixel_at(const TestCanvas& canvas,
                  const std::vector<uint32_t>& pixels, float logical_x,
                  float logical_y) {
  int x = static_cast<int>(
      std::floor(static_cast<double>(logical_x) * canvas.scale()));
  int y = static_cast<int>(
      std::floor(static_cast<double>(logical_y) * canvas.scale()));
  if (x < 0) x = 0;
  if (y < 0) y = 0;
  if (x >= canvas.width()) x = canvas.width() - 1;
  if (y >= canvas.height()) y = canvas.height() - 1;
  return pixels[static_cast<size_t>(y) *
                    static_cast<size_t>(canvas.width()) +
                static_cast<size_t>(x)];
}

double darkness_at(const TestCanvas& canvas,
                   const std::vector<uint32_t>& pixels, float logical_x,
                   float logical_y) {
  return pixel_darkness(
      pixel_at(canvas, pixels, logical_x, logical_y));
}

void check_pixel(const char* what, const TestCanvas& canvas,
                 const std::vector<uint32_t>& pixels, float logical_x,
                 float logical_y, bool dark) {
  const double value = darkness_at(canvas, pixels, logical_x, logical_y);
  const bool ok = dark ? value > 0.95 : value < 0.05;
  if (!ok) {
    ++g_failures;
    printf("FAIL %s scale %.2f at (%.2f, %.2f): darkness %.3f expected %s\n",
           what, static_cast<double>(canvas.scale()),
           static_cast<double>(logical_x), static_cast<double>(logical_y),
           value, dark ? "dark" : "light");
  }
}

void check_device_area(const char* what, float scale,
                       const std::vector<uint32_t>& pixels,
                       double expected_device_area,
                       double fraction = kStraightAreaFraction) {
  const double actual = total_coverage(pixels);
  const double tol = area_tolerance(expected_device_area, fraction);
  if (std::fabs(actual - expected_device_area) > tol) {
    failf("coverage %.3f expected %.3f", what, scale, actual,
          expected_device_area);
  }
}

void check_logical_area(const char* what, const TestCanvas& canvas,
                        const std::vector<uint32_t>& pixels,
                        double expected_logical_area,
                        double fraction = kStraightAreaFraction) {
  const double expected = expected_logical_area * canvas.scale() *
                          canvas.scale();
  const double actual = total_coverage(pixels);
  const double tol = area_tolerance(expected, fraction);
  if (std::fabs(actual - expected) > tol) {
    failf("coverage %.3f expected %.3f", what, canvas.scale(), actual,
          expected);
  }
}

void add_polygon(Path& path, std::initializer_list<Point> points) {
  bool first = true;
  for (const Point& p : points) {
    if (first) {
      path.move_to(p);
      first = false;
    } else {
      path.line_to(p);
    }
  }
  path.close();
}

void add_rect_path(Path& path, float x0, float y0, float x1, float y1) {
  path.move_to({x0, y0});
  path.line_to({x1, y0});
  path.line_to({x1, y1});
  path.line_to({x0, y1});
  path.close();
}

void add_cubic_circle(Path& path, float cx, float cy, float radius) {
  const float k = 0.5522847498307936f;
  const float r = radius;
  path.move_to({cx + r, cy});
  path.cubic_to({cx + r, cy + r * k}, {cx + r * k, cy + r}, {cx, cy + r});
  path.cubic_to({cx - r * k, cy + r}, {cx - r, cy + r * k}, {cx - r, cy});
  path.cubic_to({cx - r, cy - r * k}, {cx - r * k, cy - r}, {cx, cy - r});
  path.cubic_to({cx + r * k, cy - r}, {cx + r, cy - r * k}, {cx + r, cy});
  path.close();
}

void add_star(Path& path) {
  const double cx = 80.0;
  const double cy = 58.0;
  const double radius = 42.0;
  const double pi = 3.14159265358979323846;
  for (int i = 0; i < 5; ++i) {
    const double angle = (-90.0 + i * 144.0) * pi / 180.0;
    const Point p{static_cast<float>(cx + radius * std::cos(angle)),
                  static_cast<float>(cy + radius * std::sin(angle))};
    if (i == 0)
      path.move_to(p);
    else
      path.line_to(p);
  }
  path.close();
}

void run_fill_case(TestCanvas& canvas, const char* what, const Path& path,
                   double expected_logical_area,
                   std::initializer_list<Point> inside,
                   std::initializer_list<Point> outside,
                   double area_fraction = kStraightAreaFraction) {
  canvas.begin(kWhite);
  canvas.c().fill_path(path, kBlack);
  canvas.end_frame();
  const std::vector<uint32_t> pixels = canvas.pixels();
  check_logical_area(what, canvas, pixels, expected_logical_area,
                     area_fraction);
  for (const Point& p : inside)
    check_pixel(what, canvas, pixels, p.x, p.y, true);
  for (const Point& p : outside)
    check_pixel(what, canvas, pixels, p.x, p.y, false);
}

void test_fill_shapes(TestCanvas& canvas, float scale) {
  (void)scale;
  {
    Path triangle;
    add_polygon(triangle, {{24, 24}, {128, 24}, {64, 96}});
    run_fill_case(canvas, "triangle fill", triangle, 3744.0,
                  {{72, 48}, {45, 45}, {90, 55}},
                  {{20, 30}, {140, 30}, {30, 90}, {120, 90}, {72, 105}});
  }
  {
    Path concave;
    add_polygon(concave, {{24, 24}, {112, 24}, {112, 48}, {60, 48},
                          {60, 96}, {24, 96}});
    run_fill_case(canvas, "concave fill", concave, 3840.0,
                  {{40, 36}, {40, 80}, {90, 36}},
                  {{90, 72}, {120, 60}, {36, 108}, {20, 20}});
  }
  {
    Path star;
    add_star(star);
    // Regular pentagram silhouette with outer radius 42 and inner radius
    // R / phi^2: area = 5 * R^2 * sin(36 degrees) / phi^2.
    const double phi = (1.0 + std::sqrt(5.0)) / 2.0;
    const double area =
        5.0 * 42.0 * 42.0 * std::sin(36.0 * 3.14159265358979323846 / 180.0) /
        (phi * phi);
    run_fill_case(canvas, "star fill", star, area,
                  {{80, 58}, {80, 30}, {101, 51}},
                  {{98, 34}, {62, 34}, {80, 105}, {20, 20}, {140, 100}});
  }
  {
    Path opposite;
    add_polygon(opposite, {{32, 24}, {128, 24}, {128, 96}, {32, 96}});
    opposite.move_to({56, 44});
    opposite.line_to({56, 76});
    opposite.line_to({104, 76});
    opposite.line_to({104, 44});
    opposite.close();
    run_fill_case(canvas, "opposite hole fill", opposite, 6912.0 - 1536.0,
                  {{40, 32}, {120, 88}, {40, 88}},
                  {{80, 60}, {20, 60}, {140, 60}});
  }
  {
    Path same;
    add_polygon(same, {{32, 24}, {128, 24}, {128, 96}, {32, 96}});
    same.move_to({56, 44});
    same.line_to({104, 44});
    same.line_to({104, 76});
    same.line_to({56, 76});
    same.close();
    run_fill_case(canvas, "same direction hole fill", same, 6912.0,
                  {{40, 32}, {120, 88}, {80, 60}},
                  {{20, 60}, {140, 60}});
  }
  {
    Path circle;
    add_cubic_circle(circle, 80.0f, 60.0f, 32.0f);
    // Exact area enclosed by the four standard kappa cubics of radius 32.
    run_fill_case(canvas, "cubic circle fill", circle, 3217.891668640263,
                  {{80, 60}, {96, 60}, {64, 76}},
                  {{80, 20}, {80, 100}, {20, 60}, {140, 60}},
                  kCurvedFillAreaFraction);
  }
  {
    Path open;
    open.move_to({40, 24});
    open.line_to({120, 24});
    open.line_to({80, 92});
    run_fill_case(canvas, "open part fill", open, 2720.0,
                  {{80, 45}, {80, 80}},
                  {{80, 100}, {20, 60}, {140, 60}, {50, 80}});
  }
}

void test_fill_position(TestCanvas& canvas, float scale) {
  auto render_rect = [&](float origin_x, float origin_y) {
    canvas.begin(kWhite);
    Path path;
    add_rect_path(path, origin_x, origin_y, origin_x + 16.0f,
                  origin_y + 16.0f);
    canvas.c().fill_path(path, kBlack);
    canvas.end_frame();
    return canvas.pixels();
  };
  const float origins[][2] = {{8.0f, 8.0f}, {40.0f, 24.0f}};
  for (const auto& origin : origins) {
    const std::vector<uint32_t> pixels =
        render_rect(origin[0], origin[1]);
    const int x0 = static_cast<int>(
        std::lround(static_cast<double>(origin[0]) * scale));
    const int y0 = static_cast<int>(
        std::lround(static_cast<double>(origin[1]) * scale));
    const int x1 = static_cast<int>(std::lround(
        static_cast<double>(origin[0] + 16.0f) * scale));
    const int y1 = static_cast<int>(std::lround(
        static_cast<double>(origin[1] + 16.0f) * scale));
    int mismatches = 0;
    for (int y = 0; y < canvas.height(); ++y) {
      for (int x = 0; x < canvas.width(); ++x) {
        const bool inside = x >= x0 && x < x1 && y >= y0 && y < y1;
        const uint32_t expected = inside ? kBlackPixel : kWhitePixel;
        if (pixels[static_cast<size_t>(y) * canvas.width() + x] != expected)
          ++mismatches;
      }
    }
    if (mismatches != 0) {
      ++g_failures;
      printf("FAIL position rect at (%.1f, %.1f) scale %.2f: %d pixel "
             "mismatches\n",
             static_cast<double>(origin[0]),
             static_cast<double>(origin[1]),
             static_cast<double>(scale), mismatches);
    }
  }
}

void draw_stroke_pixels(TestCanvas& canvas, const Path& path, Color color,
                        float width,
                        Color background = kWhite) {
  canvas.begin(background);
  canvas.c().stroke_path(path, color, width);
  canvas.end_frame();
}

void test_straight_and_curved_strokes(TestCanvas& canvas, float scale) {
  Path line;
  line.move_to({40, 50});
  line.line_to({120, 50});

  Path curve;
  curve.move_to({30, 60});
  curve.cubic_to({55, 20}, {105, 100}, {130, 60});
  constexpr double kCurveLength = 113.47597693975716;

  const float widths[] = {0.0f, -2.0f, 0.25f, 1.5f, 6.0f};
  for (float width : widths) {
    // Straight line, length 80 logical units.
    draw_stroke_pixels(canvas, line, kBlack, width);
    std::vector<uint32_t> pixels = canvas.pixels();
    if (!(width > 0.0f)) {
      CHECK(total_coverage(pixels) < 1e-6);
    } else {
      const double device_width =
          std::fmax(static_cast<double>(width) * scale, 1.0);
      check_device_area("straight stroke area", scale, pixels,
                        80.0 * scale * device_width);
      if (darkness_at(canvas, pixels, 80, 50) < 0.2) {
        ++g_failures;
        printf("FAIL straight stroke center ink scale %.2f\n",
               static_cast<double>(scale));
      }
      check_pixel("straight stroke left butt", canvas, pixels, 39.5f, 50,
                  false);
      check_pixel("straight stroke right butt", canvas, pixels, 120.5f, 50,
                  false);
      check_pixel("straight stroke above", canvas, pixels, 80, 40, false);
      check_pixel("straight stroke below", canvas, pixels, 80, 60, false);
    }

    // Curved stroke, open cubic.
    draw_stroke_pixels(canvas, curve, kBlack, width);
    pixels = canvas.pixels();
    if (!(width > 0.0f)) {
      CHECK(total_coverage(pixels) < 1e-6);
    } else {
      const double device_width =
          std::fmax(static_cast<double>(width) * scale, 1.0);
      check_device_area("curved stroke area", scale, pixels,
                        kCurveLength * scale * device_width);
      double best = 0.0;
      for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
          const double value = darkness_at(
              canvas, pixels, 80.0f + dx * 0.5f, 60.0f + dy * 0.5f);
          if (value > best) best = value;
        }
      }
      const double wanted = width >= 1.5f ? 0.6 : 0.05;
      if (best < wanted) {
        ++g_failures;
        printf("FAIL curved stroke ink scale %.2f width %.2f: %.3f\n",
               static_cast<double>(scale), static_cast<double>(width), best);
      }
      check_pixel("curved stroke outside one", canvas, pixels, 76.2f, 67.1f,
                  false);
      check_pixel("curved stroke outside two", canvas, pixels, 83.8f, 52.9f,
                  false);
    }
  }
}

void test_round_joins_and_closed_strokes(TestCanvas& canvas, float scale) {
  {
    Path corner;
    corner.move_to({40, 90});
    corner.line_to({80, 30});
    corner.line_to({120, 90});
    draw_stroke_pixels(canvas, corner, kBlack, 10.0f);
    const std::vector<uint32_t> pixels = canvas.pixels();
    check_pixel("round join inside", canvas, pixels, 80, 27, true);
    check_pixel("round join no spike", canvas, pixels, 80, 22, false);
    check_pixel("round join no spike left", canvas, pixels, 77, 22, false);
    check_pixel("round join no spike right", canvas, pixels, 83, 22, false);
  }
  {
    Path open;
    open.move_to({40, 30});
    open.line_to({120, 30});
    open.line_to({120, 90});
    draw_stroke_pixels(canvas, open, kBlack, 4.0f);
    const std::vector<uint32_t> open_pixels = canvas.pixels();
    check_pixel("open stroke no diagonal", canvas, open_pixels, 80, 60,
                false);

    Path closed = open;
    closed.close();
    draw_stroke_pixels(canvas, closed, kBlack, 4.0f);
    const std::vector<uint32_t> closed_pixels = canvas.pixels();
    check_pixel("closed stroke diagonal", canvas, closed_pixels, 80, 60,
                true);
    if (!(total_coverage(closed_pixels) >
          total_coverage(open_pixels) + 10.0 * scale * scale)) {
      ++g_failures;
      printf("FAIL closed stroke adds closing edge at scale %.2f\n",
             static_cast<double>(scale));
    }
  }
}

void test_clips_and_transforms(TestCanvas& canvas, float scale) {
  Path big;
  add_rect_path(big, 16, 16, 144, 104);
  {
    canvas.begin(kWhite);
    canvas.c().push_clip({40, 32, 48, 48});
    canvas.c().fill_path(big, kBlack);
    canvas.c().pop_clip();
    canvas.end_frame();
    const std::vector<uint32_t> pixels = canvas.pixels();
    check_logical_area("single clip fill", canvas, pixels, 48.0 * 48.0);
    check_pixel("single clip inside", canvas, pixels, 60, 60, true);
    check_pixel("single clip left", canvas, pixels, 30, 60, false);
    check_pixel("single clip right", canvas, pixels, 100, 60, false);
    check_pixel("single clip top", canvas, pixels, 60, 20, false);
  }
  {
    canvas.begin(kWhite);
    canvas.c().push_clip({40, 32, 48, 48});
    canvas.c().push_clip({56, 40, 48, 48});
    canvas.c().fill_path(big, kBlack);
    canvas.c().pop_clip();
    canvas.c().pop_clip();
    canvas.end_frame();
    const std::vector<uint32_t> pixels = canvas.pixels();
    check_logical_area("nested clip fill", canvas, pixels, 32.0 * 40.0);
    check_pixel("nested clip inside", canvas, pixels, 70, 60, true);
    check_pixel("nested clip outer only", canvas, pixels, 45, 60, false);
    check_pixel("nested clip right", canvas, pixels, 100, 60, false);
    check_pixel("nested clip bottom", canvas, pixels, 70, 90, false);
  }
  {
    canvas.begin(kWhite);
    Canvas& c = canvas.c();
    Path first;
    add_rect_path(first, 20, 20, 50, 40);
    c.fill_path(first, kBlack);
    c.save();
    c.translate({40, 20});
    Path second;
    add_rect_path(second, 20, 20, 50, 40);
    c.fill_path(second, kBlack);
    c.restore();
    Path third;
    add_rect_path(third, 20, 60, 50, 80);
    c.fill_path(third, kBlack);
    canvas.end_frame();
    const std::vector<uint32_t> pixels = canvas.pixels();
    check_logical_area("translate fill", canvas, pixels, 3.0 * 600.0);
    check_pixel("translate first", canvas, pixels, 30, 30, true);
    check_pixel("translate moved", canvas, pixels, 70, 50, true);
    check_pixel("translate restored", canvas, pixels, 30, 70, true);
    check_pixel("translate not shifted", canvas, pixels, 70, 90, false);
    check_pixel("translate empty corner", canvas, pixels, 30, 95, false);
  }
}

void test_alpha_and_state(TestCanvas& canvas, float scale) {
  (void)scale;
  {
    const Color background = Color::rgb(200, 220, 240);
    canvas.begin(background);
    Path rect;
    add_rect_path(rect, 40, 30, 120, 90);
    canvas.c().fill_path(rect, Color::rgba(0, 0, 0, 128));
    canvas.end_frame();
    const std::vector<uint32_t> pixels = canvas.pixels();
    const uint32_t px = pixel_at(canvas, pixels, 80, 60);
    const int got_r = static_cast<int>((px >> 16) & 0xFF);
    const int got_g = static_cast<int>((px >> 8) & 0xFF);
    const int got_b = static_cast<int>(px & 0xFF);
    const int want_r = static_cast<int>(std::lround(200.0 * 127.0 / 255.0));
    const int want_g = static_cast<int>(std::lround(220.0 * 127.0 / 255.0));
    const int want_b = static_cast<int>(std::lround(240.0 * 127.0 / 255.0));
    if (std::abs(got_r - want_r) > 2 || std::abs(got_g - want_g) > 2 ||
        std::abs(got_b - want_b) > 2) {
      ++g_failures;
      printf("FAIL alpha fill over background: got (%d,%d,%d) want "
             "(%d,%d,%d)\n",
             got_r, got_g, got_b, want_r, want_g, want_b);
    }
    const uint32_t outside = pixel_at(canvas, pixels, 20, 20);
    CHECK(outside == ((200u << 16) | (220u << 8) | 240u));
  }
  {
    canvas.begin(kWhite);
    Path crossing;
    crossing.move_to({40, 40});
    crossing.line_to({120, 100});
    crossing.move_to({40, 100});
    crossing.line_to({120, 40});
    canvas.c().stroke_path(crossing, Color::rgba(0, 0, 0, 128), 8.0f);
    canvas.end_frame();
    const std::vector<uint32_t> pixels = canvas.pixels();
    const uint32_t arm = pixel_at(canvas, pixels, 60, 55);
    const uint32_t cross = pixel_at(canvas, pixels, 80, 70);
    const int arm_r = static_cast<int>((arm >> 16) & 0xFF);
    const int arm_g = static_cast<int>((arm >> 8) & 0xFF);
    const int arm_b = static_cast<int>(arm & 0xFF);
    const int cross_r = static_cast<int>((cross >> 16) & 0xFF);
    const int cross_g = static_cast<int>((cross >> 8) & 0xFF);
    const int cross_b = static_cast<int>((cross & 0xFF));
    if (std::abs(arm_r - cross_r) > 2 || std::abs(arm_g - cross_g) > 2 ||
        std::abs(arm_b - cross_b) > 2 || cross_r < 100 ||
        cross_g < 100 || cross_b < 100) {
      ++g_failures;
      printf("FAIL alpha crossing stroke: arm (%d,%d,%d) cross (%d,%d,%d)\n",
             arm_r, arm_g, arm_b, cross_r, cross_g, cross_b);
    }
  }
  {
    auto render_reference = [&](bool with_path) {
      canvas.begin(kWhite);
      if (with_path) {
        Path triangle;
        add_polygon(triangle, {{30, 30}, {120, 30}, {80, 90}});
        Path star;
        add_star(star);
        Path circle;
        add_cubic_circle(circle, 80.0f, 60.0f, 24.0f);
        Canvas& c = canvas.c();
        c.fill_path(triangle, Color::rgba(20, 120, 30, 110));
        c.stroke_path(star, Color::rgba(20, 20, 20, 90), 7.0f);
        c.stroke_path(circle, Color::rgba(200, 0, 0, 128), 4.5f);
        c.fill_rect({0, 0, static_cast<float>(kCanvasWidthLogical),
                     static_cast<float>(kCanvasHeightLogical)},
                    kWhite);
      }
      Canvas& c = canvas.c();
      c.fill_rect({10, 10, 50, 20}, Color::rgb(60, 120, 180));
      c.fill_rect({70, 10, 40, 20}, Color::rgba(0, 0, 0, 90));
      c.stroke_rect({10, 40, 60, 30}, kBlack, 1.0f);
      c.stroke_rounded_rect({80, 40, 50, 30}, 6.0f,
                            Color::rgb(160, 40, 20), 1.0f);
      c.fill_rounded_rect({20, 80, 40, 20}, 5.0f,
                          Color::rgb(20, 140, 60));
      c.stroke_line({10, 110}, {140, 110}, kBlack, 1.0f);
      c.stroke_line({20, 70}, {140, 20}, kBlack, 1.5f);
      c.fill_rounded_rect_gradient({90, 80, 50, 24}, 4.0f,
                                   Color::rgb(200, 200, 200),
                                   Color::rgb(80, 80, 80));
      canvas.end_frame();
      return canvas.pixels();
    };
    const std::vector<uint32_t> before = render_reference(false);
    const std::vector<uint32_t> after = render_reference(true);
    int mismatches = 0;
    for (size_t i = 0; i < before.size() && i < after.size(); ++i)
      if (before[i] != after[i]) ++mismatches;
    if (mismatches != 0 || before.size() != after.size()) {
      ++g_failures;
      printf("FAIL state leak after path calls: %d pixel mismatches\n",
             mismatches);
    }
  }
  {
    auto render_triangle = [&](bool with_transparent_line) {
      canvas.begin(kWhite);
      if (with_transparent_line) {
        canvas.c().stroke_line({10, 110}, {150, 10},
                               Color::rgba(0, 0, 0, 0), 1.0f);
      }
      Path triangle;
      add_polygon(triangle, {{24, 24}, {128, 24}, {64, 96}});
      canvas.c().fill_path(triangle, kBlack);
      canvas.end_frame();
      return canvas.pixels();
    };
    const std::vector<uint32_t> baseline = render_triangle(false);
    const std::vector<uint32_t> after_line = render_triangle(true);
    int mismatches = 0;
    for (size_t i = 0; i < baseline.size() && i < after_line.size(); ++i)
      if (baseline[i] != after_line[i]) ++mismatches;
    if (mismatches != 0 || baseline.size() != after_line.size()) {
      ++g_failures;
      printf("FAIL path after line pen state: %d pixel mismatches\n",
             mismatches);
    }
  }
}

bool point_finite(Point p) {
  return std::isfinite(p.x) && std::isfinite(p.y);
}

void check_clean_steps(const Path& path) {
  const std::vector<Path::Step>& steps = path.steps();
  bool have_part = false;
  bool after_close = false;
  for (size_t i = 0; i < steps.size(); ++i) {
    const Path::Step& step = steps[i];
    CHECK(point_finite(step.p0));
    CHECK(point_finite(step.p1));
    CHECK(point_finite(step.p2));
    if (i == 0) CHECK(step.kind == Path::Kind::Move);
    if (step.kind == Path::Kind::Move) {
      have_part = true;
      after_close = false;
    } else if (step.kind == Path::Kind::Line ||
               step.kind == Path::Kind::Cubic) {
      CHECK(have_part);
      CHECK(!after_close);
    } else if (step.kind == Path::Kind::Close) {
      CHECK(have_part);
      CHECK(!after_close);
      after_close = true;
    }
  }
}

void test_path_recording() {
  static_assert(std::is_copy_constructible_v<Path>);
  static_assert(std::is_copy_assignable_v<Path>);

  Path empty;
  CHECK(empty.empty());
  CHECK(empty.steps().empty());
  CHECK(empty == Path{});

  Path moved;
  moved.move_to({10, 20});
  CHECK(moved.empty());
  CHECK(moved.steps().size() == 1);
  CHECK(moved.steps()[0].kind == Path::Kind::Move);
  CHECK(moved.steps()[0].p0.x == 10.0f);
  CHECK(moved.steps()[0].p0.y == 20.0f);
  moved.close();
  CHECK(moved.empty());
  moved.close();
  CHECK(moved.steps().size() == 2);
  check_clean_steps(moved);

  Path line_first;
  line_first.line_to({30, 40});
  CHECK(!line_first.empty());
  CHECK(line_first.steps().size() == 2);
  CHECK(line_first.steps()[0].kind == Path::Kind::Move);
  CHECK(line_first.steps()[0].p0.x == 30.0f);
  CHECK(line_first.steps()[0].p0.y == 40.0f);
  CHECK(line_first.steps()[1].kind == Path::Kind::Line);
  CHECK(line_first.steps()[1].p0.x == 30.0f);
  CHECK(line_first.steps()[1].p0.y == 40.0f);
  check_clean_steps(line_first);

  Path cubic_first;
  cubic_first.cubic_to({10, 10}, {20, 30}, {40, 50});
  CHECK(!cubic_first.empty());
  CHECK(cubic_first.steps().size() == 2);
  CHECK(cubic_first.steps()[0].kind == Path::Kind::Move);
  CHECK(cubic_first.steps()[0].p0.x == 10.0f);
  CHECK(cubic_first.steps()[0].p0.y == 10.0f);
  CHECK(cubic_first.steps()[1].kind == Path::Kind::Cubic);
  CHECK(cubic_first.steps()[1].p0.x == 10.0f);
  CHECK(cubic_first.steps()[1].p1.x == 20.0f);
  CHECK(cubic_first.steps()[1].p2.x == 40.0f);
  CHECK(cubic_first.steps()[1].p2.y == 50.0f);
  check_clean_steps(cubic_first);

  Path after_close;
  after_close.move_to({20, 20});
  after_close.line_to({100, 20});
  after_close.line_to({100, 80});
  after_close.close();
  after_close.close();
  after_close.line_to({20, 80});
  CHECK(after_close.steps().size() == 6);
  CHECK(after_close.steps()[3].kind == Path::Kind::Close);
  CHECK(after_close.steps()[4].kind == Path::Kind::Move);
  CHECK(after_close.steps()[4].p0.x == 20.0f);
  CHECK(after_close.steps()[4].p0.y == 20.0f);
  CHECK(after_close.steps()[5].kind == Path::Kind::Line);
  CHECK(after_close.steps()[5].p0.x == 20.0f);
  CHECK(after_close.steps()[5].p0.y == 80.0f);
  check_clean_steps(after_close);

  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();
  Path nonfinite;
  nonfinite.move_to({5, 5});
  nonfinite.line_to({inf, 10});
  nonfinite.line_to({10, nan});
  nonfinite.cubic_to({10, 10}, {nan, 20}, {30, 30});
  nonfinite.cubic_to({10, 10}, {20, 20}, {30, inf});
  nonfinite.move_to({nan, 5});
  nonfinite.line_to({15, 15});
  nonfinite.move_to({inf, 5});
  nonfinite.close();
  nonfinite.close();
  CHECK(nonfinite.steps().size() == 3);
  CHECK(nonfinite.steps()[0].kind == Path::Kind::Move);
  CHECK(nonfinite.steps()[1].kind == Path::Kind::Line);
  CHECK(nonfinite.steps()[1].p0.x == 15.0f);
  CHECK(nonfinite.steps()[2].kind == Path::Kind::Close);
  check_clean_steps(nonfinite);

  Path bad_first;
  bad_first.line_to({nan, 1});
  bad_first.cubic_to({1, 1}, {2, inf}, {3, 3});
  bad_first.move_to({inf, inf});
  CHECK(bad_first.empty());
  CHECK(bad_first.steps().empty());

  Path million;
  million.move_to({0, 0});
  million.line_to({1000000, 2000000});
  CHECK(!million.empty());
  CHECK(million.steps().size() == 2);
  CHECK(point_finite(million.steps()[1].p0));
  check_clean_steps(million);

  Path copy = after_close;
  CHECK(copy == after_close);
  copy.line_to({0, 0});
  CHECK(copy != after_close);
  copy.clear();
  CHECK(copy.empty());

  Path copied_after_close;
  copied_after_close.move_to({30, 30});
  copied_after_close.line_to({90, 30});
  copied_after_close.close();
  copied_after_close.cubic_to({100, 40}, {110, 50}, {120, 60});
  CHECK(copied_after_close.steps().size() == 5);
  CHECK(copied_after_close.steps()[3].kind == Path::Kind::Move);
  CHECK(copied_after_close.steps()[3].p0.x == 30.0f);
  CHECK(copied_after_close.steps()[3].p0.y == 30.0f);
  CHECK(copied_after_close.steps()[4].kind == Path::Kind::Cubic);
  check_clean_steps(copied_after_close);
}

void test_odd_drawing(TestCanvas& canvas, float scale) {
  {
    canvas.begin(kWhite);
    Path empty;
    canvas.c().fill_path(empty, kBlack);
    canvas.c().stroke_path(empty, kBlack, 4.0f);
    canvas.end_frame();
    CHECK(total_coverage(canvas.pixels()) < 1e-6);
  }
  {
    canvas.begin(kWhite);
    Path move_only;
    move_only.move_to({80, 60});
    canvas.c().fill_path(move_only, kBlack);
    canvas.c().stroke_path(move_only, kBlack, 4.0f);
    canvas.end_frame();
    CHECK(total_coverage(canvas.pixels()) < 1e-6);
  }
  {
    Path line_first;
    line_first.line_to({40, 60});
    line_first.line_to({120, 60});
    draw_stroke_pixels(canvas, line_first, kBlack, 6.0f);
    const std::vector<uint32_t> pixels = canvas.pixels();
    check_device_area("line first stroke", scale, pixels,
                      80.0 * scale * std::fmax(6.0 * scale, 1.0));
    check_pixel("line first center", canvas, pixels, 80, 60, true);
  }
  {
    Path after_close;
    after_close.move_to({20, 20});
    after_close.line_to({100, 20});
    after_close.line_to({100, 80});
    after_close.close();
    after_close.line_to({20, 80});
    draw_stroke_pixels(canvas, after_close, kBlack, 4.0f);
    const std::vector<uint32_t> pixels = canvas.pixels();
    check_pixel("after close new part", canvas, pixels, 20, 50, true);
    check_pixel("after close diagonal", canvas, pixels, 60, 50, true);
    check_pixel("after close old edge", canvas, pixels, 60, 20, true);
  }
  {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    Path nonfinite;
    nonfinite.move_to({40, 60});
    nonfinite.line_to({nan, 60});
    nonfinite.line_to({80, 60});
    nonfinite.cubic_to({90, 60}, {100, 60}, {120, 60});
    draw_stroke_pixels(canvas, nonfinite, kBlack, 2.0f);
    const std::vector<uint32_t> pixels = canvas.pixels();
    check_pixel("nonfinite dropped", canvas, pixels, 80, 60, true);
    check_pixel("nonfinite dropped end", canvas, pixels, 115, 60, true);
  }
  {
    Path huge;
    huge.move_to({0, 0});
    huge.line_to({1000000, 0});
    huge.line_to({0, 1000000});
    huge.close();
    canvas.begin(kWhite);
    canvas.c().fill_path(huge, kBlack);
    canvas.c().stroke_path(huge, Color::rgb(0, 0, 0), 1.0f);
    canvas.end_frame();
    const std::vector<uint32_t> pixels = canvas.pixels();
    check_pixel("huge path fills view", canvas, pixels, 80, 60, true);
  }
}

class RecordingCanvas final : public Canvas {
 public:
  struct FillCall {
    Rect rect;
    Color color;
  };
  struct LineCall {
    Point a;
    Point b;
    Color color;
    float width;
  };

  std::vector<FillCall> fills;
  std::vector<LineCall> lines;

  void fill_rect(const Rect& r, Color c) override { fills.push_back({r, c}); }
  void stroke_rect(const Rect&, Color, float) override {}
  void fill_rounded_rect(const Rect&, float, Color) override {}
  void stroke_line(Point a, Point b, Color c, float width) override {
    lines.push_back({a, b, c, width});
  }
  void draw_text(std::string_view, Point, const FontSpec&, Color) override {}
  float measure_text(std::string_view, const FontSpec&) override {
    return 0.0f;
  }
  float line_height(const FontSpec&) override { return 0.0f; }
  void draw_image(const Image&, const Rect&) override {}
  void push_clip(const Rect&) override {}
  void pop_clip() override {}
  void save() override {}
  void restore() override {}
  void translate(Point) override {}
};

void test_base_path_versions() {
  RecordingCanvas canvas;
  Path triangle;
  add_polygon(triangle, {{20, 20}, {100, 20}, {60, 80}});

  canvas.fill_path(triangle, kBlack);
  CHECK(!canvas.fills.empty());
  double filled_area = 0.0;
  const Rect bounds{20.0f, 20.0f, 80.0f, 60.0f};
  for (const RecordingCanvas::FillCall& call : canvas.fills) {
    CHECK(call.rect.h > 0.0f);
    CHECK(call.rect.h <= 1.0001f);
    CHECK(call.rect.w > 0.0f);
    CHECK(bounds.contains(call.rect));
    filled_area += call.rect.w * call.rect.h;
  }
  CHECK(filled_area > 500.0);

  canvas.lines.clear();
  canvas.stroke_path(triangle, kBlack, 2.0f);
  CHECK(canvas.lines.size() >= 3);
  double line_length = 0.0;
  for (const RecordingCanvas::LineCall& call : canvas.lines) {
    line_length += std::hypot(call.b.x - call.a.x, call.b.y - call.a.y);
    CHECK(call.width == 2.0f);
    CHECK(call.color == kBlack);
  }
  CHECK(line_length > 100.0);

  canvas.fills.clear();
  canvas.lines.clear();
  Path empty;
  canvas.fill_path(empty, kBlack);
  canvas.stroke_path(empty, kBlack, 3.0f);
  canvas.stroke_path(triangle, kBlack, 0.0f);
  CHECK(canvas.fills.empty());
  CHECK(canvas.lines.empty());

  Path huge;
  huge.move_to({0, 0});
  huge.line_to({1000000, 0});
  huge.line_to({0, 1000000});
  huge.close();
  canvas.fills.clear();
  canvas.fill_path(huge, kBlack);
  CHECK(!canvas.fills.empty());
  CHECK(canvas.fills.size() <= 256);

  Path huge_curve;
  huge_curve.move_to({0, 0});
  huge_curve.cubic_to({1000000, 1000000}, {-1000000, 1000000},
                      {1000000, 0});
  canvas.lines.clear();
  canvas.stroke_path(huge_curve, kBlack, 1.0f);
  CHECK(!canvas.lines.empty());
  CHECK(canvas.lines.size() <= 256);

  Path tall;
  add_rect_path(tall, 10.0f, 20.0f, 50.0f, 1020.0f);
  canvas.fills.clear();
  canvas.fill_path(tall, kBlack);
  CHECK(!canvas.fills.empty());
  CHECK(canvas.fills.size() <= 256);
  float topmost = 1.0e9f;
  float bottommost = -1.0e9f;
  double tall_area = 0.0;
  for (const RecordingCanvas::FillCall& call : canvas.fills) {
    CHECK(call.rect.w > 39.99f && call.rect.w < 40.01f);
    CHECK(call.rect.h > 0.0f);
    if (call.rect.y < topmost) topmost = call.rect.y;
    const float bottom = call.rect.y + call.rect.h;
    if (bottom > bottommost) bottommost = bottom;
    tall_area += call.rect.w * call.rect.h;
  }
  CHECK(std::fabs(topmost - 20.0f) < 0.01f);
  CHECK(std::fabs(bottommost - 1020.0f) < 0.01f);
  CHECK(std::fabs(tall_area - 40000.0) < 1.0);

  Path long_line;
  Point last_point{0.0f, 0.0f};
  for (int i = 0; i < 3000; ++i) {
    const Point p{static_cast<float>(i),
                  static_cast<float>((i * 7) % 113)};
    if (i == 0)
      long_line.move_to(p);
    else
      long_line.line_to(p);
    last_point = p;
  }
  canvas.lines.clear();
  canvas.stroke_path(long_line, kBlack, 1.0f);
  CHECK(canvas.lines.size() == 2999);
  CHECK(!canvas.lines.empty());
  if (!canvas.lines.empty()) {
    const RecordingCanvas::LineCall& first = canvas.lines.front();
    const RecordingCanvas::LineCall& last = canvas.lines.back();
    CHECK(first.a.x == 0.0f && first.a.y == 0.0f);
    CHECK(last.b.x == last_point.x && last.b.y == last_point.y);
  }

  Path overshoot;
  overshoot.move_to({0, 0});
  overshoot.cubic_to({300, 0}, {-100, 0}, {100, 0});
  canvas.lines.clear();
  canvas.stroke_path(overshoot, kBlack, 1.0f);
  CHECK(canvas.lines.size() > 1);
  float furthest = 0.0f;
  for (const RecordingCanvas::LineCall& call : canvas.lines) {
    if (call.a.x > furthest) furthest = call.a.x;
    if (call.b.x > furthest) furthest = call.b.x;
  }
  CHECK(furthest > 110.0f);
  if (!canvas.lines.empty()) {
    const RecordingCanvas::LineCall& last = canvas.lines.back();
    CHECK(std::fabs(last.b.x - 100.0f) < 0.001f);
    CHECK(std::fabs(last.b.y) < 0.001f);
  }
}

}  // namespace

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#if defined(__HAIKU__)
  auto haiku_app = std::make_unique<BApplication>(
      "application/x-vnd.kumikokit.canvas-path-test");
#endif

  test_path_recording();
  test_base_path_versions();

  for (float scale : kScales) {
    TestCanvas canvas(scale);
    if (!canvas.valid()) {
      ++g_failures;
      printf("FAIL canvas_path_test: attach failed at scale %.2f\n",
             static_cast<double>(scale));
      continue;
    }
    test_fill_shapes(canvas, scale);
    test_fill_position(canvas, scale);
    test_straight_and_curved_strokes(canvas, scale);
    test_round_joins_and_closed_strokes(canvas, scale);
    test_clips_and_transforms(canvas, scale);
    test_alpha_and_state(canvas, scale);
    test_odd_drawing(canvas, scale);
  }

  if (g_failures) {
    printf("%d check(s) failed\n", g_failures);
    return 1;
  }
  printf("canvas_path_test: all checks passed\n");
  return 0;
}
