// FontFamily handles, font_family_installed, named family rendering and
// family-only cache invalidation. Platform font tests use fonts each system
// ships and skip visibly when none is installed.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "../src/raster/d2d_canvas.h"
#elif defined(__APPLE__)
#include "../src/raster/cg_canvas.h"
#elif defined(__HAIKU__)
#include <Application.h>
#include <Bitmap.h>
#include "../src/raster/haiku_canvas.h"
#else
#include "../src/raster/blend2d_canvas.h"
#endif

#include "kumikokit/canvas.h"
#include "kumikokit/image.h"
#include "kumikokit/measure.h"
#include "kumikokit/text_layout.h"
#include "kumikokit/theme.h"
#include "kumikokit/ui/codeview.h"
#include "kumikokit/ui/label.h"
#include "kumikokit/ui/root_view.h"
#include "kumikokit/ui/textarea.h"
#include "kumikokit/ui/textview.h"
#include "raster/font_style_choice.h"

namespace {

using namespace kumiko;
using kumiko::Point;
using kumiko::Rect;

int g_failures = 0;
bool g_skipped = false;

#define CHECK(cond)                                          \
  do {                                                       \
    if (!(cond)) {                                           \
      ++g_failures;                                          \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                        \
  } while (0)

void skip(const char* why) {
  g_skipped = true;
  printf("SKIP: %s\n", why);
}

#if defined(KUMIKOKIT_TEST_NATIVE_CANVAS) && !KUMIKOKIT_TEST_NATIVE_CANVAS
#define KUMIKOKIT_TEST_NO_PLATFORM_CANVAS 1
#endif

#if !defined(_WIN32) && !defined(__APPLE__) && !defined(__HAIKU__)
#define KUMIKOKIT_TEST_BLEND2D 1
#endif

constexpr int kCanvasW = 400;
constexpr int kCanvasH = 120;
constexpr int kCanvasScale = 2;

const Color kWhite = Color::rgb(255, 255, 255);
const Color kBlack = Color::rgb(0, 0, 0);

class NullCanvas final : public Canvas {
 public:
  struct TextCall {
    std::string text;
    Point origin;
    FontSpec font;
    Color color;
  };

  std::vector<TextCall> texts;

  void fill_rect(const Rect&, Color) override {}
  void stroke_rect(const Rect&, Color, float) override {}
  void fill_rounded_rect(const Rect&, float, Color) override {}
  void stroke_line(Point, Point, Color, float) override {}
  void draw_text(std::string_view s, Point origin, const FontSpec& font,
                 Color c) override {
    texts.push_back({std::string(s), origin, font, c});
  }
  float measure_text(std::string_view s, const FontSpec& font) override {
    return measure_ui_text(s, font);
  }
  float line_height(const FontSpec& font) override {
    return ui_line_height(font);
  }
  void draw_image(const Image&, const Rect&) override {}
  void push_clip(const Rect&) override {}
  void pop_clip() override {}
  void save() override {}
  void restore() override {}
  void translate(Point) override {}
};

bool all_text_family(const NullCanvas& canvas, FontFamily family) {
  if (canvas.texts.empty()) return false;
  for (const NullCanvas::TextCall& call : canvas.texts)
    if (!(call.font.family == family)) return false;
  return true;
}

bool saw_text_family(const NullCanvas& canvas, FontFamily family) {
  for (const NullCanvas::TextCall& call : canvas.texts)
    if (call.font.family == family) return true;
  return false;
}

bool saw_line_number_family(const NullCanvas& canvas, FontFamily family) {
  bool found = false;
  for (const NullCanvas::TextCall& call : canvas.texts) {
    if (call.text.empty()) continue;
    bool digits = true;
    for (char ch : call.text)
      if (ch < '0' || ch > '9') digits = false;
    if (!digits) continue;
    found = true;
    if (!(call.font.family == family) || !call.font.monospace ||
        call.font.bold || call.font.italic)
      return false;
  }
  return found;
}

#ifndef KUMIKOKIT_TEST_NO_PLATFORM_CANVAS

class TestCanvas final {
 public:
  explicit TestCanvas(const char* font_path) {
#if defined(_WIN32)
    (void)font_path;
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = kCanvasW * kCanvasScale;
    bmi.bmiHeader.biHeight = -kCanvasH * kCanvasScale;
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
                canvas_.attach(hdc_, kCanvasW * kCanvasScale,
                               kCanvasH * kCanvasScale,
                               static_cast<float>(kCanvasScale));
#elif defined(__APPLE__)
    (void)font_path;
    attached_ = canvas_.attach(kCanvasW * kCanvasScale,
                               kCanvasH * kCanvasScale,
                               static_cast<float>(kCanvasScale));
#elif defined(__HAIKU__)
    (void)font_path;
    attached_ = canvas_.attach(kCanvasW * kCanvasScale,
                               kCanvasH * kCanvasScale,
                               static_cast<float>(kCanvasScale));
#else
    if (font_path && *font_path)
      attached_path_ = canvas_.set_default_font_path(font_path);
    attached_ = attached_path_ &&
                canvas_.attach(kCanvasW * kCanvasScale,
                               kCanvasH * kCanvasScale,
                               static_cast<float>(kCanvasScale));
#endif
  }

  ~TestCanvas() {
#if defined(_WIN32)
    if (hdc_) DeleteDC(hdc_);
    if (dib_) DeleteObject(dib_);
#endif
  }

  TestCanvas(const TestCanvas&) = delete;
  TestCanvas& operator=(const TestCanvas&) = delete;

  bool valid() const { return attached_; }

  void begin_white() {
#if defined(_WIN32)
    canvas_.attach(hdc_, kCanvasW * kCanvasScale, kCanvasH * kCanvasScale,
                   static_cast<float>(kCanvasScale));
#endif
    canvas_.begin_frame();
    canvas_.fill_rect({0, 0, kCanvasW, kCanvasH}, kWhite);
  }

  void end_frame() { canvas_.end_frame(); }

  void draw_text(std::string_view text, Point origin, const FontSpec& font,
                 Color color = kBlack) {
    canvas_.draw_text(text, origin, font, color);
  }

  float measure_text(std::string_view text, const FontSpec& font) {
    return canvas_.measure_text(text, font);
  }

  float line_height(const FontSpec& font) {
    return canvas_.line_height(font);
  }

  std::vector<uint32_t> pixels() const {
    const int width = kCanvasW * kCanvasScale;
    const int height = kCanvasH * kCanvasScale;
    std::vector<uint32_t> out(static_cast<size_t>(width) * height);
#if defined(_WIN32)
    for (int y = 0; y < height; ++y) {
      const uint32_t* row = reinterpret_cast<const uint32_t*>(
          bits_ + static_cast<size_t>(y) * width * 4);
      for (int x = 0; x < width; ++x)
        out[static_cast<size_t>(y) * width + x] = row[x] & 0x00FFFFFFu;
    }
#elif defined(__APPLE__)
    const uint8_t* base =
        static_cast<const uint8_t*>(CGBitmapContextGetData(canvas_.context()));
    const size_t stride = CGBitmapContextGetBytesPerRow(canvas_.context());
    for (int y = 0; y < height; ++y) {
      const uint32_t* row = reinterpret_cast<const uint32_t*>(
          base + static_cast<size_t>(y) * stride);
      for (int x = 0; x < width; ++x)
        out[static_cast<size_t>(y) * width + x] = row[x] & 0x00FFFFFFu;
    }
#elif defined(__HAIKU__)
    const uint8_t* base =
        static_cast<const uint8_t*>(canvas_.bitmap()->Bits());
    const size_t stride = static_cast<size_t>(canvas_.bitmap()->BytesPerRow());
    for (int y = 0; y < height; ++y) {
      const uint32_t* row = reinterpret_cast<const uint32_t*>(
          base + static_cast<size_t>(y) * stride);
      for (int x = 0; x < width; ++x)
        out[static_cast<size_t>(y) * width + x] = row[x] & 0x00FFFFFFu;
    }
#else
    BLImageData data;
    if (bl_image_get_data(&canvas_.image(), &data) != BL_SUCCESS) return {};
    for (int y = 0; y < height; ++y) {
      const uint32_t* row = reinterpret_cast<const uint32_t*>(
          static_cast<const uint8_t*>(data.pixel_data) +
          static_cast<size_t>(y) * data.stride);
      for (int x = 0; x < width; ++x)
        out[static_cast<size_t>(y) * width + x] = row[x] & 0x00FFFFFFu;
    }
#endif
    return out;
  }

 private:
#if defined(_WIN32)
  D2DCanvas canvas_;
  HDC hdc_ = nullptr;
  HBITMAP dib_ = nullptr;
  const uint8_t* bits_ = nullptr;
#elif defined(__APPLE__)
  CGCanvas canvas_;
#elif defined(__HAIKU__)
  HaikuCanvas canvas_;
#else
  Blend2DCanvas canvas_;
  bool attached_path_ = false;
#endif
  bool attached_ = false;
};

std::vector<uint32_t> render_pixels(TestCanvas& canvas, std::string_view text,
                                    const FontSpec& font) {
  canvas.begin_white();
  canvas.draw_text(text, {12.0f, 78.0f}, font, kBlack);
  canvas.end_frame();
  return canvas.pixels();
}

bool has_ink(const std::vector<uint32_t>& pixels) {
  for (uint32_t px : pixels)
    if (px != 0x00FFFFFFu) return true;
  return false;
}

FontSpec make_font(const char* family, bool bold = false,
                   bool monospace = false, bool italic = false,
                   float size = 18.0f) {
  FontSpec font{size, bold, monospace, italic};
  if (family && *family) font.family = FontFamily(family);
  return font;
}

FontSpec make_font_list(std::initializer_list<std::string_view> families,
                        bool bold = false, bool monospace = false,
                        bool italic = false, float size = 18.0f) {
  FontSpec font{size, bold, monospace, italic};
  font.family = FontFamily(families);
  return font;
}

struct TestFonts {
  std::string primary;
  std::string alternate;
  bool found = false;
};

TestFonts pick_fonts() {
  std::vector<const char*> primary_candidates;
  std::vector<const char*> alternate_candidates;
#if defined(_WIN32)
  primary_candidates = {"Segoe UI", "Arial", "Tahoma"};
  alternate_candidates = {"Times New Roman", "Consolas", "Courier New",
                          "Georgia", "Arial"};
#elif defined(__APPLE__)
  primary_candidates = {"Helvetica", "Arial", "Menlo", "Times New Roman"};
  alternate_candidates = {"Times New Roman", "Menlo", "Courier", "Arial",
                          "Helvetica"};
#elif defined(__HAIKU__)
  primary_candidates = {"Noto Sans", "DejaVu Sans", "Noto Sans Display"};
  alternate_candidates = {"Noto Sans Mono", "Noto Serif", "DejaVu Sans Mono",
                          "DejaVu Serif", "Noto Sans CJK JP"};
#else
  primary_candidates = {"DejaVu Sans", "Liberation Sans", "Noto Sans",
                        "FreeSans"};
  alternate_candidates = {"DejaVu Serif", "Liberation Serif", "Noto Serif",
                          "DejaVu Sans Mono", "Liberation Mono",
                          "Noto Sans Mono"};
#endif
  TestFonts fonts;
  for (const char* candidate : primary_candidates) {
    if (font_family_installed(candidate)) {
      fonts.primary = candidate;
      break;
    }
  }
  if (fonts.primary.empty()) {
    printf("SKIP: no installed primary test font family\n");
    g_skipped = true;
    return fonts;
  }
  const FontSpec base{18.0f};
  const float base_width = measure_ui_text("Kumiko family 123", base);
  const float base_height = ui_line_height(base);
  for (const char* candidate : alternate_candidates) {
    if (fonts.primary == candidate) continue;
    if (!font_family_installed(candidate)) continue;
    const FontSpec font = make_font(candidate);
    const float width = measure_ui_text("Kumiko family 123", font);
    const float height = ui_line_height(font);
    if (std::fabs(width - base_width) > 0.05f ||
        std::fabs(height - base_height) > 0.05f) {
      fonts.alternate = candidate;
      break;
    }
  }
  if (fonts.alternate.empty()) {
    printf("SKIP: no installed alternate test font family with different metrics\n");
    g_skipped = true;
    return fonts;
  }
  fonts.found = true;
  return fonts;
}

void test_default_and_missing_on_canvas(TestCanvas& canvas) {
  const FontSpec missing_family = make_font("KumikoKit Missing Family 91");
  for (int mask = 0; mask < 8; ++mask) {
    const FontSpec base{16.0f, (mask & 1) != 0, (mask & 2) != 0,
                        (mask & 4) != 0};
    FontSpec missing = base;
    missing.family = missing_family.family;
    const char* text = "Default family 123";
    CHECK(std::fabs(canvas.measure_text(text, base) -
                    canvas.measure_text(text, missing)) <= 0.001f);
    CHECK(std::fabs(canvas.line_height(base) -
                    canvas.line_height(missing)) <= 0.001f);
    CHECK(std::fabs(measure_ui_text(text, base) -
                    measure_ui_text(text, missing)) <= 0.001f);
    const std::vector<uint32_t> base_pixels =
        render_pixels(canvas, text, base);
    const std::vector<uint32_t> missing_pixels =
        render_pixels(canvas, text, missing);
    CHECK(has_ink(base_pixels));
    CHECK(base_pixels == missing_pixels);
  }
}

void test_canvas_font_families(TestCanvas& canvas, const TestFonts& fonts) {
  if (!fonts.found) return;
  const std::string& primary = fonts.primary;
  const std::string& alternate = fonts.alternate;
  const std::string text = "Kumiko family 123";

  const FontSpec default_font = make_font(nullptr);
  const FontSpec alt = make_font(alternate.c_str());
  const FontSpec primary_font = make_font(primary.c_str());

  const float alt_width = canvas.measure_text(text, alt);
  const float default_width = canvas.measure_text(text, default_font);
  CHECK(alt_width > 0.0f);
  CHECK(default_width > 0.0f);
  CHECK(std::fabs(alt_width - default_width) > 0.05f);
  CHECK(std::fabs(canvas.measure_text(text, alt) -
                  measure_ui_text(text, alt)) <= 0.05f);
  CHECK(std::fabs(canvas.line_height(alt) - ui_line_height(alt)) <= 0.05f);
  const std::vector<uint32_t> alt_pixels = render_pixels(canvas, text, alt);
  const std::vector<uint32_t> default_pixels =
      render_pixels(canvas, text, default_font);
  CHECK(has_ink(alt_pixels));
  CHECK(alt_pixels != default_pixels);

  const FontSpec listed =
      make_font_list({"KumikoKit Missing Family 91", alternate.c_str()});
  CHECK(std::fabs(canvas.measure_text(text, listed) - alt_width) <= 0.05f);
  CHECK(render_pixels(canvas, text, listed) == alt_pixels);
  const FontSpec listed_second =
      make_font_list({primary.c_str(), alternate.c_str()});
  CHECK(std::fabs(canvas.measure_text(text, listed_second) -
                  canvas.measure_text(text, primary_font)) <= 0.05f);
  const FontSpec missing_list = make_font_list(
      {"KumikoKit Missing Family A", "KumikoKit Missing Family B"});
  CHECK(std::fabs(canvas.measure_text(text, missing_list) - default_width) <=
        0.001f);
  CHECK(render_pixels(canvas, text, missing_list) == default_pixels);

  const FontSpec regular = make_font(primary.c_str(), false, false, false);
  const FontSpec bold = make_font(primary.c_str(), true, false, false);
  const FontSpec italic = make_font(primary.c_str(), false, false, true);
  const FontSpec bold_italic = make_font(primary.c_str(), true, false, true);
  const auto regular_pixels = render_pixels(canvas, text, regular);
  const auto bold_pixels = render_pixels(canvas, text, bold);
  const auto italic_pixels = render_pixels(canvas, text, italic);
  const auto bold_italic_pixels = render_pixels(canvas, text, bold_italic);
  CHECK(has_ink(regular_pixels));
  CHECK(has_ink(bold_pixels) && bold_pixels != regular_pixels);
  CHECK(has_ink(italic_pixels) && italic_pixels != regular_pixels);
  CHECK(has_ink(bold_italic_pixels) && bold_italic_pixels != regular_pixels);
  for (const FontSpec& font : {regular, bold, italic, bold_italic}) {
    CHECK(std::fabs(canvas.measure_text(text, font) -
                    measure_ui_text(text, font)) <= 0.05f);
    CHECK(std::fabs(canvas.line_height(font) - ui_line_height(font)) <=
          0.05f);
  }

  const std::string missing_glyph_text = "A\xE4\xB8\xAD B";
  for (const FontSpec& font : {regular, bold, italic, bold_italic}) {
    CHECK(canvas.measure_text(missing_glyph_text, font) > 0.0f);
    CHECK(std::fabs(canvas.measure_text(missing_glyph_text, font) -
                    measure_ui_text(missing_glyph_text, font)) <= 0.05f);
    CHECK(has_ink(render_pixels(canvas, missing_glyph_text, font)));
  }

#ifdef KUMIKOKIT_TEST_BLEND2D
  {
    const std::string emoji = "\xF0\x9F\x98\x80";
    const FontSpec def = make_font(nullptr);
    const FontSpec serif = make_font(alternate.c_str());
    const float emoji_default = canvas.measure_text(emoji, def);
    CHECK(std::fabs(canvas.measure_text(emoji, serif) - emoji_default) <=
          0.05f);
    for (int mask = 0; mask < 8; ++mask) {
      const FontSpec style_def{18.0f, (mask & 1) != 0, (mask & 2) != 0,
                               (mask & 4) != 0};
      FontSpec style_serif = style_def;
      style_serif.family = FontFamily(alternate);
      CHECK(std::fabs(canvas.measure_text(emoji, style_serif) -
                      canvas.measure_text(emoji, style_def)) <= 0.05f);
      CHECK(render_pixels(canvas, emoji, style_serif) ==
            render_pixels(canvas, emoji, style_def));
    }
    const float mixed = canvas.measure_text("A" + emoji + "B", serif);
    const float expected = canvas.measure_text("A", serif) + emoji_default +
                           canvas.measure_text("B", serif);
    CHECK(std::fabs(mixed - expected) <= 0.05f);
    CHECK(has_ink(render_pixels(canvas, "A" + emoji + "B", serif)));
    const std::string combined = "a\xCD\x97";
    CHECK(std::fabs(canvas.measure_text(combined, serif) -
                    canvas.measure_text(combined, def)) <= 0.05f);
    CHECK(render_pixels(canvas, combined, serif) ==
          render_pixels(canvas, combined, def));
  }
#endif

  const FontSpec alt_mono = make_font(alternate.c_str(), false, true);
  const FontSpec alt_prop = make_font(alternate.c_str(), false, false);
  CHECK(std::fabs(canvas.measure_text(text, alt_mono) -
                  canvas.measure_text(text, alt_prop)) <= 0.001f);
  CHECK(std::fabs(canvas.line_height(alt_mono) -
                  canvas.line_height(alt_prop)) <= 0.001f);
  for (const FontSpec& font : {alt_prop, alt_mono}) {
    text::Layout layout;
    layout.set_runs({{"a\tb", {font, kBlack, false, {}}}});
    layout.layout(10000.0f);
    const text::Fragment* tab = nullptr;
    for (const text::Fragment& fragment : layout.fragments())
      if (text::is_tab_fragment(fragment)) tab = &fragment;
    CHECK(tab != nullptr);
    if (tab) {
      const float a_width = measure_ui_text("a", font);
      const float step = font.monospace
                             ? measure_ui_text("0", font) * 4.0f
                             : 4.0f * font.size;
      const float expected_stop =
          (std::floor((a_width + 0.01f) / step) + 1.0f) * step;
      CHECK(std::fabs(tab->bounds.w - (expected_stop - a_width)) <= 0.05f);
    }
  }
}

#endif  // KUMIKOKIT_TEST_NO_PLATFORM_CANVAS

void test_handle_table_and_types() {
  static_assert(std::is_trivially_copyable_v<FontFamily>);
  static_assert(std::is_trivially_copyable_v<FontSpec>);
  constexpr FontFamily kDefaultFamily;
  static_assert(kDefaultFamily.is_default());
  static_assert(kDefaultFamily == FontFamily{});
  constexpr FontSpec kConstFont{12.0f, true, false, false};
  static_assert(kConstFont.family.is_default());

  const FontSpec default_font{13.0f, false, false, false};
  const FontSpec default_font_explicit{13.0f, false, false, false,
                                       FontFamily{}};
  CHECK(default_font == default_font_explicit);
  CHECK(default_font.family.is_default());
  CHECK(default_font.family.names().empty());
  CHECK(FontFamily("").is_default());
  CHECK(FontFamily({"", ""}).is_default());
  CHECK(FontFamily().names().empty());

  const FontFamily a("DejaVu Sans");
  const FontFamily b("dejavu sans");
  const FontFamily c({"", "DejaVu Sans", ""});
  CHECK(!a.is_default());
  CHECK(a == b);
  CHECK(a == c);
  CHECK(a.id() == b.id());
  CHECK(a.id() == c.id());
  CHECK(a.names() == std::vector<std::string>{"DejaVu Sans"});

  const FontFamily list1({"Missing One", "DejaVu Serif"});
  const FontFamily list2({"missing one", "dejavu serif"});
  const FontFamily list3({"DejaVu Serif", "Missing One"});
  CHECK(list1 == list2);
  CHECK(list1.id() == list2.id());
  CHECK(list1 != list3);
  CHECK((list1.names() ==
         std::vector<std::string>{"Missing One", "DejaVu Serif"}));
  CHECK(list1 != a);

  const FontSpec named{13.0f, false, false, false, a};
  const FontSpec named_case{13.0f, false, false, false, b};
  CHECK(named == named_case);
  CHECK(named != default_font);
  const FontSpec different_bold{13.0f, true, false, false, a};
  CHECK(named != different_bold);
  CHECK(different_bold != default_font);
}

void test_font_family_installed_api() {
  CHECK(!font_family_installed(""));
  CHECK(!font_family_installed("serif"));
  CHECK(!font_family_installed("sans-serif"));
  CHECK(!font_family_installed("monospace"));
  CHECK(!font_family_installed("cursive"));
  CHECK(!font_family_installed("fantasy"));
  CHECK(!font_family_installed("KumikoKit Missing Family 91"));
}

void test_handle_threads_and_measure(bool have_installed,
                                     const std::string& installed) {
  const FontSpec missing_font =
      make_font("KumikoKit Thread Missing Family");
  std::string installed_lower;
  for (char ch : installed)
    installed_lower +=
        (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
  const float base_default =
      measure_ui_text("Thread measure 123", FontSpec{14.0f});
  const float base_missing =
      measure_ui_text("Thread measure 123", missing_font);
  const FontSpec installed_font = make_font(installed.c_str(), false, false,
                                            false, 14.0f);
  const float base_installed =
      have_installed
          ? measure_ui_text("Thread measure 123", installed_font)
          : base_default;

  const size_t threads = 8;
  std::vector<std::string> errors(threads);
  std::vector<std::thread> workers;
  for (size_t t = 0; t < threads; ++t) {
    workers.emplace_back([&, t] {
      std::string error;
      auto fail = [&](const char* what) {
        if (!error.empty()) error += "; ";
        error += what;
      };
      const FontFamily expected_handle(
          {"Missing One", "DejaVu Serif"});
      for (int i = 0; i < 300; ++i) {
        const FontFamily h1({"", "MISSING ONE", "dejavu serif", ""});
        if (!(h1 == expected_handle) || h1.id() != expected_handle.id())
          fail("handle equality");
        if (h1.names().size() != 2) fail("handle names");
        char uname[64];
        std::snprintf(uname, sizeof(uname), "Thread %zu Family %d", t, i % 5);
        const FontFamily unique(uname);
        if (!(unique == FontFamily(uname))) fail("unique handle");
      }
      const float measured_default =
          measure_ui_text("Thread measure 123", FontSpec{14.0f});
      if (std::fabs(measured_default - base_default) > 0.001f)
        fail("default measure");
      const float measured_missing =
          measure_ui_text("Thread measure 123", missing_font);
      if (std::fabs(measured_missing - base_missing) > 0.001f)
        fail("missing family measure");
      if (have_installed) {
        const FontSpec lower_font =
            make_font(installed_lower.c_str(), false, false, false, 14.0f);
        const float measured =
            measure_ui_text("Thread measure 123", lower_font);
        if (std::fabs(measured - base_installed) > 0.001f)
          fail("installed family measure");
      }
      errors[t] = std::move(error);
    });
  }
  for (std::thread& worker : workers) worker.join();
  for (const std::string& error : errors)
    if (!error.empty()) {
      ++g_failures;
      printf("FAIL thread: %s\n", error.c_str());
    }
}

void test_widget_family_refresh() {
  const FontSpec default_font{13.0f};
  const FontFamily family_a("KumikoKit Missing Family A");
  const FontFamily family_b("KumikoKit Missing Family B");
  CHECK(family_a != family_b);
  const FontSpec font_a{13.0f, false, false, false, family_a};
  const FontSpec font_b{13.0f, false, false, false, family_b};
  CHECK(font_a != default_font);
  CHECK(font_a != font_b);

  const float width_same = measure_ui_text("alpha beta", default_font);
  CHECK(std::fabs(measure_ui_text("alpha beta", font_a) - width_same) <=
        0.001f);

  {
    RootView root;
    root.set_size({400.0f, 200.0f});
    auto* label = root.add_child(std::make_unique<Label>("alpha beta gamma"));
    label->set_bounds({0.0f, 0.0f, 110.0f, 80.0f});
    label->set_wrap(true);
    label->set_font(font_a);
    NullCanvas first;
    root.dispatch_paint(first);
    CHECK(!first.texts.empty());
    CHECK(saw_text_family(first, family_a));
    label->set_font(font_b);
    NullCanvas second;
    root.dispatch_paint(second);
    CHECK(!second.texts.empty());
    CHECK(all_text_family(second, family_b));
    CHECK(!saw_text_family(second, family_a));
  }

  {
    RootView root;
    root.set_size({400.0f, 200.0f});
    auto* tv = root.add_child(std::make_unique<TextView>());
    tv->set_bounds({0.0f, 0.0f, 400.0f, 120.0f});
    tv->set_runs({
        {"left", {font_a, kBlack, false, {}, std::nullopt, false}},
        {"right", {font_b, kBlack, false, {}, std::nullopt, false}},
    });
    NullCanvas canvas;
    root.dispatch_paint(canvas);
    CHECK(saw_text_family(canvas, family_a));
    CHECK(saw_text_family(canvas, family_b));
    CHECK(tv->layout_data().fragments().size() == 2);
    if (tv->layout_data().fragments().size() == 2) {
      const auto& fragments = tv->layout_data().fragments();
      CHECK(fragments[0].font.family == family_a);
      CHECK(fragments[1].font.family == family_b);
      CHECK(std::fabs(fragments[0].bounds.w -
                      measure_ui_text("left", font_a)) <= 0.05f);
      CHECK(std::fabs(fragments[1].bounds.w -
                      measure_ui_text("right", font_b)) <= 0.05f);
    }
  }

  {
    RootView root;
    root.set_size({420.0f, 260.0f});
    auto* cv = root.add_child(std::make_unique<CodeView>());
    cv->set_bounds({0.0f, 0.0f, 420.0f, 200.0f});
    const FontSpec mono_a{13.0f, false, true, false, family_a};
    const FontSpec mono_b{13.0f, false, true, false, family_b};
    cv->set_runs({
        {"left", {mono_a, kBlack, false, {}, std::nullopt, false}},
        {"right", {mono_b, kBlack, false, {}, std::nullopt, false}},
    });
    NullCanvas first;
    root.dispatch_paint(first);
    CHECK(saw_text_family(first, family_a));
    CHECK(saw_text_family(first, family_b));
    CHECK(cv->layout_data().fragments().size() == 2);
    cv->set_base_style(mono_a, kBlack);
    cv->set_plain_text("alpha beta");
    NullCanvas before;
    root.dispatch_paint(before);
    CHECK(saw_text_family(before, family_a));
    CHECK(saw_line_number_family(before, family_a));
    cv->set_base_style(mono_b, kBlack);
    cv->set_plain_text("alpha beta");
    NullCanvas after;
    root.dispatch_paint(after);
    CHECK(saw_text_family(after, family_b));
    CHECK(saw_line_number_family(after, family_b));
    CHECK(!saw_text_family(after, family_a));
  }

  {
    RootView root;
    root.set_size({400.0f, 200.0f});
    auto* area = root.add_child(std::make_unique<TextArea>());
    area->set_bounds({0.0f, 0.0f, 220.0f, 120.0f});
    area->set_min_lines(1);
    area->set_max_lines(20);
    area->set_text("alpha beta gamma delta");
    area->set_base_style(font_a);
    int layout_notifications = 0;
    area->set_on_line_layout_changed([&] { ++layout_notifications; });
    NullCanvas before;
    root.dispatch_paint(before);
    CHECK(!before.texts.empty());
    CHECK(all_text_family(before, family_a));
    area->reset_layout_counters();
    area->set_base_style(font_b);
    CHECK(area->line_layouts() > 0);
    CHECK(area->base_font() == font_b);
    CHECK(layout_notifications == 1);
    NullCanvas after;
    root.dispatch_paint(after);
    CHECK(!after.texts.empty());
    CHECK(all_text_family(after, family_b));
    area->reset_layout_counters();
    area->set_base_style(font_b);
    CHECK(area->line_layouts() == 0);
    area->set_base_style(font_a);
    CHECK(area->line_layouts() > 0);
  }
}

void test_haiku_style_selection() {
  struct RawStyle {
    const char* name;
    uint16_t flags;
  };
  const std::vector<RawStyle> montserrat = {
      {"Medium", 64},         {"Regular", 64},
      {"Bold", 32},           {"SemiBold", 32},
      {"ExtraBold", 32},      {"Bold Italic", 33},
      {"SemiBold Italic", 33}, {"ExtraBold Italic", 33},
      {"ExtraLight", 256},    {"Thin", 256},
      {"Light", 256},         {"Black Italic", 513},
      {"Thin Italic", 257},   {"Medium Italic", 1},
      {"Light Italic", 257},  {"Italic", 1},
      {"ExtraLight Italic", 257},
  };
  auto pick = [](const std::vector<RawStyle>& raw, bool bold,
                 bool italic) {
    std::vector<raster::FontStyleOption> options;
    options.reserve(raw.size());
    for (const RawStyle& style : raw)
      options.push_back({style.name, style.flags});
    const raster::FontStyleChoice choice =
        raster::choose_font_style(options, bold, italic);
    if (choice.index >= options.size()) return raster::FontStyleChoice{};
    return choice;
  };
  auto chosen_name = [](const std::vector<RawStyle>& raw,
                        const raster::FontStyleChoice& choice)
      -> std::string_view {
    if (choice.index >= raw.size()) return {};
    return raw[choice.index].name;
  };

  std::vector<std::vector<RawStyle>> orders;
  orders.push_back(montserrat);
  std::vector<RawStyle> reversed = montserrat;
  std::reverse(reversed.begin(), reversed.end());
  orders.push_back(reversed);
  for (size_t shift : {size_t{4}, size_t{9}, size_t{13}}) {
    std::vector<RawStyle> rotated = montserrat;
    std::rotate(rotated.begin(), rotated.begin() + shift, rotated.end());
    orders.push_back(rotated);
  }
  for (const std::vector<RawStyle>& order : orders) {
    auto regular = pick(order, false, false);
    CHECK(chosen_name(order, regular) == "Regular");
    CHECK(!regular.italic && !regular.synthetic_italic);
    auto italic = pick(order, false, true);
    CHECK(chosen_name(order, italic) == "Italic");
    CHECK(italic.italic && !italic.synthetic_italic);
    auto bold = pick(order, true, false);
    CHECK(chosen_name(order, bold) == "Bold");
    CHECK(!bold.italic && !bold.synthetic_italic);
    auto bold_italic = pick(order, true, true);
    CHECK(chosen_name(order, bold_italic) == "Bold Italic");
    CHECK(bold_italic.italic && !bold_italic.synthetic_italic);
  }

  const std::vector<RawStyle> widths = {
      {"Regular Condensed", 64 | 128},
      {"Regular", 64},
      {"Bold Condensed", 32 | 128},
      {"Bold", 32},
  };
  CHECK(chosen_name(widths, pick(widths, false, false)) == "Regular");
  CHECK(chosen_name(widths, pick(widths, true, false)) == "Bold");
  const std::vector<RawStyle> condensed_by_name = {
      {"Regular Condensed", 64},
      {"Regular", 64},
  };
  CHECK(chosen_name(condensed_by_name,
                    pick(condensed_by_name, false, false)) == "Regular");

  const std::vector<RawStyle> no_regular = {
      {"Thin", 256},
      {"Light", 256},
      {"Medium", 64},
      {"ExtraLight", 256},
  };
  CHECK(chosen_name(no_regular, pick(no_regular, false, false)) ==
        "Medium");
  const std::vector<RawStyle> only_light = {
      {"Bold", 32},
      {"ExtraLight", 256},
      {"Light", 256},
      {"Thin", 256},
  };
  CHECK(chosen_name(only_light, pick(only_light, false, false)) ==
        "Light");
  const std::vector<RawStyle> no_bold = {
      {"Medium", 64},
      {"Light", 256},
      {"ExtraBold", 32},
  };
  CHECK(chosen_name(no_bold, pick(no_bold, true, false)) == "ExtraBold");
  const std::vector<RawStyle> italic_by_name = {
      {"Medium Italic", 1},
      {"Italic", 1},
  };
  CHECK(chosen_name(italic_by_name,
                    pick(italic_by_name, false, true)) == "Italic");
  const std::vector<RawStyle> no_italic = {
      {"Regular", 64},
      {"Medium", 64},
  };
  auto synthetic = pick(no_italic, false, true);
  CHECK(chosen_name(no_italic, synthetic) == "Regular");
  CHECK(!synthetic.italic && synthetic.synthetic_italic);
}

void test_color_change_still_skips_layout() {
  RootView root;
  root.set_size({400.0f, 200.0f});
  auto* area = root.add_child(std::make_unique<TextArea>());
  area->set_bounds({0.0f, 0.0f, 220.0f, 100.0f});
  area->set_text("alpha");
  const FontSpec font{13.0f, false, false, false,
                      FontFamily("KumikoKit Missing Family A")};
  area->set_base_style(font);
  area->reset_layout_counters();
  area->set_base_style(font, Color::rgb(1, 2, 3));
  CHECK(area->line_layouts() == 0);
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#if defined(__HAIKU__)
  auto haiku_app =
      std::make_unique<BApplication>("application/x-vnd.kumikokit.font-test");
#endif
  (void)argc;
  (void)argv;

  test_handle_table_and_types();
  test_haiku_style_selection();
  test_font_family_installed_api();
  test_widget_family_refresh();
  test_color_change_still_skips_layout();

  bool have_installed = false;
  std::string installed_family;
#ifndef KUMIKOKIT_TEST_NO_PLATFORM_CANVAS
  const char* font_path = argc > 1 ? argv[1] : nullptr;
  TestCanvas canvas(font_path);
  if (!canvas.valid()) {
    ++g_failures;
    printf("FAIL: test canvas could not attach\n");
  } else {
    test_default_and_missing_on_canvas(canvas);
    TestFonts fonts = pick_fonts();
    if (fonts.found) {
      test_canvas_font_families(canvas, fonts);
      have_installed = true;
      installed_family = fonts.primary;
      const std::string lower = [&] {
        std::string out = fonts.primary;
        for (char& ch : out)
          if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char>(ch - 'A' + 'a');
        return out;
      }();
      CHECK(font_family_installed(fonts.primary));
      CHECK(font_family_installed(lower));
      std::string upper = fonts.primary;
      for (char& ch : upper)
        if (ch >= 'a' && ch <= 'z')
          ch = static_cast<char>(ch - 'a' + 'A');
      CHECK(font_family_installed(upper));
      std::string mixed = fonts.primary;
      for (char& ch : mixed)
        if (ch >= 'A' && ch <= 'Z')
          ch = static_cast<char>(ch - 'A' + 'a');
        else if (ch >= 'a' && ch <= 'z')
          ch = static_cast<char>(ch - 'a' + 'A');
      CHECK(font_family_installed(mixed));
    }
  }
#else
  skip("Blend2D defaults-only build has no named font families");
#endif

  test_handle_threads_and_measure(have_installed, installed_family);

  if (g_failures) {
    printf("%d check(s) failed\n", g_failures);
    return 1;
  }
  if (g_skipped) return 77;
  return 0;
}
