// Backgrounds on text runs: per-run fills, full-line code block fills,
// joining, ordering, translucency, fractional raster edges and no change
// when no run has a background.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../src/raster/blend2d_canvas.h"
#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/measure.h"
#include "kumikokit/text_layout.h"
#include "kumikokit/theme.h"
#include "kumikokit/ui/codeview.h"
#include "kumikokit/ui/root_view.h"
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

bool near(float a, float b, float tolerance = 0.05f) {
  return std::fabs(a - b) <= tolerance;
}

class RecordingMeasurer final : public TextMeasurer {
 public:
  enum class Mode { HalfSize, Codepoint10 };

  explicit RecordingMeasurer(Mode mode) : mode_(mode) {}

  float measure(std::string_view utf8, const FontSpec& font) override {
    ++calls;
    bytes += utf8.size();
    strings.emplace_back(utf8);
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
  }

  std::map<std::string, float> fixed_widths;
  size_t calls = 0;
  size_t bytes = 0;
  std::vector<std::string> strings;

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

class RecordingCanvas final : public Canvas {
 public:
  enum class Kind { Fill, Stroke, Text };
  struct Event {
    Kind kind;
    Rect rect;
    Point a;
    Point b;
    Color color;
    float width = 1.0f;
    std::string text;
  };

  std::vector<Event> events;

  void fill_rect(const Rect& r, Color c) override {
    events.push_back({Kind::Fill, r, {}, {}, c, 1.0f, {}});
  }
  void stroke_rect(const Rect&, Color, float) override {}
  void fill_rounded_rect(const Rect& r, float, Color c) override {
    events.push_back({Kind::Fill, r, {}, {}, c, 1.0f, {}});
  }
  void stroke_line(Point a, Point b, Color c, float width) override {
    events.push_back({Kind::Stroke, {}, a, b, c, width, {}});
  }
  void draw_text(std::string_view s, Point origin, const FontSpec&,
                 Color c) override {
    events.push_back({Kind::Text, {}, origin, {}, c, 1.0f, std::string(s)});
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

  std::vector<Event> fills() const {
    std::vector<Event> out;
    for (const Event& e : events)
      if (e.kind == Kind::Fill) out.push_back(e);
    return out;
  }
  std::vector<Event> fills(Color color) const {
    std::vector<Event> out;
    for (const Event& e : events)
      if (e.kind == Kind::Fill && e.color == color) out.push_back(e);
    return out;
  }
  std::vector<Event> texts() const {
    std::vector<Event> out;
    for (const Event& e : events)
      if (e.kind == Kind::Text) out.push_back(e);
    return out;
  }
  std::vector<Event> strokes() const {
    std::vector<Event> out;
    for (const Event& e : events)
      if (e.kind == Kind::Stroke) out.push_back(e);
    return out;
  }
};

text::Style make_style(FontSpec font, Color color, Color background,
                       bool full_line = false) {
  text::Style style;
  style.font = font;
  style.color = color;
  style.background = background;
  style.background_full_line = full_line;
  return style;
}

std::string line_text(const text::Layout& layout, size_t index) {
  const text::Line& line = layout.lines()[index];
  return layout.text_range(line.glyph_start,
                           line.glyph_start + line.glyph_count);
}

uint32_t packed(Color c) {
  return (static_cast<uint32_t>(c.a) << 24) |
         (static_cast<uint32_t>(c.r) << 16) |
         (static_cast<uint32_t>(c.g) << 8) | c.b;
}

uint32_t bl_pixel(const BLImageData& data, int x, int y) {
  const auto* row = static_cast<const uint8_t*>(data.pixel_data) +
                    static_cast<ptrdiff_t>(y) * data.stride;
  return reinterpret_cast<const uint32_t*>(row)[x];
}

void test_run_backgrounds_basic() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::Codepoint10);
  ScopedMeasurer scoped(&measurer);
  const Color black = colors::kBlack;
  const Color link_color = Color::rgb(0, 0, 220);
  const Color bgA = Color::rgb(200, 220, 240);
  const Color bgB = Color::rgb(240, 210, 190);
  const FontSpec font{13, false, true};
  const FontSpec big{20, false, true};
  text::Style plain{font, black, false, {}};

  // One run.
  text::Layout layout;
  layout.set_runs({{"one", make_style(font, black, bgA)}});
  layout.layout(200);
  RecordingCanvas one;
  layout.draw_backgrounds(one, {0, 0});
  CHECK(one.events.size() == 1);
  if (one.events.size() == 1) {
    const auto& e = one.events[0];
    CHECK(e.kind == RecordingCanvas::Kind::Fill);
    CHECK(e.color == bgA);
    CHECK(near(e.rect.x, 0) && near(e.rect.w, 30));
    CHECK(near(e.rect.y, 0) && near(e.rect.h, ui_line_height(font)));
  }
  RecordingCanvas only_text;
  layout.draw(only_text, {0, 0});
  CHECK(only_text.fills().empty());
  CHECK(only_text.texts().size() == 1);

  // A wrapped run fills each visual line segment it occupies.
  layout.set_runs({{"aaaa bbbb", make_style(font, black, bgA)}});
  layout.layout(50);
  CHECK(layout.lines().size() == 2);
  RecordingCanvas wrapped_run;
  layout.draw_backgrounds(wrapped_run, {0, 0});
  CHECK(wrapped_run.fills().size() == 2);
  if (wrapped_run.fills().size() == 2 && layout.lines().size() == 2) {
    const auto fills = wrapped_run.fills();
    CHECK(fills[0].color == bgA);
    CHECK(near(fills[0].rect.x, 0) && near(fills[0].rect.w, 50));
    CHECK(near(fills[0].rect.y, layout.lines()[0].y));
    CHECK(near(fills[0].rect.h, layout.lines()[0].height));
    CHECK(fills[1].color == bgA);
    CHECK(near(fills[1].rect.x, 0) && near(fills[1].rect.w, 40));
    CHECK(near(fills[1].rect.y, layout.lines()[1].y));
    CHECK(near(fills[1].rect.h, layout.lines()[1].height));
  }

  // A run in the middle of a line.
  layout.set_runs({
      {"a", plain},
      {"b", make_style(font, black, bgA)},
      {"c", plain},
  });
  layout.layout(200);
  RecordingCanvas middle;
  layout.draw_backgrounds(middle, {0, 0});
  CHECK(middle.fills().size() == 1);
  if (middle.fills().size() == 1) {
    const auto fills = middle.fills();
    CHECK(fills[0].color == bgA);
    CHECK(near(fills[0].rect.x, 10) && near(fills[0].rect.w, 10));
  }

  // Neighboring runs with the same background join even when their styles
  // differ, and the fill covers the full line height.
  layout.set_runs({
      {"ab", make_style(font, black, bgA)},
      {"cd", make_style(big, Color::rgb(20, 30, 40), bgA)},
  });
  layout.layout(200);
  CHECK(layout.fragments().size() == 2);
  for (const text::Fragment& f : layout.fragments()) {
    CHECK(f.background.has_value() && *f.background == bgA);
  }
  RecordingCanvas joined;
  layout.draw_backgrounds(joined, {0, 0});
  CHECK(joined.fills().size() == 1);
  if (joined.fills().size() == 1) {
    const auto fills = joined.fills();
    CHECK(fills[0].color == bgA);
    CHECK(near(fills[0].rect.x, 0) && near(fills[0].rect.w, 40));
    CHECK(near(fills[0].rect.h, ui_line_height(big)));
  }

  // Neighboring runs with different backgrounds meet without a gap.
  layout.set_runs({
      {"ab", make_style(big, black, bgA)},
      {"cd", make_style(font, black, bgB)},
  });
  layout.layout(200);
  CHECK(layout.fragments().size() == 2);
  RecordingCanvas adjacent;
  layout.draw_backgrounds(adjacent, {0, 0});
  CHECK(adjacent.fills().size() == 2);
  if (adjacent.fills().size() == 2) {
    const auto fills = adjacent.fills();
    const auto& a = fills[0];
    const auto& b = fills[1];
    CHECK(a.color == bgA && b.color == bgB);
    CHECK(near(a.rect.x, 0) && near(a.rect.w, 20));
    CHECK(near(b.rect.x, 20) && near(b.rect.w, 20));
    CHECK(near(a.rect.right(), b.rect.x));
    CHECK(near(a.rect.h, ui_line_height(big)));
    CHECK(near(b.rect.h, ui_line_height(big)));
  }

  // A tab inside a background is part of its rectangle.
  layout.set_runs({{"a\tb", make_style(font, black, bgA)}});
  layout.layout(200);
  CHECK(layout.fragments().size() == 3);
  const text::Fragment* tab = nullptr;
  for (const text::Fragment& f : layout.fragments())
    if (text::is_tab_fragment(f)) tab = &f;
  CHECK(tab && tab->background.has_value() && *tab->background == bgA);
  RecordingCanvas tab_inside;
  layout.draw_backgrounds(tab_inside, {0, 0});
  CHECK(tab_inside.fills().size() == 1);
  if (tab_inside.fills().size() == 1) {
    CHECK(tab_inside.fills()[0].color == bgA);
    CHECK(near(tab_inside.fills()[0].rect.x, 0));
    CHECK(near(tab_inside.fills()[0].rect.w, 50));
  }

  // A tab at the edge of a background joins with the next background.
  layout.set_runs({
      {"a\t", make_style(font, black, bgA)},
      {"b", make_style(font, black, bgB)},
  });
  layout.layout(200);
  RecordingCanvas tab_edge;
  layout.draw_backgrounds(tab_edge, {0, 0});
  CHECK(tab_edge.fills().size() == 2);
  if (tab_edge.fills().size() == 2) {
    CHECK(near(tab_edge.fills()[0].rect.x, 0));
    CHECK(near(tab_edge.fills()[0].rect.w, 40));
    CHECK(near(tab_edge.fills()[1].rect.x, 40));
    CHECK(near(tab_edge.fills()[1].rect.w, 10));
    CHECK(near(tab_edge.fills()[0].rect.right(),
               tab_edge.fills()[1].rect.x));
  }

  // A link keeps its underline and text color over the background.
  text::Style link = make_style(font, link_color, bgA);
  link.link = true;
  link.href = "https://link.test";
  layout.set_runs({{"link", link}});
  layout.layout(200);
  RecordingCanvas linked;
  layout.draw_backgrounds(linked, {0, 0});
  layout.draw(linked, {0, 0});
  CHECK(linked.events.size() == 3);
  if (linked.events.size() == 3) {
    const auto& fill = linked.events[0];
    const auto& text = linked.events[1];
    const auto& stroke = linked.events[2];
    CHECK(fill.kind == RecordingCanvas::Kind::Fill && fill.color == bgA);
    CHECK(text.kind == RecordingCanvas::Kind::Text && text.text == "link");
    CHECK(text.color == link_color);
    CHECK(stroke.kind == RecordingCanvas::Kind::Stroke);
    CHECK(stroke.color == link_color);
    CHECK(near(stroke.a.x, 0) && near(stroke.b.x, 40));
    CHECK(near(stroke.a.y, stroke.b.y));
    CHECK(stroke.a.y > text.a.y);
  }

  // Existing brace initializers keep working, and background_full_line
  // has no effect without a background.
  text::Style legacy{font, black, false, {}};
  CHECK(!legacy.background.has_value());
  CHECK(!legacy.background_full_line);
  text::Style ignored{font, black, false, {}};
  ignored.background_full_line = true;
  layout.set_runs({{"ab", ignored}});
  layout.layout(200);
  CHECK(layout.fragments().size() == 1);
  if (layout.fragments().size() == 1) {
    CHECK(!layout.fragments()[0].background.has_value());
    CHECK(!layout.fragments()[0].background_full_line);
  }
  RecordingCanvas unused;
  layout.draw_backgrounds(unused, {0, 0});
  CHECK(unused.events.empty());
}

void test_run_background_full_line() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::Codepoint10);
  ScopedMeasurer scoped(&measurer);
  const Color black = colors::kBlack;
  const Color bgA = Color::rgb(210, 225, 200);
  const Color bgB = Color::rgb(225, 205, 210);
  const FontSpec font{13, false, true};
  const FontSpec big{24, false, true};
  text::Style plain{font, black, false, {}};
  const text::Style fullA = make_style(font, black, bgA, true);
  const text::Style fullB = make_style(font, black, bgB, true);

  // Several lines, an empty line inside, a trailing newline, and plain
  // text before and after the block.
  text::Layout layout;
  layout.set_runs({
      {"top\n", plain},
      {"line1\nline2\n\nline4\n", fullA},
      {"bottom", plain},
  });
  layout.layout(100);
  CHECK(layout.lines().size() == 6);
  if (layout.lines().size() == 6) {
    CHECK(line_text(layout, 0) == "top\n");
    CHECK(line_text(layout, 1) == "line1\n");
    CHECK(line_text(layout, 2) == "line2\n");
    CHECK(line_text(layout, 3) == "\n");
    CHECK(line_text(layout, 4) == "line4\n");
    CHECK(line_text(layout, 5) == "bottom");
  }
  RecordingCanvas block;
  layout.draw_backgrounds(block, {0, 0});
  CHECK(block.fills().size() == 4);
  if (block.fills().size() == 4 && layout.lines().size() == 6) {
    const auto fills = block.fills();
    for (size_t i = 0; i < 4; ++i) {
      const auto& fill = fills[i];
      const text::Line& line = layout.lines()[i + 1];
      CHECK(fill.color == bgA);
      CHECK(near(fill.rect.x, 0) && near(fill.rect.w, 100));
      CHECK(near(fill.rect.y, line.y) && near(fill.rect.h, line.height));
    }
  }

  // A full-line run on a line with plain text before and after fills the
  // whole line from the left edge to the layout width.
  layout.set_runs({
      {"pre ", plain},
      {"mid", fullA},
      {" post", plain},
  });
  layout.layout(100);
  RecordingCanvas same_line;
  layout.draw_backgrounds(same_line, {0, 0});
  CHECK(same_line.fills().size() == 1);
  if (same_line.fills().size() == 1) {
    CHECK(same_line.fills()[0].color == bgA);
    CHECK(near(same_line.fills()[0].rect.x, 0));
    CHECK(near(same_line.fills()[0].rect.w, 100));
    CHECK(near(same_line.fills()[0].rect.h, ui_line_height(font)));
  }

  // A run ending in a newline does not fill the line that follows it.
  layout.set_runs({
      {"block\n", fullA},
      {"after", plain},
  });
  layout.layout(100);
  RecordingCanvas trailing;
  layout.draw_backgrounds(trailing, {0, 0});
  CHECK(layout.lines().size() == 2);
  CHECK(trailing.fills().size() == 1);
  if (trailing.fills().size() == 1 && layout.lines().size() == 2) {
    CHECK(trailing.fills()[0].color == bgA);
    CHECK(near(trailing.fills()[0].rect.y, layout.lines()[0].y));
    CHECK(trailing.fills()[0].rect.y < layout.lines()[1].y);
  }
  layout.set_runs({{"block\n", fullA}});
  layout.layout(100);
  CHECK(layout.lines().size() == 1);
  RecordingCanvas only_block;
  layout.draw_backgrounds(only_block, {0, 0});
  CHECK(only_block.fills().size() == 1);

  // An empty line inside a full-line run, including a newline-only run,
  // is filled.
  layout.set_runs({{"\n", fullA}});
  layout.layout(100);
  CHECK(layout.lines().size() == 1);
  RecordingCanvas empty_line;
  layout.draw_backgrounds(empty_line, {0, 0});
  CHECK(empty_line.fills().size() == 1);
  if (empty_line.fills().size() == 1) {
    CHECK(empty_line.fills()[0].color == bgA);
    CHECK(near(empty_line.fills()[0].rect.x, 0));
    CHECK(near(empty_line.fills()[0].rect.w, 100));
    CHECK(near(empty_line.fills()[0].rect.h, ui_line_height(font)));
  }

  // A wrapped full-line run fills every visual line it lands on, including
  // a hard-broken long token.
  layout.set_runs({{"aaaa bbbb", fullA}});
  layout.layout(50);
  CHECK(layout.lines().size() == 2);
  RecordingCanvas wrapped;
  layout.draw_backgrounds(wrapped, {0, 0});
  CHECK(wrapped.fills().size() == 2);
  if (wrapped.fills().size() == 2 && layout.lines().size() == 2) {
    for (size_t i = 0; i < 2; ++i) {
      CHECK(wrapped.fills()[i].color == bgA);
      CHECK(near(wrapped.fills()[i].rect.x, 0));
      CHECK(near(wrapped.fills()[i].rect.w, 50));
      CHECK(near(wrapped.fills()[i].rect.y, layout.lines()[i].y));
      CHECK(near(wrapped.fills()[i].rect.h, layout.lines()[i].height));
    }
    CHECK(near(wrapped.fills()[0].rect.bottom(),
               wrapped.fills()[1].rect.y));
  }
  layout.set_runs({{"aaaaaaaaaa", fullA}});
  layout.layout(50);
  CHECK(layout.lines().size() == 2);
  RecordingCanvas hard_wrapped;
  layout.draw_backgrounds(hard_wrapped, {0, 0});
  CHECK(hard_wrapped.fills().size() == 2);
  for (const auto& fill : hard_wrapped.fills()) {
    CHECK(fill.color == bgA);
    CHECK(near(fill.rect.x, 0) && near(fill.rect.w, 50));
  }

  // Two full-line runs on one line: the first one decides the line color.
  layout.set_runs({
      {"pre ", plain},
      {"aa", fullA},
      {"bb", fullB},
  });
  layout.layout(100);
  RecordingCanvas two_runs;
  layout.draw_backgrounds(two_runs, {0, 0});
  CHECK(two_runs.fills().size() == 1);
  if (two_runs.fills().size() == 1) {
    CHECK(two_runs.fills()[0].color == bgA);
    CHECK(near(two_runs.fills()[0].rect.x, 0));
    CHECK(near(two_runs.fills()[0].rect.w, 100));
  }

  // The full line fill covers the full visual line height with mixed
  // font sizes while still using the first full-line run's color.
  layout.set_runs({
      {"a", fullA},
      {"b", make_style(big, black, bgB, true)},
  });
  layout.layout(100);
  RecordingCanvas mixed_heights;
  layout.draw_backgrounds(mixed_heights, {0, 0});
  CHECK(mixed_heights.fills().size() == 1);
  if (mixed_heights.fills().size() == 1) {
    CHECK(mixed_heights.fills()[0].color == bgA);
    CHECK(near(mixed_heights.fills()[0].rect.h, ui_line_height(big)));
  }

  // A new layout width changes the full line fill width.
  layout.set_runs({{"aa", fullA}});
  layout.layout(100);
  RecordingCanvas wide;
  layout.draw_backgrounds(wide, {0, 0});
  CHECK(wide.fills().size() == 1 && near(wide.fills()[0].rect.w, 100));
  layout.layout(64);
  RecordingCanvas narrow;
  layout.draw_backgrounds(narrow, {0, 0});
  CHECK(narrow.fills().size() == 1 && near(narrow.fills()[0].rect.w, 64));
}

void test_run_background_translucent_once() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::Codepoint10);
  ScopedMeasurer scoped(&measurer);
  const Color black = colors::kBlack;
  const Color translucent = Color::rgba(12, 34, 56, 100);
  const FontSpec font{13, false, true};
  const text::Style fullT = make_style(font, black, translucent, true);
  const text::Style normalT = make_style(font, black, translucent, false);

  // A translucent full-line background is filled once per visual line, not
  // once for the full line and again for the fragment.
  text::Layout layout;
  layout.set_runs({{"a\nb", fullT}});
  layout.layout(100);
  CHECK(layout.lines().size() == 2);
  RecordingCanvas once;
  layout.draw_backgrounds(once, {0, 0});
  CHECK(once.fills().size() == 2);
  for (const auto& fill : once.fills()) {
    CHECK(fill.color == translucent);
    CHECK(near(fill.rect.x, 0) && near(fill.rect.w, 100));
  }

  // A same-color normal run on the full-line fill is already covered.
  layout.set_runs({
      {"a", fullT},
      {"b", normalT},
  });
  layout.layout(100);
  RecordingCanvas covered;
  layout.draw_backgrounds(covered, {0, 0});
  CHECK(covered.fills().size() == 1);
  if (covered.fills().size() == 1) {
    CHECK(covered.fills()[0].color == translucent);
    CHECK(near(covered.fills()[0].rect.x, 0));
    CHECK(near(covered.fills()[0].rect.w, 100));
  }

  // Neighboring same translucent fragments are one fill.
  layout.set_runs({
      {"ab", normalT},
      {"cd", make_style(FontSpec{17, false, true}, Color::rgb(9, 9, 9),
                        translucent)},
  });
  layout.layout(100);
  RecordingCanvas joined;
  layout.draw_backgrounds(joined, {0, 0});
  CHECK(joined.fills().size() == 1);
  if (joined.fills().size() == 1) {
    CHECK(joined.fills()[0].color == translucent);
    CHECK(near(joined.fills()[0].rect.x, 0));
    CHECK(near(joined.fills()[0].rect.w, 40));
  }
}

void test_run_background_order_views() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::Codepoint10);
  ScopedMeasurer scoped(&measurer);
  const Color black = colors::kBlack;
  const Color bgA = Color::rgb(210, 225, 200);
  const FontSpec mono{13, false, true};
  ThemeColors theme = classic_modern_theme();
  theme.text = black;
  theme.field_bg = Color::rgb(250, 250, 250);
  theme.text_highlight = Color::rgb(1, 200, 2);
  theme.selection = Color::rgb(3, 4, 200);
  Theme::Scope scope(theme);

  // TextView: background, highlights, selection, then text.
  {
    RootView root;
    root.set_size({300, 120});
    auto* tv = root.add_child(std::make_unique<TextView>());
    tv->set_bounds({0, 0, 300, 120});
    tv->set_base_style(mono, black);
    tv->set_runs({{"hello", make_style(mono, black, bgA)}});
    tv->set_highlights({{0, 5}});
    tv->set_selection(0, 5);
    RecordingCanvas canvas;
    root.take_damage();
    root.dispatch_paint(canvas);
    int bg_index = -1, highlight_index = -1, selection_index = -1;
    int text_index = -1;
    for (size_t i = 0; i < canvas.events.size(); ++i) {
      const auto& e = canvas.events[i];
      if (e.kind == RecordingCanvas::Kind::Fill && e.color == bgA)
        bg_index = static_cast<int>(i);
      if (e.kind == RecordingCanvas::Kind::Fill &&
          e.color == theme.text_highlight)
        highlight_index = static_cast<int>(i);
      if (e.kind == RecordingCanvas::Kind::Fill &&
          e.color == theme.selection)
        selection_index = static_cast<int>(i);
      if (e.kind == RecordingCanvas::Kind::Text && e.text == "hello")
        text_index = static_cast<int>(i);
    }
    CHECK(bg_index >= 0);
    CHECK(highlight_index > bg_index);
    CHECK(selection_index > highlight_index);
    CHECK(text_index > selection_index);
  }

  // CodeView: full-line background starts at the code edge, stays out of
  // the gutter and separator, and draws before selection and text.
  {
    RootView root;
    root.set_size({300, 120});
    auto* cv = root.add_child(std::make_unique<CodeView>());
    cv->set_bounds({0, 0, 300, 120});
    cv->set_base_style(mono, black);
    cv->set_line_numbers(true);
    cv->set_padding(12.0f);
    cv->set_runs({{"code", make_style(mono, black, bgA, true)}});
    cv->select_all();
    RecordingCanvas canvas;
    root.take_damage();
    root.dispatch_paint(canvas);

    const float gutter_right =
        12.0f + measure_ui_text("0", FontSpec{12, false, true});
    const float separator = gutter_right + 10.0f;
    const float code_x = separator + 12.0f;
    const float code_width = 300.0f - code_x - 12.0f;

    int bg_index = -1, selection_index = -1, text_index = -1;
    for (size_t i = 0; i < canvas.events.size(); ++i) {
      const auto& e = canvas.events[i];
      if (e.kind == RecordingCanvas::Kind::Fill && e.color == bgA) {
        bg_index = static_cast<int>(i);
        CHECK(near(e.rect.x, code_x));
        CHECK(near(e.rect.w, code_width));
        CHECK(near(e.rect.y, 12.0f));
        CHECK(e.rect.x > separator);
      }
      if (e.kind == RecordingCanvas::Kind::Fill &&
          e.color == theme.selection)
        selection_index = static_cast<int>(i);
      if (e.kind == RecordingCanvas::Kind::Text && e.text == "code")
        text_index = static_cast<int>(i);
    }
    CHECK(bg_index >= 0);
    CHECK(selection_index > bg_index);
    CHECK(text_index > selection_index);
  }
}

void test_run_background_fractional_scale() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::Codepoint10);
  ScopedMeasurer scoped(&measurer);
  const Color black = colors::kBlack;
  const Color white = colors::kWhite;
  const Color bgA = Color::rgb(200, 40, 40);
  const Color bgB = Color::rgb(40, 80, 200);
  const Color translucent = Color::rgba(200, 40, 40, 128);
  const FontSpec font{13, false, true};
  const float line_height = ui_line_height(font);
  const float old_scale = ui_scale();

  for (float scale : {1.25f, 1.5f}) {
    const int pw = static_cast<int>(std::lround(160.0f * scale));
    const int ph = static_cast<int>(std::lround(80.0f * scale));
    Blend2DCanvas canvas;
    CHECK(canvas.attach(pw, ph, scale));
    const Point origin{10.25f, 5.5f};

    // Joined same-background fragments and adjacent different backgrounds
    // at fractional positions.
    text::Layout layout;
    layout.set_runs({
        {"aa", make_style(font, black, bgA)},
        {"bb", make_style(FontSpec{13, false, true}, Color::rgb(9, 9, 9),
                          bgA)},
        {"cc", make_style(font, black, bgB)},
        {"dd", make_style(font, black, bgA)},
    });
    layout.layout(120);
    canvas.begin_frame();
    canvas.fill_rect({0, 0, 160, 80}, white);
    layout.draw_backgrounds(canvas, origin);
    canvas.end_frame();
    BLImageData data;
    bl_image_get_data(&canvas.image(), &data);
    const int x0 = static_cast<int>(std::lround(scale * origin.x));
    const int x_a1 =
        static_cast<int>(std::lround(scale * (origin.x + 40.0f)));
    const int x_b =
        static_cast<int>(std::lround(scale * (origin.x + 60.0f)));
    const int x_end =
        static_cast<int>(std::lround(scale * (origin.x + 80.0f)));
    const int y0 = static_cast<int>(std::lround(scale * origin.y));
    const int y1 = static_cast<int>(
        std::lround(scale * (origin.y + line_height)));
    const int sample_y = (y0 + y1) / 2;
    for (int x = 0; x < pw; ++x) {
      const uint32_t want =
          x < x0 ? packed(white)
                 : x < x_a1
                       ? packed(bgA)
                       : x < x_b ? packed(bgB)
                                 : x < x_end ? packed(bgA)
                                             : packed(white);
      CHECK(bl_pixel(data, x, sample_y) == want);
      if (x >= x0 && x < x_end)
        CHECK(bl_pixel(data, x, sample_y) != packed(white));
    }
    CHECK(bl_pixel(data, (x0 + x_end) / 2, y0 - 1) == packed(white));
    CHECK(bl_pixel(data, (x0 + x_end) / 2, y1) == packed(white));

    // Full-line block lines join without a vertical seam.
    text::Layout block;
    block.set_runs({{"one\ntwo",
                     make_style(font, black, bgA, true)}});
    block.layout(100);
    canvas.begin_frame();
    canvas.fill_rect({0, 0, 160, 80}, white);
    block.draw_backgrounds(canvas, origin);
    canvas.end_frame();
    bl_image_get_data(&canvas.image(), &data);
    const int block_y0 = y0;
    const int block_ymid = static_cast<int>(
        std::lround(scale * (origin.y + line_height)));
    const int block_y1 = static_cast<int>(
        std::lround(scale * (origin.y + 2.0f * line_height)));
    const int block_x0 = x0;
    const int block_x1 =
        static_cast<int>(std::lround(scale * (origin.x + 100.0f)));
    const int column = (block_x0 + block_x1) / 2;
    for (int y = 0; y < ph; ++y) {
      const uint32_t want =
          y >= block_y0 && y < block_y1 ? packed(bgA) : packed(white);
      CHECK(bl_pixel(data, column, y) == want);
    }
    CHECK(bl_pixel(data, column, block_ymid - 1) == packed(bgA));
    CHECK(bl_pixel(data, column, block_ymid) == packed(bgA));

    // A translucent full-line background is painted once per area: its
    // pixel matches one fill, not two.
    text::Layout translucent_layout;
    translucent_layout.set_runs(
        {{"a", make_style(font, black, translucent, true)}});
    translucent_layout.layout(100);
    canvas.begin_frame();
    canvas.fill_rect({0, 0, 160, 80}, white);
    translucent_layout.draw_backgrounds(canvas, origin);
    canvas.end_frame();
    bl_image_get_data(&canvas.image(), &data);
    const int sample_x = (block_x0 + block_x1) / 2;
    const int sample_y2 = (y0 + y1) / 2;
    const uint32_t once = bl_pixel(data, sample_x, sample_y2);
    const Rect translucent_rect{origin.x, origin.y, 100.0f, line_height};

    canvas.begin_frame();
    canvas.fill_rect({0, 0, 160, 80}, white);
    canvas.fill_rect(translucent_rect, translucent);
    canvas.end_frame();
    bl_image_get_data(&canvas.image(), &data);
    const uint32_t single_fill = bl_pixel(data, sample_x, sample_y2);

    canvas.begin_frame();
    canvas.fill_rect({0, 0, 160, 80}, white);
    canvas.fill_rect(translucent_rect, translucent);
    canvas.fill_rect(translucent_rect, translucent);
    canvas.end_frame();
    bl_image_get_data(&canvas.image(), &data);
    const uint32_t double_fill = bl_pixel(data, sample_x, sample_y2);

    CHECK(once == single_fill);
    CHECK(once != double_fill);
  }
  set_ui_scale(old_scale);
}

void test_run_background_copy_move_tab_width() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::Codepoint10);
  ScopedMeasurer scoped(&measurer);
  const Color black = colors::kBlack;
  const Color bgA = Color::rgb(190, 220, 190);
  const Color bgB = Color::rgb(220, 190, 210);
  const FontSpec font{13, false, true};

  text::Layout layout;
  layout.set_runs({{"a\tb", make_style(font, black, bgA)}});
  layout.layout(100);
  const auto check_tab_layout = [&](const text::Layout& l,
                                    float expected_width) {
    CHECK(l.fragments().size() == 3);
    for (const text::Fragment& f : l.fragments()) {
      CHECK(f.background.has_value() && *f.background == bgA);
      CHECK(!f.background_full_line);
    }
    RecordingCanvas canvas;
    l.draw_backgrounds(canvas, {0, 0});
    CHECK(canvas.fills().size() == 1);
    if (canvas.fills().size() == 1) {
      CHECK(canvas.fills()[0].color == bgA);
      CHECK(near(canvas.fills()[0].rect.x, 0));
      CHECK(near(canvas.fills()[0].rect.w, expected_width));
      CHECK(near(canvas.fills()[0].rect.h, ui_line_height(font)));
    }
  };
  check_tab_layout(layout, 50);

  text::Layout copied(layout);
  check_tab_layout(copied, 50);
  text::Layout moved(std::move(copied));
  check_tab_layout(moved, 50);
  text::Layout assigned;
  assigned = layout;
  check_tab_layout(assigned, 50);
  text::Layout move_assigned;
  move_assigned = std::move(assigned);
  check_tab_layout(move_assigned, 50);

  layout.set_tab_width(8);
  CHECK(layout.tab_width() == 8);
  check_tab_layout(layout, 90);

  text::Layout full;
  full.set_runs(
      {{"line", make_style(font, black, bgB, true)}});
  full.layout(120);
  CHECK(full.fragments().size() == 1);
  if (full.fragments().size() == 1) {
    CHECK(full.fragments()[0].background.has_value());
    CHECK(*full.fragments()[0].background == bgB);
    CHECK(full.fragments()[0].background_full_line);
  }
  text::Layout full_copy(full);
  text::Layout full_moved(std::move(full_copy));
  for (const text::Layout* l : {&full, &full_moved}) {
    RecordingCanvas canvas;
    l->draw_backgrounds(canvas, {0, 0});
    CHECK(canvas.fills().size() == 1);
    if (canvas.fills().size() == 1) {
      CHECK(canvas.fills()[0].color == bgB);
      CHECK(near(canvas.fills()[0].rect.x, 0));
      CHECK(near(canvas.fills()[0].rect.w, 120));
    }
  }
}

void test_run_background_no_background_unchanged() {
  RecordingMeasurer measurer(RecordingMeasurer::Mode::HalfSize);
  ScopedMeasurer scoped(&measurer);
  const Color black = colors::kBlack;
  const FontSpec font{13};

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
    CHECK(!f.background.has_value());
    CHECK(!f.background_full_line);
    CHECK(near(f.bounds.x, 0) && near(f.bounds.w, 65));
  }
  RecordingCanvas backgrounds;
  layout.draw_backgrounds(backgrounds, {0, 0});
  CHECK(backgrounds.events.empty());

  RecordingCanvas drawing;
  layout.draw(drawing, {3, 4});
  CHECK(drawing.texts().size() == 1);
  if (drawing.texts().size() == 1) {
    CHECK(drawing.texts()[0].text == "alpha beta");
    CHECK(near(drawing.texts()[0].a.x, 3));
    const float baseline = 4 + ui_line_height(font) * 0.8f;
    CHECK(near(drawing.texts()[0].a.y, baseline));
  }
  CHECK(drawing.fills().empty());

  // A background_full_line flag without a background changes nothing,
  // including fragment merging and measurement counts.
  text::Layout ignored;
  ignored.set_base_style(font, black);
  text::Style style{font, black, false, {}};
  style.background_full_line = true;
  ignored.set_runs({{"alpha beta", style}});
  measurer.reset();
  ignored.layout(1000);
  CHECK(measurer.calls == 2);
  CHECK(measurer.bytes == 10);
  CHECK(ignored.fragments().size() == 1);
  if (ignored.fragments().size() == 1) {
    CHECK(ignored.fragments()[0].text == "alpha beta");
    CHECK(!ignored.fragments()[0].background.has_value());
    CHECK(!ignored.fragments()[0].background_full_line);
    CHECK(near(ignored.fragments()[0].bounds.w, 65));
  }
}

}  // namespace

int main() {
  test_run_backgrounds_basic();
  test_run_background_full_line();
  test_run_background_translucent_once();
  test_run_background_order_views();
  test_run_background_fractional_scale();
  test_run_background_copy_move_tab_width();
  test_run_background_no_background_unchanged();
  if (g_failures == 0) {
    printf("PASS: run_background_test\n");
    return 0;
  }
  printf("FAIL: %d failure(s)\n", g_failures);
  return 1;
}
