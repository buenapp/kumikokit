// Tab stops in text::Layout and the text views: every tab advances to the
// next stop, draws no glyph, keeps its real width for selection and carets,
// and never reaches native text measurement or drawing.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "kumikokit/canvas.h"
#include "kumikokit/clipboard.h"
#include "kumikokit/events.h"
#include "kumikokit/measure.h"
#include "kumikokit/text_layout.h"
#include "kumikokit/theme.h"
#include "kumikokit/ui/codeview.h"
#include "kumikokit/ui/label.h"
#include "kumikokit/ui/root_view.h"
#include "kumikokit/ui/textarea.h"
#include "kumikokit/ui/textview.h"

namespace {

using namespace kumiko;

int g_failures = 0;

#define CHECK(cond)                                          \
  do {                                                       \
    if (!(cond)) {                                           \
      ++g_failures;                                          \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                        \
  } while (0)

float codepoint_count(std::string_view utf8) {
  float count = 0;
  for (unsigned char c : utf8)
    if ((c & 0xC0) != 0x80) count += 1;
  return count;
}

class RecordingCanvas final : public Canvas {
 public:
  struct TextCall {
    std::string text;
    Point origin;
    FontSpec font;
    Color color;
  };
  struct LineCall {
    Point a;
    Point b;
    Color color;
    float width;
  };
  struct FillCall {
    Rect rect;
    Color color;
  };

  std::vector<TextCall> texts;
  std::vector<LineCall> lines;
  std::vector<FillCall> fills;
  bool saw_tab = false;

  void fill_rect(const Rect& r, Color c) override {
    fills.push_back({r, c});
  }
  void stroke_rect(const Rect&, Color, float) override {}
  void fill_rounded_rect(const Rect& r, float, Color c) override {
    fills.push_back({r, c});
  }
  void stroke_line(Point a, Point b, Color c, float width) override {
    lines.push_back({a, b, c, width});
  }
  void draw_text(std::string_view s, Point origin, const FontSpec& font,
                 Color c) override {
    if (s.find('\t') != std::string_view::npos) saw_tab = true;
    texts.push_back({std::string(s), origin, font, c});
  }
  float measure_text(std::string_view s, const FontSpec& font) override {
    return codepoint_count(s) * 10.0f * (font.size / 13.0f);
  }
  float line_height(const FontSpec& font) override {
    return font.size * 1.2f;
  }
  void draw_image(const Image&, const Rect&) override {}
  void push_clip(const Rect&) override {}
  void pop_clip() override {}
  void save() override {}
  void restore() override {}
  void translate(Point) override {}
};

class RecordingMeasurer final : public TextMeasurer {
 public:
  enum class Mode { HalfSize, Codepoint10 };

  explicit RecordingMeasurer(Mode mode) : mode_(mode) {}

  float measure(std::string_view utf8, const FontSpec& font) override {
    ++calls;
    bytes += utf8.size();
    strings.emplace_back(utf8);
    if (utf8.find('\t') != std::string_view::npos) saw_tab = true;
    const auto fixed = fixed_widths.find(std::string(utf8));
    if (fixed != fixed_widths.end()) return fixed->second;
    if (mode_ == Mode::HalfSize)
      return static_cast<float>(utf8.size()) * font.size * 0.5f;
    return codepoint_count(utf8) * 10.0f;
  }
  float line_height(const FontSpec& font) override {
    return font.size * 1.2f;
  }
  void reset() {
    calls = 0;
    bytes = 0;
    strings.clear();
    saw_tab = false;
  }

  std::map<std::string, float> fixed_widths;
  size_t calls = 0;
  size_t bytes = 0;
  std::vector<std::string> strings;
  bool saw_tab = false;

 private:
  Mode mode_;
};

class ScopedMeasurer final {
 public:
  explicit ScopedMeasurer(TextMeasurer* measurer) {
    set_ui_text_measurer(measurer);
  }
  ~ScopedMeasurer() { set_ui_text_measurer(nullptr); }
  ScopedMeasurer(const ScopedMeasurer&) = delete;
  ScopedMeasurer& operator=(const ScopedMeasurer&) = delete;
};

class FakeClipboard final : public Clipboard {
 public:
  std::string data;
  void set_text(std::string_view utf8) override { data = utf8; }
  std::string get_text() override { return data; }
  bool has_text() override { return !data.empty(); }
};

MouseEvent mouse(MouseKind kind, float x, float y,
                 MouseButton btn = MouseButton::None, int click_count = 0) {
  return {kind, {x, y}, btn, 0, click_count};
}

KeyEvent key_down(uint32_t vk, bool ctrl = false, bool shift = false,
                  bool accel = false) {
  return {KeyKind::Down, 0, vk, ctrl, false, shift, accel};
}

std::string line_text(const text::Layout& layout, size_t line_index) {
  const text::Line& line = layout.lines()[line_index];
  return layout.text_range(line.glyph_start,
                           line.glyph_start + line.glyph_count);
}

const text::Fragment* fragment_named(const text::Layout& layout,
                                     std::string_view name) {
  for (const text::Fragment& f : layout.fragments())
    if (f.text == name) return &f;
  return nullptr;
}

float expected_tab_stop(float x, float step) {
  constexpr float kTolerance = 0.01f;
  return (std::floor((x + kTolerance) / step) + 1.0f) * step;
}

bool near(float a, float b, float tolerance = 0.05f) {
  return std::fabs(a - b) <= tolerance;
}

void test_tab_stops_layout_rule() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::HalfSize);
  ScopedMeasurer scoped(&measurer);
  const Color black = colors::kBlack;
  const FontSpec mono{13, false, true};
  const FontSpec proportional{13};
  const int widths[] = {1, 4, 8};

  for (const FontSpec& font : {mono, proportional}) {
    for (int width : widths) {
      const float step =
          font.monospace
              ? static_cast<float>(width) * measure_ui_text("0", font)
              : static_cast<float>(width) * font.size;
      CHECK(step > 0);
      const float x_a = measure_ui_text("a", font);
      const float x_abc = measure_ui_text("abc", font);
      const float expected_a = expected_tab_stop(x_a, step);
      const float expected_abc = expected_tab_stop(x_abc, step);

      text::Layout layout;
      CHECK(layout.tab_width() == 4);
      layout.set_tab_width(width);
      CHECK(layout.tab_width() == width);
      layout.set_base_style(font, black);

      layout.set_runs({{"a\tb", {font, black, false, {}}}});
      layout.layout(10000);
      CHECK(layout.text() == "a\tb");
      CHECK(layout.glyph_count() == 3);
      CHECK(layout.lines().size() == 1);
      CHECK(layout.fragments().size() == 3);
      const text::Fragment* tab = fragment_named(layout, "\t");
      const text::Fragment* b = fragment_named(layout, "b");
      CHECK(tab != nullptr && b != nullptr);
      if (tab && b) {
        CHECK(near(tab->bounds.x, x_a));
        CHECK(near(tab->bounds.w, expected_a - x_a));
        CHECK(near(b->bounds.x, expected_a));
        CHECK(tab->glyph_count == 1 && tab->glyph_start == 1);
      }
      CHECK(layout.text_range(1, 2) == "\t");

      layout.set_runs({{"abc\tb", {font, black, false, {}}}});
      layout.layout(10000);
      CHECK(layout.fragments().size() == 3);
      tab = fragment_named(layout, "\t");
      b = fragment_named(layout, "b");
      CHECK(tab != nullptr && b != nullptr);
      if (tab && b) {
        CHECK(near(tab->bounds.x, x_abc));
        CHECK(near(tab->bounds.w, expected_abc - x_abc));
        CHECK(near(b->bounds.x, expected_abc));
      }
      if (width >= 4 && x_a < step && x_abc < step)
        CHECK(near(expected_a, expected_abc));
    }
  }
  CHECK(!measurer.saw_tab);
}

void test_tab_stops_layout_rule_real_fonts() {
  const Color black = colors::kBlack;
  const FontSpec mono{13, false, true};
  const FontSpec proportional{13};
  const int widths[] = {1, 4, 8};
  for (const FontSpec& font : {mono, proportional}) {
    for (int width : widths) {
      const float step =
          font.monospace
              ? static_cast<float>(width) * measure_ui_text("0", font)
              : static_cast<float>(width) * font.size;
      CHECK(step > 0);
      const std::pair<const char*, const char*> cases[] = {
          {"a\tb", "a"}, {"abc\tb", "abc"}};
      for (const auto& [text, before] : cases) {
        const float x = measure_ui_text(before, font);
        const float expected = expected_tab_stop(x, step);
        text::Layout layout;
        layout.set_tab_width(width);
        layout.set_base_style(font, black);
        layout.set_runs({{text, {font, black, false, {}}}});
        layout.layout(10000);
        const text::Fragment* tab = fragment_named(layout, "\t");
        const text::Fragment* b = fragment_named(layout, "b");
        CHECK(tab != nullptr && b != nullptr);
        if (tab && b) {
          CHECK(near(tab->bounds.x, x, 0.2f));
          CHECK(near(b->bounds.x, expected, 0.2f));
          CHECK(near(tab->bounds.w, expected - x, 0.2f));
        }
      }
    }
  }
}

void test_tab_stops_widths_and_copy() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::HalfSize);
  ScopedMeasurer scoped(&measurer);
  const Color black = colors::kBlack;
  const FontSpec mono{13, false, true};

  text::Layout layout;
  CHECK(layout.tab_width() == 4);
  layout.set_base_style(mono, black);
  layout.set_runs({{"a\tb", {mono, black, false, {}}}});
  layout.layout(10000);
  const float char_w = measure_ui_text("a", mono);
  const float default_step = 4.0f * measure_ui_text("0", mono);
  const text::Fragment* b = fragment_named(layout, "b");
  CHECK(b != nullptr && near(b->bounds.x, default_step));

  measurer.reset();
  layout.set_tab_width(4);
  CHECK(measurer.calls == 0);
  CHECK(layout.tab_width() == 4);

  layout.set_tab_width(8);
  CHECK(layout.tab_width() == 8);
  CHECK(layout.fragments().size() == 3);
  b = fragment_named(layout, "b");
  const float step8 = 8.0f * measure_ui_text("0", mono);
  CHECK(step8 > 0);
  CHECK(b != nullptr && near(b->bounds.x, step8));
  const text::Fragment* tab = fragment_named(layout, "\t");
  CHECK(tab != nullptr && near(tab->bounds.x, char_w));
  CHECK(tab != nullptr && near(tab->bounds.w, step8 - char_w));

  measurer.reset();
  layout.set_tab_width(8);
  CHECK(measurer.calls == 0);
  layout.set_tab_width(0);
  layout.set_tab_width(-5);
  CHECK(layout.tab_width() == 8);
  CHECK(measurer.calls == 0);
  CHECK(layout.text() == "a\tb");

  text::Layout copied(layout);
  CHECK(copied.tab_width() == 8);
  text::Layout moved(std::move(copied));
  CHECK(moved.tab_width() == 8);
  text::Layout assigned;
  assigned = layout;
  CHECK(assigned.tab_width() == 8);
  text::Layout move_assigned;
  move_assigned = std::move(assigned);
  CHECK(move_assigned.tab_width() == 8);

  layout.set_base_style(FontSpec{16, false, true}, black);
  CHECK(layout.tab_width() == 8);
  CHECK(!measurer.saw_tab);
}

void test_tab_stops_exact_stop_and_tolerance() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::Codepoint10);
  ScopedMeasurer scoped(&measurer);
  const Color black = colors::kBlack;
  const FontSpec mono{13, false, true};
  text::Layout layout;
  layout.set_base_style(mono, black);
  layout.set_tab_width(3);  // 3 * width("0") = 30.

  layout.set_runs({{"abc\tb", {mono, black, false, {}}}});
  layout.layout(10000);
  text::Fragment tab = *fragment_named(layout, "\t");
  const text::Fragment* b = fragment_named(layout, "b");
  CHECK(near(tab.bounds.x, 30.0f));
  CHECK(near(tab.bounds.w, 30.0f));  // At a stop the tab advances.
  CHECK(b != nullptr && near(b->bounds.x, 60.0f));

  layout.set_runs({{"ab\tb", {mono, black, false, {}}}});
  layout.layout(10000);
  tab = *fragment_named(layout, "\t");
  b = fragment_named(layout, "b");
  CHECK(near(tab.bounds.x, 20.0f));
  CHECK(near(tab.bounds.w, 10.0f));
  CHECK(b != nullptr && near(b->bounds.x, 30.0f));

  // A hair before a stop counts as at the stop, so the tab is a full stop.
  measurer.fixed_widths["abc"] = 29.999f;
  layout.set_runs({{"abc\tb", {mono, black, false, {}}}});
  layout.layout(10000);
  tab = *fragment_named(layout, "\t");
  b = fragment_named(layout, "b");
  CHECK(near(tab.bounds.x, 29.999f));
  CHECK(tab.bounds.w > 29.9f);
  CHECK(b != nullptr && near(b->bounds.x, 60.0f, 0.02f));

  measurer.fixed_widths["abc"] = 30.001f;
  layout.set_runs({{"abc\tb", {mono, black, false, {}}}});
  layout.layout(10000);
  tab = *fragment_named(layout, "\t");
  b = fragment_named(layout, "b");
  CHECK(tab.bounds.w > 29.9f && tab.bounds.w < 30.0f);
  CHECK(b != nullptr && near(b->bounds.x, 60.0f, 0.02f));

  // Just past the tolerance still takes the short gap to the stop.
  measurer.fixed_widths["abc"] = 29.98f;
  layout.set_runs({{"abc\tb", {mono, black, false, {}}}});
  layout.layout(10000);
  tab = *fragment_named(layout, "\t");
  b = fragment_named(layout, "b");
  CHECK(near(tab.bounds.w, 0.02f, 0.02f));
  CHECK(b != nullptr && near(b->bounds.x, 30.0f, 0.05f));
  CHECK(!measurer.saw_tab);
}

void test_tab_stops_consecutive_and_boundaries() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::Codepoint10);
  ScopedMeasurer scoped(&measurer);
  const Color black = colors::kBlack;
  const FontSpec mono{13, false, true};
  text::Layout layout;
  layout.set_base_style(mono, black);
  layout.set_tab_width(4);  // Step 40.
  auto set = [&](const std::string& text, float width = 10000.0f) {
    layout.set_runs({{text, {mono, black, false, {}}}});
    layout.layout(width);
  };

  set("a\t\tb");
  CHECK(layout.lines().size() == 1);
  CHECK(layout.fragments().size() == 4);
  {
    const auto& f = layout.fragments();
    CHECK(f[0].text == "a" && near(f[0].bounds.x, 0) &&
          near(f[0].bounds.w, 10));
    CHECK(f[1].text == "\t" && near(f[1].bounds.x, 10) &&
          near(f[1].bounds.w, 30));
    CHECK(f[2].text == "\t" && near(f[2].bounds.x, 40) &&
          near(f[2].bounds.w, 40));
    CHECK(f[3].text == "b" && near(f[3].bounds.x, 80) &&
          near(f[3].bounds.w, 10));
  }
  CHECK(layout.glyph_count() == 4);

  set("a\t");
  CHECK(layout.lines().size() == 1);
  CHECK(layout.fragments().size() == 2);
  CHECK(layout.glyph_count() == 2);
  CHECK(layout.text_range(0, 2) == "a\t");
  CHECK(near(fragment_named(layout, "\t")->bounds.x, 10));
  CHECK(near(fragment_named(layout, "\t")->bounds.w, 30));

  set("\ta");
  CHECK(layout.lines().size() == 1);
  CHECK(layout.fragments().size() == 2);
  CHECK(near(fragment_named(layout, "\t")->bounds.x, 0));
  CHECK(near(fragment_named(layout, "\t")->bounds.w, 40));
  CHECK(near(fragment_named(layout, "a")->bounds.x, 40));

  set("\t");
  CHECK(layout.lines().size() == 1);
  CHECK(layout.fragments().size() == 1);
  CHECK(layout.glyph_count() == 1);
  CHECK(layout.text() == "\t");
  CHECK(layout.text_range(0, 1) == "\t");
  CHECK(layout.fragments()[0].text == "\t");
  CHECK(near(layout.fragments()[0].bounds.x, 0));
  CHECK(near(layout.fragments()[0].bounds.w, 40));

  set("a\t\nb");
  CHECK(layout.lines().size() == 2);
  CHECK(line_text(layout, 0) == "a\t\n");
  CHECK(line_text(layout, 1) == "b");
  CHECK(near(fragment_named(layout, "b")->bounds.x, 0));
  CHECK(layout.fragments().size() == 3);

  set("a\t\r\nb");
  CHECK(layout.lines().size() == 2);
  CHECK(line_text(layout, 0) == "a\t\r\n");
  CHECK(line_text(layout, 1) == "b");
  CHECK(near(fragment_named(layout, "b")->bounds.x, 0));

  set("\t\n");
  CHECK(layout.lines().size() == 1);
  CHECK(layout.glyph_count() == 2);
  CHECK(line_text(layout, 0) == "\t\n");
  CHECK(layout.fragments().size() == 1);

  const std::string combining = "e\xCC\x81";
  set(combining + "\tb");
  CHECK(layout.glyph_count() == 3);
  CHECK(layout.fragments().size() == 3);
  CHECK(near(fragment_named(layout, combining)->bounds.w, 20));
  CHECK(near(fragment_named(layout, "\t")->bounds.x, 20));
  CHECK(near(fragment_named(layout, "\t")->bounds.w, 20));
  CHECK(near(fragment_named(layout, "b")->bounds.x, 40));

  set("\t" + combining);
  CHECK(near(fragment_named(layout, "\t")->bounds.w, 40));
  CHECK(near(fragment_named(layout, combining)->bounds.x, 40));

  // A combining mark directly after a tab stays in that cluster and the
  // fragment still counts as a tab for drawing and measuring.
  set(std::string("\t") + "\xCC\x81");
  CHECK(layout.glyph_count() == 1);
  CHECK(layout.fragments().size() == 1);
  if (layout.fragments().size() == 1) {
    CHECK(text::is_tab_fragment(layout.fragments()[0]));
    CHECK(near(layout.fragments()[0].bounds.w, 40));
  }
  CHECK(!measurer.saw_tab);

  const std::string cjk = "\xE6\xBC\xA2";  // 漢
  set(cjk + "\tb");
  CHECK(layout.glyph_count() == 3);
  CHECK(layout.fragments().size() == 3);
  CHECK(near(fragment_named(layout, "\t")->bounds.x, 10));
  CHECK(near(fragment_named(layout, "\t")->bounds.w, 30));
  CHECK(near(fragment_named(layout, "b")->bounds.x, 40));

  set("a\t" + cjk);
  CHECK(near(fragment_named(layout, "\t")->bounds.x, 10));
  CHECK(near(fragment_named(layout, "\t")->bounds.w, 30));
  CHECK(near(fragment_named(layout, cjk)->bounds.x, 40));

  // Narrow views attach the newline to the line ended by the tab.
  set("a\t\nb", 25.0f);
  CHECK(layout.lines().size() == 2);
  CHECK(line_text(layout, 0) == "a\t\n");
  CHECK(line_text(layout, 1) == "b");
  CHECK(near(fragment_named(layout, "\t")->bounds.w, 15.0f));
  CHECK(near(fragment_named(layout, "b")->bounds.x, 0));

  set("a\t\r\nb", 25.0f);
  CHECK(layout.lines().size() == 2);
  CHECK(line_text(layout, 0) == "a\t\r\n");
  CHECK(line_text(layout, 1) == "b");

  set("\t\n", 25.0f);
  CHECK(layout.lines().size() == 1);
  CHECK(line_text(layout, 0) == "\t\n");
  CHECK(near(fragment_named(layout, "\t")->bounds.w, 25.0f));
  CHECK(!measurer.saw_tab);
}

void test_tab_stops_wrapping() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::Codepoint10);
  ScopedMeasurer scoped(&measurer);
  const Color black = colors::kBlack;
  const FontSpec mono{13, false, true};
  const float line_height = ui_line_height(mono);
  text::Layout layout;
  layout.set_base_style(mono, black);
  layout.set_tab_width(4);  // Step 40.
  auto set = [&](const std::string& text, float width) {
    layout.set_runs({{text, {mono, black, false, {}}}});
    layout.layout(width);
  };

  set("a\tb", 1000.0f);
  CHECK(layout.lines().size() == 1);
  CHECK(layout.glyph_count() == 3);
  CHECK(near(fragment_named(layout, "\t")->bounds.x, 10));
  CHECK(near(fragment_named(layout, "\t")->bounds.w, 30));
  CHECK(near(fragment_named(layout, "b")->bounds.x, 40));

  set("\t", 25.0f);
  CHECK(layout.lines().size() == 1);
  CHECK(near(layout.height(), line_height));
  CHECK(near(fragment_named(layout, "\t")->bounds.w, 25.0f));

  set("a\t", 25.0f);
  CHECK(layout.lines().size() == 1);
  CHECK(line_text(layout, 0) == "a\t");
  CHECK(near(fragment_named(layout, "\t")->bounds.x, 10));
  CHECK(near(fragment_named(layout, "\t")->bounds.w, 15));

  set("a\tb", 25.0f);
  CHECK(layout.lines().size() == 2);
  CHECK(line_text(layout, 0) == "a\t");
  CHECK(line_text(layout, 1) == "b");
  CHECK(near(layout.height(), 2.0f * line_height));
  CHECK(near(fragment_named(layout, "\t")->bounds.x, 10));
  CHECK(near(fragment_named(layout, "\t")->bounds.w, 15));
  CHECK(near(fragment_named(layout, "b")->bounds.x, 0));

  set("\tb", 25.0f);
  CHECK(layout.lines().size() == 2);
  CHECK(line_text(layout, 0) == "\t");
  CHECK(line_text(layout, 1) == "b");
  CHECK(near(fragment_named(layout, "\t")->bounds.w, 25.0f));
  CHECK(near(fragment_named(layout, "b")->bounds.x, 0));

  set("\t\t", 25.0f);
  CHECK(layout.lines().size() == 2);
  CHECK(layout.glyph_count() == 2);
  CHECK(line_text(layout, 0) == "\t");
  CHECK(line_text(layout, 1) == "\t");
  CHECK(near(layout.height(), 2.0f * line_height));
  CHECK(near(layout.fragments()[0].bounds.w, 25.0f));
  CHECK(near(layout.fragments()[1].bounds.w, 25.0f));

  set("abc\t", 35.0f);
  CHECK(layout.lines().size() == 1);
  CHECK(line_text(layout, 0) == "abc\t");
  CHECK(near(fragment_named(layout, "\t")->bounds.x, 30));
  CHECK(near(fragment_named(layout, "\t")->bounds.w, 5));

  // A stop grid on a wrapped continuation line starts at that line's text.
  set("aaaa b\tc", 50.0f);
  CHECK(layout.lines().size() == 2);
  CHECK(line_text(layout, 0) == "aaaa ");
  CHECK(line_text(layout, 1) == "b\tc");
  const text::Fragment* tab = fragment_named(layout, "\t");
  CHECK(tab != nullptr);
  if (tab) {
    CHECK(near(tab->bounds.x, 10));
    CHECK(near(tab->bounds.w, 30));
    CHECK(near(fragment_named(layout, "c")->bounds.x, 40));
  }

  // A hard newline also starts a fresh stop grid.
  set("aaaa\nbb\tc", 1000.0f);
  CHECK(layout.lines().size() == 2);
  CHECK(line_text(layout, 1) == "bb\tc");
  tab = fragment_named(layout, "\t");
  CHECK(tab != nullptr && near(tab->bounds.x, 20));
  CHECK(tab != nullptr && near(tab->bounds.w, 20));
  CHECK(near(fragment_named(layout, "c")->bounds.x, 40));
  CHECK(!measurer.saw_tab);
}

void test_tab_stops_mixed_fonts_and_fragments() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::HalfSize);
  ScopedMeasurer scoped(&measurer);
  const Color black = colors::kBlack;
  const Color link_color = Color::rgb(0, 0, 220);
  const FontSpec mono{20, false, true};
  const FontSpec proportional{20};
  // width("a") = 10 in both fonts; a monospace stop is 4 * 10 = 40 and a
  // proportional stop is 4 * 20 = 80.
  CHECK(near(measure_ui_text("a", mono), 10));
  CHECK(near(measure_ui_text("0", mono), 10));

  text::Layout layout;
  layout.set_runs({
      {"a", {mono, black, false, {}}},
      {"\t", {proportional, link_color, true, "https://tab.test"}},
      {"b", {mono, black, false, {}}},
  });
  layout.layout(10000);
  CHECK(layout.fragments().size() == 3);
  CHECK(layout.glyph_count() == 3);
  {
    const auto& f = layout.fragments();
    CHECK(f[0].text == "a" && near(f[0].bounds.x, 0) &&
          near(f[0].bounds.w, 10));
    CHECK(f[1].text == "\t" && near(f[1].bounds.x, 10) &&
          near(f[1].bounds.w, 70));
    CHECK(f[1].font.size == 20 && !f[1].font.monospace);
    CHECK(f[1].link && f[1].href == "https://tab.test");
    CHECK(f[1].color == link_color);
    CHECK(f[1].glyph_start == 1 && f[1].glyph_count == 1 &&
          f[1].text_offset == 1 && f[1].run == 1);
    CHECK(f[2].text == "b" && near(f[2].bounds.x, 80) &&
          near(f[2].bounds.w, 10));
  }

  layout.set_runs({
      {"a", {proportional, black, false, {}}},
      {"\t", {mono, black, false, {}}},
      {"b", {proportional, black, false, {}}},
  });
  layout.layout(10000);
  CHECK(layout.fragments().size() == 3);
  {
    const auto& f = layout.fragments();
    CHECK(near(f[0].bounds.x, 0) && near(f[0].bounds.w, 10));
    CHECK(f[1].text == "\t" && f[1].font.monospace &&
          near(f[1].bounds.x, 10) && near(f[1].bounds.w, 30));
    CHECK(near(f[2].bounds.x, 40) && near(f[2].bounds.w, 10));
  }

  // A tab is always its own fragment, splitting text that would otherwise
  // merge into one fragment.
  layout.set_runs({{"ab", {mono, black, false, {}}}});
  layout.layout(10000);
  CHECK(layout.fragments().size() == 1);
  CHECK(layout.fragments()[0].text == "ab");

  layout.set_runs({{"a\tb", {mono, black, false, {}}}});
  layout.layout(10000);
  CHECK(layout.fragments().size() == 3);
  CHECK(layout.fragments()[0].text == "a");
  CHECK(layout.fragments()[1].text == "\t");
  CHECK(layout.fragments()[2].text == "b");
  CHECK(!measurer.saw_tab);
}

void test_tab_stops_caret_selection_highlights() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::Codepoint10);
  ScopedMeasurer scoped(&measurer);
  const Color black = colors::kBlack;
  const FontSpec mono{13, false, true};
  text::Layout layout;
  layout.set_base_style(mono, black);
  layout.set_tab_width(4);  // Step 40.
  layout.set_runs({{"a\tb", {mono, black, false, {}}}});
  layout.layout(10000);
  CHECK(layout.glyph_count() == 3);
  CHECK(layout.fragments().size() == 3);
  CHECK(layout.text_range(1, 2) == "\t");
  const float mid_y = layout.lines()[0].height * 0.5f;
  CHECK(layout.caret_pos_for({2.0f, mid_y}) == 0);
  CHECK(layout.caret_pos_for({7.0f, mid_y}) == 1);
  CHECK(layout.caret_pos_for({15.0f, mid_y}) == 1);  // left half of the tab
  CHECK(layout.caret_pos_for({35.0f, mid_y}) == 2);  // right half
  CHECK(layout.caret_pos_for({42.0f, mid_y}) == 2);  // left half of b
  CHECK(layout.caret_pos_for({48.0f, mid_y}) == 3);  // right half of b

  const Color selection_color = Color::rgb(70, 80, 90);
  RecordingCanvas selected_tab;
  layout.draw_selection(selected_tab, {0, 0}, 1, 2, selection_color);
  CHECK(selected_tab.fills.size() == 1);
  if (selected_tab.fills.size() == 1) {
    CHECK(near(selected_tab.fills[0].rect.x, 10));
    CHECK(near(selected_tab.fills[0].rect.w, 30));
  }

  RecordingCanvas selected_all;
  layout.draw_selection(selected_all, {0, 0}, 0, 3, selection_color);
  CHECK(selected_all.fills.size() == 3);
  if (selected_all.fills.size() == 3) {
    CHECK(near(selected_all.fills[0].rect.x, 0));
    CHECK(near(selected_all.fills[0].rect.w, 10));
    CHECK(near(selected_all.fills[1].rect.x, 10));
    CHECK(near(selected_all.fills[1].rect.w, 30));
    CHECK(near(selected_all.fills[2].rect.x, 40));
    CHECK(near(selected_all.fills[2].rect.w, 10));
  }

  measurer.reset();
  text::Layout::HighlightWork work;
  RecordingCanvas highlighted;
  layout.draw_highlights(highlighted, {0, 0}, {{1, 2}}, false, 0, 0,
                         selection_color, selection_color, 0, 100, &work);
  CHECK(highlighted.fills.size() == 1);
  if (highlighted.fills.size() == 1) {
    CHECK(near(highlighted.fills[0].rect.x, 10));
    CHECK(near(highlighted.fills[0].rect.w, 30));
  }
  CHECK(measurer.calls == 0);
  CHECK(work.cluster_measures == 0);

  text::Layout::HighlightWork all_work;
  RecordingCanvas highlighted_all;
  layout.draw_highlights(highlighted_all, {0, 0}, {{0, 3}}, false, 0, 0,
                         selection_color, selection_color, 0, 100,
                         &all_work);
  CHECK(highlighted_all.fills.size() == 3);
  if (highlighted_all.fills.size() == 3 &&
      selected_all.fills.size() == 3) {
    for (size_t i = 0; i < 3; ++i) {
      CHECK(near(highlighted_all.fills[i].rect.x,
                 selected_all.fills[i].rect.x));
      CHECK(near(highlighted_all.fills[i].rect.w,
                 selected_all.fills[i].rect.w));
      CHECK(near(highlighted_all.fills[i].rect.y,
                 selected_all.fills[i].rect.y));
      CHECK(near(highlighted_all.fills[i].rect.h,
                 selected_all.fills[i].rect.h));
    }
  }
  CHECK(measurer.calls == 2);  // "a" and "b", never the tab.
  CHECK(all_work.cluster_measures == 2);
  CHECK(!measurer.saw_tab);

  ThemeColors theme = classic_modern_theme();
  theme.text = black;
  theme.selection = Color::rgb(70, 80, 90);
  theme.text_highlight = Color::rgb(10, 20, 30);
  Theme::Scope theme_scope(theme);
  RootView root;
  root.set_size({400, 200});
  auto* tv = root.add_child(std::make_unique<TextView>());
  tv->set_bounds({0, 0, 400, 200});
  tv->set_base_style(mono, black);
  tv->set_plain_text("a\tb");
  FakeClipboard clip;
  tv->set_clipboard(&clip);
  std::vector<size_t> clicks;
  tv->set_on_click([&](size_t offset) { clicks.push_back(offset); });
  const float y = layout.lines()[0].height * 0.5f;
  root.dispatch_mouse(mouse(MouseKind::Down, 15.0f, y, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 15.0f, y, MouseButton::Left));
  CHECK(clicks.size() == 1 && clicks.back() == 1);
  root.dispatch_mouse(mouse(MouseKind::Down, 35.0f, y, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 35.0f, y, MouseButton::Left));
  CHECK(clicks.size() == 2 && clicks.back() == 2);

  root.dispatch_mouse(mouse(MouseKind::Down, 2.0f, y, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Move, 45.0f, y));
  root.dispatch_mouse(mouse(MouseKind::Up, 45.0f, y, MouseButton::Left));
  CHECK((tv->selection() == std::pair<uint32_t, uint32_t>{0, 3}));
  CHECK(tv->selected_text() == "a\tb");
  root.dispatch_key(key_down('C', true, false, true));
  CHECK(clip.data == "a\tb");
  tv->set_selection(1, 2);
  CHECK(tv->selected_text() == "\t");
  CHECK(tv->a11y_name() == "a\tb");
}

void test_tab_stops_label() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::Codepoint10);
  ScopedMeasurer scoped(&measurer);
  ThemeColors theme = classic_modern_theme();
  Theme::Scope theme_scope(theme);
  const FontSpec mono{13, false, true};
  const FontSpec proportional{13};

  Label label("a\tb");
  label.set_font(mono);
  label.set_bounds({0, 0, 300, 30});
  const Size mono_size = label.preferred_size();
  CHECK(near(mono_size.w, 50.0f));  // Stop 40 plus the b width 10.
  CHECK(near(mono_size.h, ui_line_height(mono)));
  RecordingCanvas mono_canvas;
  label.paint_tree(mono_canvas);
  CHECK(!mono_canvas.saw_tab);
  CHECK(mono_canvas.texts.size() == 2);
  bool saw_a = false, saw_b = false;
  const float baseline = 30.0f * 0.5f + mono.size * 0.35f;
  for (const auto& call : mono_canvas.texts) {
    if (call.text == "a") {
      saw_a = true;
      CHECK(near(call.origin.x, 0));
      CHECK(near(call.origin.y, baseline));
    }
    if (call.text == "b") {
      saw_b = true;
      CHECK(near(call.origin.x, 40));
      CHECK(near(call.origin.y, baseline));
    }
  }
  CHECK(saw_a && saw_b);
  CHECK(!measurer.saw_tab);

  label.set_font(proportional);
  const Size prop_size = label.preferred_size();
  CHECK(near(prop_size.w, 62.0f));  // Stop 4 * 13 = 52 plus b width 10.
  RecordingCanvas prop_canvas;
  label.paint_tree(prop_canvas);
  CHECK(!prop_canvas.saw_tab);
  bool prop_b = false;
  for (const auto& call : prop_canvas.texts) {
    if (call.text == "b") {
      prop_b = true;
      CHECK(near(call.origin.x, 52));
    }
  }
  CHECK(prop_b);
  CHECK(!measurer.saw_tab);

  label.set_wrap(true);
  label.set_bounds({0, 0, 300, 30});
  RecordingCanvas wrap_canvas;
  label.paint_tree(wrap_canvas);
  CHECK(!wrap_canvas.saw_tab);
  bool wrap_b = false;
  for (const auto& call : wrap_canvas.texts)
    if (call.text == "b") {
      wrap_b = true;
      CHECK(near(call.origin.x, 52));
    }
  CHECK(wrap_b);

  // A label without tabs keeps its direct draw and does no layout work.
  Label plain("hello");
  plain.set_font(mono);
  plain.set_bounds({0, 0, 100, 20});
  measurer.reset();
  RecordingCanvas plain_canvas;
  plain.paint_tree(plain_canvas);
  CHECK(measurer.calls == 0);
  CHECK(plain_canvas.texts.size() == 1 &&
        plain_canvas.texts.front().text == "hello");
  const Size plain_size = plain.preferred_size();
  CHECK(measurer.calls == 1);
  CHECK(near(plain_size.w, 50));
}

void test_tab_stops_text_view_and_code_view() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::HalfSize);
  ScopedMeasurer scoped(&measurer);
  ThemeColors theme = classic_modern_theme();
  theme.text = colors::kBlack;
  theme.selection = Color::rgb(70, 80, 90);
  theme.text_highlight = Color::rgb(10, 20, 30);
  Theme::Scope theme_scope(theme);
  const Color black = colors::kBlack;
  const FontSpec mono{13, false, true};

  RootView root;
  root.set_size({500, 250});
  auto* tv = root.add_child(std::make_unique<TextView>());
  tv->set_bounds({0, 0, 400, 200});
  tv->set_base_style(mono, black);
  tv->set_plain_text("a\tb");
  CHECK(tv->tab_width() == 4);
  RecordingCanvas initial;
  root.dispatch_paint(initial);
  const float step4 = 4.0f * measure_ui_text("0", mono);
  const float step8 = 8.0f * measure_ui_text("0", mono);
  const float char_w = measure_ui_text("a", mono);
  CHECK(fragment_named(tv->layout_data(), "b") != nullptr &&
        near(fragment_named(tv->layout_data(), "b")->bounds.x, step4));

  tv->set_selection(1, 2);
  tv->set_highlights({{0, 2}}, -1);
  measurer.reset();
  tv->set_tab_width(4);
  tv->set_tab_width(0);
  tv->set_tab_width(-2);
  CHECK(tv->tab_width() == 4);
  CHECK(measurer.calls == 0);
  CHECK(measurer.strings.empty());

  root.take_damage();
  tv->set_tab_width(8);
  CHECK(tv->tab_width() == 8);
  CHECK(tv->layout_data().text() == "a\tb");
  CHECK((tv->selection() == std::pair<uint32_t, uint32_t>{1, 2}));
  CHECK(tv->selected_text() == "\t");
  const text::Fragment* tab = fragment_named(tv->layout_data(), "\t");
  const text::Fragment* b = fragment_named(tv->layout_data(), "b");
  CHECK(tab != nullptr && near(tab->bounds.x, char_w));
  CHECK(tab != nullptr && near(tab->bounds.w, step8 - char_w));
  CHECK(b != nullptr && near(b->bounds.x, step8));
  CHECK(tv->layout_data().lines().size() == 1);

  RecordingCanvas changed;
  root.take_damage();
  root.dispatch_paint(changed);
  bool saw_highlight = false;
  bool saw_selection = false;
  for (const auto& fill : changed.fills) {
    if (fill.color == theme.text_highlight) {
      saw_highlight = true;
      CHECK(near(fill.rect.w, char_w) ||
            near(fill.rect.x, char_w));
    }
    if (fill.color == theme.selection) {
      saw_selection = true;
      CHECK(near(fill.rect.x, char_w));
      CHECK(near(fill.rect.w, step8 - char_w));
    }
  }
  CHECK(saw_highlight && saw_selection);

  auto* cv = root.add_child(std::make_unique<CodeView>());
  cv->set_bounds({100, 100, 380, 140});
  cv->set_line_numbers(false);
  cv->set_base_style(mono, black);
  cv->set_plain_text("a\tb");
  CHECK(cv->tab_width() == 4);
  root.dispatch_paint(changed);
  CHECK(fragment_named(cv->layout_data(), "b") != nullptr &&
        near(fragment_named(cv->layout_data(), "b")->bounds.x, step4));
  cv->select_all();
  CHECK((cv->selection() == std::pair<uint32_t, uint32_t>{0, 3}));
  CHECK(cv->selected_text() == "a\tb");

  measurer.reset();
  cv->set_tab_width(4);
  cv->set_tab_width(0);
  cv->set_tab_width(-3);
  CHECK(cv->tab_width() == 4);
  CHECK(measurer.calls == 0);
  CHECK((cv->selection() == std::pair<uint32_t, uint32_t>{0, 3}));

  cv->set_tab_width(8);
  CHECK(cv->tab_width() == 8);
  CHECK(cv->layout_data().text() == "a\tb");
  CHECK((cv->selection() == std::pair<uint32_t, uint32_t>{0, 3}));
  CHECK(cv->selected_text() == "a\tb");
  CHECK(cv->a11y_name() == "a\tb");
  CHECK(fragment_named(cv->layout_data(), "\t") != nullptr &&
        near(fragment_named(cv->layout_data(), "\t")->bounds.w,
             step8 - char_w));
  CHECK(fragment_named(cv->layout_data(), "b") != nullptr &&
        near(fragment_named(cv->layout_data(), "b")->bounds.x, step8));
  CHECK(!measurer.saw_tab);

  RecordingCanvas cv_canvas;
  cv->paint_tree(cv_canvas);
  CHECK(!cv_canvas.saw_tab);
}

struct TextAreaRig {
  RootView root;
  TextArea* area = nullptr;
  FakeClipboard clip;

  TextAreaRig() {
    root.set_size({400, 300});
    area = root.add_child(std::make_unique<TextArea>());
    area->set_bounds({0, 0, 300, 150});
    area->set_clipboard(&clip);
    root.set_focus(area);
  }
};

void test_tab_stops_text_area_state() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::HalfSize);
  ScopedMeasurer scoped(&measurer);
  ThemeColors theme = classic_modern_theme();
  theme.text = colors::kBlack;
  theme.selection = Color::rgb(70, 80, 90);
  theme.text_highlight = Color::rgb(10, 20, 30);
  Theme::Scope theme_scope(theme);
  const Color black = colors::kBlack;
  const FontSpec mono{13, false, true};

  TextAreaRig rig;
  TextArea& area = *rig.area;
  area.set_base_style(mono);
  CHECK(area.tab_width() == 4);
  area.set_text("a\tb");
  area.replace({0, 0}, "x");  // Now "xa\tb"; undo returns to "a\tb".
  area.set_caret(1);
  area.set_caret(3, true);  // Selects "a\t".
  area.set_highlights({{0, 3}});
  CHECK(area.text() == "xa\tb");
  CHECK(area.caret() == 3);
  const TextArea::Range selected_before = area.selection();
  CHECK(selected_before.begin == 1 && selected_before.end == 3);
  const float old_caret_x = area.ime_caret_rect().x;

  int changes = 0;
  int layout_notifies = 0;
  area.set_on_changed([&](const std::string&) { ++changes; });
  area.set_on_line_layout_changed([&] { ++layout_notifies; });

  area.reset_layout_counters();
  RecordingCanvas before;
  rig.root.take_damage();
  rig.root.dispatch_paint(before);
  CHECK(area.line_layouts() == 0);
  CHECK(changes == 0);
  CHECK(layout_notifies == 0);

  rig.root.take_damage();
  area.set_tab_width(4);
  area.set_tab_width(0);
  area.set_tab_width(-4);
  CHECK(area.tab_width() == 4);
  CHECK(area.line_layouts() == 0);
  CHECK(changes == 0);
  CHECK(layout_notifies == 0);
  const Damage same_damage = rig.root.take_damage();
  CHECK(!same_damage.full && same_damage.rects.empty());

  area.set_tab_width(8);
  CHECK(area.tab_width() == 8);
  CHECK(area.text() == "xa\tb");
  CHECK(area.caret() == 3);
  const TextArea::Range selected_after = area.selection();
  CHECK(selected_after.begin == selected_before.begin &&
        selected_after.end == selected_before.end);
  CHECK(area.line_layouts() > 0);
  CHECK(changes == 0);
  CHECK(layout_notifies == 1);
  const float new_caret_x = area.ime_caret_rect().x;
  CHECK(new_caret_x > old_caret_x + 1.0f);
  CHECK(near(new_caret_x - old_caret_x,
             8.0f * measure_ui_text("0", mono) -
                 4.0f * measure_ui_text("0", mono),
             0.2f));

  RecordingCanvas after;
  rig.root.take_damage();
  rig.root.dispatch_paint(after);
  CHECK(!after.saw_tab);
  bool saw_highlight = false, saw_selection = false;
  for (const auto& fill : after.fills) {
    if (fill.color == theme.text_highlight) saw_highlight = true;
    if (fill.color == theme.selection) saw_selection = true;
  }
  CHECK(saw_highlight && saw_selection);

  rig.clip.data.clear();
  rig.root.dispatch_key(key_down('C', false, false, true));
  CHECK(rig.clip.data == "a\t");

  area.undo();
  CHECK(area.text() == "a\tb");
  area.redo();
  CHECK(area.text() == "xa\tb");

  // Paste and accessibility keep the tab character.
  area.set_text("");
  rig.clip.data = "p\tq";
  rig.root.dispatch_key(key_down('V', false, false, true));
  CHECK(area.text() == "p\tq");
  CHECK(area.a11y_value() == "p\tq");

  // Composition survives a tab width change and its caret follows.
  {
    TextAreaRig comp_rig;
    TextArea& comp_area = *comp_rig.area;
    comp_area.set_base_style(mono);
    comp_area.set_text("a\tb");
    comp_area.set_caret(1);
    comp_area.ime_composition_begin();
    IMEComposition comp;
    comp.text = "XY";
    comp.caret = 2;
    comp.spans.push_back({0, 2, true});
    comp_area.ime_composition_update(comp);
    CHECK(comp_area.ime_composing());
    const Rect old_rect = comp_area.ime_caret_rect();
    comp_area.set_tab_width(8);
    CHECK(comp_area.ime_composing());
    CHECK(comp_area.ime_composition().text == "XY");
    CHECK(comp_area.text() == "a\tb");
    CHECK(comp_area.caret() == 1);
    const Rect new_rect = comp_area.ime_caret_rect();
    CHECK(new_rect.h > 0);
    (void)old_rect;
    RecordingCanvas comp_canvas;
    comp_rig.root.take_damage();
    comp_rig.root.dispatch_paint(comp_canvas);
    CHECK(!comp_canvas.saw_tab);
    CHECK(!measurer.saw_tab);
    comp_area.ime_composition_cancel();
    CHECK(comp_area.text() == "a\tb");
  }

  // Scroll position survives a tab width change when line heights do not.
  {
    RootView scroll_root;
    scroll_root.set_size({300, 200});
    auto* scroll_area =
        scroll_root.add_child(std::make_unique<TextArea>());
    scroll_area->set_bounds({0, 0, 220, 90});
    scroll_area->set_min_lines(1);
    scroll_area->set_max_lines(1000);
    scroll_area->set_base_style(mono);
    std::string lines;
    for (int i = 0; i < 40; ++i) {
      lines += "L";
      if (i < 10) lines += "0";
      lines += std::to_string(i);
      lines += "\tvalue\n";
    }
    scroll_area->set_text(lines);
    scroll_area->set_caret(0);
    scroll_area->scroll_to_line(10);
    const float offset_before = scroll_area->scroll_offset();
    CHECK(offset_before > 0.0f);
    RecordingCanvas before_scroll;
    scroll_root.take_damage();
    scroll_root.dispatch_paint(before_scroll);
    CHECK(!before_scroll.texts.empty());
    const std::string first_before = before_scroll.texts.front().text;
    scroll_area->set_tab_width(8);
    CHECK(near(scroll_area->scroll_offset(), offset_before, 0.05f));
    RecordingCanvas after_scroll;
    scroll_root.take_damage();
    scroll_root.dispatch_paint(after_scroll);
    CHECK(!after_scroll.texts.empty());
    CHECK(after_scroll.texts.front().text == first_before);
  }
  CHECK(!measurer.saw_tab);
}

void test_tab_stops_text_area_edit_composition_undo() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::HalfSize);
  ScopedMeasurer scoped(&measurer);
  ThemeColors theme = classic_modern_theme();
  Theme::Scope theme_scope(theme);
  const Color black = colors::kBlack;
  const FontSpec mono{13, false, true};

  TextAreaRig rig;
  TextArea& area = *rig.area;
  area.set_base_style(mono);
  area.set_text("a\tb");
  const float step4 = 4.0f * measure_ui_text("0", mono);
  const float step8 = 8.0f * measure_ui_text("0", mono);
  auto b_x = [&]() -> float {
    RecordingCanvas canvas;
    rig.root.take_damage();
    rig.root.dispatch_paint(canvas);
    for (const auto& call : canvas.texts)
      if (call.text == "b") return call.origin.x;
    return -1.0f;
  };
  const float initial_b = b_x();
  CHECK(initial_b > 0.0f);

  // An edit inside the text before the tab reflows the text after it.
  CHECK(area.replace({1, 1}, "1234"));
  CHECK(area.text() == "a1234\tb");
  const float edited_b = b_x();
  CHECK(edited_b > initial_b + 1.0f);
  CHECK(near(edited_b - initial_b, step8 - step4, 0.2f));

  area.undo();
  CHECK(area.text() == "a\tb");
  CHECK(near(b_x(), initial_b, 0.2f));

  // Composition before the tab shifts the following text while composing.
  area.set_text("a\tb");
  area.set_caret(1);
  area.ime_composition_begin();
  IMEComposition comp;
  comp.text = "1234";
  comp.caret = 4;
  comp.spans.push_back({0, 4, true});
  area.ime_composition_update(comp);
  CHECK(area.ime_composing());
  CHECK(area.text() == "a\tb");
  CHECK(near(b_x() - initial_b, step8 - step4, 0.2f));
  CHECK(!measurer.saw_tab);

  area.ime_composition_commit("1234");
  CHECK(area.text() == "a1234\tb");
  CHECK(near(b_x() - initial_b, step8 - step4, 0.2f));
  area.undo();
  CHECK(area.text() == "a\tb");
  CHECK(near(b_x(), initial_b, 0.2f));

  area.set_text("a\tb");
  area.set_caret(1);
  area.ime_composition_begin();
  area.ime_composition_update(comp);
  CHECK(near(b_x() - initial_b, step8 - step4, 0.2f));
  area.ime_composition_cancel();
  CHECK(area.text() == "a\tb");
  CHECK(near(b_x(), initial_b, 0.2f));
  CHECK(!measurer.saw_tab);
}

void test_tab_stops_text_area_navigation_clicks() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::Codepoint10);
  ScopedMeasurer scoped(&measurer);
  ThemeColors theme = classic_modern_theme();
  Theme::Scope theme_scope(theme);
  const FontSpec mono{13, false, true};

  TextAreaRig rig;
  TextArea& area = *rig.area;
  area.set_base_style(mono);
  area.set_text("one\ttwo");
  area.set_caret(0);
  rig.root.dispatch_key(key_down(kKeyRight));
  rig.root.dispatch_key(key_down(kKeyRight));
  rig.root.dispatch_key(key_down(kKeyRight));
  CHECK(area.caret() == 3);
  rig.root.dispatch_key(key_down(kKeyRight));
  CHECK(area.caret() == 4);
  rig.root.dispatch_key(key_down(kKeyLeft));
  CHECK(area.caret() == 3);

  // Word movement treats the tab as a separator.
  area.set_caret(0);
  rig.root.dispatch_key(key_down(kKeyRight, true, false, false));
  CHECK(area.caret() == 4);
  rig.root.dispatch_key(key_down(kKeyRight, true, false, false));
  CHECK(area.caret() == 7);
  rig.root.dispatch_key(key_down(kKeyLeft, true, false, false));
  CHECK(area.caret() == 4);
  rig.root.dispatch_key(key_down(kKeyLeft, true, false, false));
  CHECK(area.caret() == 0);

  const float line_h = ui_line_height(mono);
  const float y = 6.0f + line_h * 0.5f;
  // "one" spans 0..30, the tab 30..40 and "two" 40..70.
  const float tab_left_x = 10.0f + 33.0f;
  const float tab_right_x = 10.0f + 37.0f;

  // Left and right halves of the tab click to the gaps beside it.
  area.set_caret(0);
  rig.root.dispatch_mouse(
      mouse(MouseKind::Down, tab_left_x, y, MouseButton::Left));
  rig.root.dispatch_mouse(
      mouse(MouseKind::Up, tab_left_x, y, MouseButton::Left));
  CHECK(area.caret() == 3);
  rig.root.dispatch_mouse(
      mouse(MouseKind::Down, tab_right_x, y, MouseButton::Left));
  rig.root.dispatch_mouse(
      mouse(MouseKind::Up, tab_right_x, y, MouseButton::Left));
  CHECK(area.caret() == 4);

  // Double-click on the tab selects the word on the clicked side.
  rig.root.dispatch_mouse(mouse(MouseKind::Down, tab_left_x, y,
                                MouseButton::Left, 2));
  rig.root.dispatch_mouse(
      mouse(MouseKind::Up, tab_left_x, y, MouseButton::Left));
  CHECK(area.selection().begin == 0 && area.selection().end == 3);
  rig.clip.data.clear();
  rig.root.dispatch_key(key_down('C', false, false, true));
  CHECK(rig.clip.data == "one");
  rig.root.reset_click_count(&area);
  rig.root.dispatch_mouse(mouse(MouseKind::Down, tab_right_x, y,
                                MouseButton::Left, 2));
  rig.root.dispatch_mouse(
      mouse(MouseKind::Up, tab_right_x, y, MouseButton::Left));
  rig.root.dispatch_mouse(mouse(MouseKind::Down, tab_right_x, y,
                                MouseButton::Left, 3));
  rig.root.dispatch_mouse(
      mouse(MouseKind::Up, tab_right_x, y, MouseButton::Left));
  CHECK(area.selection().begin == 4 && area.selection().end == 7);
  rig.clip.data.clear();
  rig.root.dispatch_key(key_down('C', false, false, true));
  CHECK(rig.clip.data == "two");

  // Drag selection across the tab copies the tab.
  rig.root.dispatch_mouse(mouse(MouseKind::Down, 10.0f + 2.0f, y,
                                MouseButton::Left));
  rig.root.dispatch_mouse(mouse(MouseKind::Move, 10.0f + 68.0f, y));
  rig.root.dispatch_mouse(mouse(MouseKind::Up, 10.0f + 68.0f, y,
                                MouseButton::Left));
  CHECK(area.selection().begin == 0 && area.selection().end == 7);
  rig.clip.data.clear();
  rig.root.dispatch_key(key_down('C', false, false, true));
  CHECK(rig.clip.data == "one\ttwo");

  // Up/down keep the column across lines whose tabs line up.
  area.set_text("ab\tcd\nxy\tcd");
  area.set_caret(3);  // Before c, after the first tab.
  CHECK(near(area.ime_caret_rect().x, 10.0f + 40.0f));
  rig.root.dispatch_key(key_down(kKeyDown));
  CHECK(area.caret() == 9);  // Before c on line two, same x.
  CHECK(near(area.ime_caret_rect().x, 10.0f + 40.0f));
  rig.root.dispatch_key(key_down(kKeyUp));
  CHECK(area.caret() == 3);
  CHECK(!measurer.saw_tab);
}

void test_tab_stops_views_measure_and_draw_without_tabs() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::HalfSize);
  ScopedMeasurer scoped(&measurer);
  ThemeColors theme = classic_modern_theme();
  theme.text = colors::kBlack;
  theme.selection = Color::rgb(70, 80, 90);
  theme.text_highlight = Color::rgb(10, 20, 30);
  theme.text_highlight_current = Color::rgb(40, 50, 60);
  Theme::Scope theme_scope(theme);
  const Color black = colors::kBlack;
  const Color link_color = Color::rgb(0, 0, 220);
  const FontSpec mono{13, false, true};

  {
    RootView root;
    root.set_size({500, 250});
    auto* tv = root.add_child(std::make_unique<TextView>());
    tv->set_bounds({0, 0, 400, 200});
    tv->set_base_style(mono, black);
    tv->set_runs({
        {"see ", {mono, black, false, {}}},
        {"link\there", {mono, link_color, true, "https://tab.test"}},
        {" end", {mono, black, false, {}}},
    });
    tv->select_all();
    tv->set_highlights({{0, tv->layout_data().glyph_count()}}, 0);
    measurer.reset();
    root.take_damage();
    RecordingCanvas canvas;
    root.dispatch_paint(canvas);
    CHECK(!canvas.saw_tab);
    CHECK(!measurer.saw_tab);
    CHECK(tv->a11y_name() == "see link\there end");
    CHECK(tv->selected_text() == "see link\there end");
    CHECK(!canvas.texts.empty());
    CHECK(!canvas.lines.empty());
    const text::Fragment* tab = fragment_named(tv->layout_data(), "\t");
    CHECK(tab != nullptr && tab->link);
    float link_start = 1e9f, link_end = -1.0f;
    for (const text::Fragment& f : tv->layout_data().fragments()) {
      if (!f.link) continue;
      link_start = std::min(link_start, f.bounds.x);
      link_end = std::max(link_end, f.bounds.x + f.bounds.w);
    }
    std::vector<std::pair<float, float>> intervals;
    for (const auto& line : canvas.lines) {
      if (line.color != link_color) continue;
      const float x0 = std::min(line.a.x, line.b.x);
      const float x1 = std::max(line.a.x, line.b.x);
      CHECK(near(line.a.y, line.b.y));
      intervals.emplace_back(x0, x1);
    }
    std::sort(intervals.begin(), intervals.end());
    CHECK(!intervals.empty());
    CHECK(intervals.front().first <= link_start + 0.05f);
    CHECK(intervals.front().first >= link_start - 0.05f);
    CHECK(intervals.back().second >= link_end - 0.05f);
    for (size_t i = 1; i < intervals.size(); ++i)
      CHECK(intervals[i].first <= intervals[i - 1].second + 0.05f);
  }

  {
    RootView root;
    root.set_size({500, 250});
    auto* cv = root.add_child(std::make_unique<CodeView>());
    cv->set_bounds({0, 0, 400, 200});
    cv->set_base_style(mono, black);
    cv->set_plain_text("a\tb\nc\td");
    cv->select_all();
    measurer.reset();
    root.take_damage();
    RecordingCanvas canvas;
    root.dispatch_paint(canvas);
    CHECK(!canvas.saw_tab);
    CHECK(!measurer.saw_tab);
    CHECK(cv->a11y_name() == "a\tb\nc\td");
    CHECK(cv->selected_text() == "a\tb\nc\td");
    CHECK(!canvas.texts.empty());
  }

  {
    TextAreaRig rig;
    TextArea& area = *rig.area;
    area.set_base_style(mono);
    area.set_text("alpha\tbeta\n\tindent\ttab");
    area.set_caret(0);
    area.set_caret(10, true);
    area.set_highlights({{0, 20}});
    measurer.reset();
    rig.root.take_damage();
    RecordingCanvas canvas;
    rig.root.dispatch_paint(canvas);
    CHECK(!canvas.saw_tab);
    CHECK(!measurer.saw_tab);
    CHECK(area.a11y_value() == "alpha\tbeta\n\tindent\ttab");
    bool saw_highlight = false, saw_selection = false;
    for (const auto& fill : canvas.fills) {
      if (fill.color == theme.text_highlight) saw_highlight = true;
      if (fill.color == theme.selection) saw_selection = true;
    }
    CHECK(saw_highlight && saw_selection);

    area.set_caret(5);  // Before the first tab.
    area.ime_composition_begin();
    IMEComposition comp;
    comp.text = "X\tY";
    comp.caret = 2;
    comp.spans.push_back({0, 3, true});
    area.ime_composition_update(comp);
    measurer.reset();
    rig.root.take_damage();
    RecordingCanvas composing;
    rig.root.dispatch_paint(composing);
    CHECK(!composing.saw_tab);
    CHECK(!measurer.saw_tab);
    CHECK(area.text() == "alpha\tbeta\n\tindent\ttab");
    CHECK(area.ime_composing());
    area.ime_composition_cancel();
    CHECK(area.text() == "alpha\tbeta\n\tindent\ttab");
  }
  CHECK(!measurer.saw_tab);
}

void test_tab_stops_no_tab_regression() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::HalfSize);
  ScopedMeasurer scoped(&measurer);
  ThemeColors theme = classic_modern_theme();
  theme.text = colors::kBlack;
  theme.selection = Color::rgb(70, 80, 90);
  theme.text_highlight = Color::rgb(10, 20, 30);
  Theme::Scope theme_scope(theme);
  const Color black = colors::kBlack;
  const FontSpec font{13};

  // Layout: two measurements ("alpha " and "beta"), one merged fragment,
  // and one draw call with the original fragment text and position.
  text::Layout layout;
  layout.set_base_style(font, black);
  layout.set_runs({{"alpha beta", {font, black, false, {}}}});
  measurer.reset();
  layout.layout(1000);
  CHECK(measurer.calls == 2);
  CHECK(measurer.bytes == 10);
  CHECK(layout.fragments().size() == 1);
  if (layout.fragments().size() == 1) {
    const text::Fragment& f = layout.fragments()[0];
    CHECK(f.text == "alpha beta");
    CHECK(near(f.bounds.x, 0));
    CHECK(near(f.bounds.w, 65));
    CHECK(f.glyph_count == 10);
    CHECK(near(f.bounds.h, ui_line_height(font)));
  }
  CHECK(layout.lines().size() == 1);
  CHECK(layout.lines()[0].glyph_count == 10);
  RecordingCanvas drawing;
  layout.draw(drawing, {3, 4});
  CHECK(drawing.texts.size() == 1);
  if (drawing.texts.size() == 1) {
    CHECK(drawing.texts[0].text == "alpha beta");
    CHECK(near(drawing.texts[0].origin.x, 3));
    const float baseline = 4 + ui_line_height(font) * 0.8f;
    CHECK(near(drawing.texts[0].origin.y, baseline));
    CHECK(drawing.texts[0].color == black);
  }
  CHECK(drawing.lines.empty());
  CHECK(!measurer.saw_tab);

  // TextView: a no-tab paint still measures only the clusters touched by
  // the highlight and selection, and draws one text fragment.
  {
    RootView root;
    root.set_size({400, 200});
    auto* tv = root.add_child(std::make_unique<TextView>());
    tv->set_bounds({0, 0, 400, 200});
    tv->set_base_style(font, black);
    tv->set_plain_text("alpha beta");
    tv->set_selection(2, 5);
    tv->set_highlights({{0, 3}});
    measurer.reset();
    root.take_damage();
    RecordingCanvas canvas;
    root.dispatch_paint(canvas);
    // 2 layout + 3 highlight + 5 selection clusters.
    CHECK(measurer.calls == 10);
    CHECK(canvas.texts.size() == 1 &&
          canvas.texts[0].text == "alpha beta");
    CHECK(canvas.fills.size() == 2);
    CHECK(tv->highlight_cluster_measures() == 3);
  }

  // TextArea: layout and paint with a selection and highlight keep the
  // no-tab measurement count and draw one merged text fragment.
  {
    TextAreaRig rig;
    TextArea& area = *rig.area;
    area.set_base_style(font);
    area.set_text("alpha beta");
    area.set_caret(0);
    area.set_caret(3, true);
    area.set_highlights({{0, 3}});
    measurer.reset();
    rig.root.take_damage();
    RecordingCanvas canvas;
    rig.root.dispatch_paint(canvas);
    CHECK(measurer.calls == 5);  // 3 highlight, 1 selection prefix, caret.
    CHECK(canvas.texts.size() == 1 &&
          canvas.texts[0].text == "alpha beta");
    int highlights = 0, selections = 0;
    for (const auto& fill : canvas.fills) {
      if (fill.color == theme.text_highlight) ++highlights;
      if (fill.color == theme.selection) ++selections;
    }
    CHECK(highlights == 1 && selections == 1);
    CHECK(area.highlight_cluster_measures() == 3);
  }

  // CodeView: one text fragment is drawn and the gutter/selection did not
  // start measuring tabs or extra clusters.
  {
    RootView root;
    root.set_size({400, 200});
    auto* cv = root.add_child(std::make_unique<CodeView>());
    cv->set_bounds({0, 0, 400, 200});
    cv->set_line_numbers(false);
    cv->set_base_style(font, black);
    cv->set_plain_text("alpha beta");
    cv->select_all();
    measurer.reset();
    root.take_damage();
    RecordingCanvas canvas;
    root.dispatch_paint(canvas);
    CHECK(canvas.texts.size() == 1 &&
          canvas.texts[0].text == "alpha beta");
    CHECK(measurer.calls == 12);  // 2 layout + 10 selected clusters.
    CHECK(!measurer.saw_tab);
  }
}

}  // namespace

int main() {
  test_tab_stops_layout_rule();
  test_tab_stops_layout_rule_real_fonts();
  test_tab_stops_widths_and_copy();
  test_tab_stops_exact_stop_and_tolerance();
  test_tab_stops_consecutive_and_boundaries();
  test_tab_stops_wrapping();
  test_tab_stops_mixed_fonts_and_fragments();
  test_tab_stops_caret_selection_highlights();
  test_tab_stops_label();
  test_tab_stops_text_view_and_code_view();
  test_tab_stops_text_area_state();
  test_tab_stops_text_area_edit_composition_undo();
  test_tab_stops_text_area_navigation_clicks();
  test_tab_stops_views_measure_and_draw_without_tabs();
  test_tab_stops_no_tab_regression();
  if (g_failures == 0) {
    std::printf("PASS: tab_stops_test\n");
    return 0;
  }
  std::printf("FAIL: %d failure(s)\n", g_failures);
  return 1;
}
