// Layout consistency checks for TextArea after width and font changes:
// visible fill, one-line Up/Down, Page Up, and constant wheel steps.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/measure.h"
#include "kumikokit/ui/root_view.h"
#include "kumikokit/ui/textarea.h"

namespace {

using namespace kumiko;

int g_failures = 0;

void check(bool ok, const std::string& what) {
  if (ok) {
    std::printf("PASS: %s\n", what.c_str());
  } else {
    std::printf("FAIL: %s\n", what.c_str());
    ++g_failures;
  }
}

class TestCanvas final : public Canvas {
 public:
  using Canvas::draw_text;
  std::vector<std::string> texts;
  std::vector<Point> positions;

  void fill_rect(const Rect&, Color) override {}
  void stroke_rect(const Rect&, Color, float) override {}
  void fill_rounded_rect(const Rect&, float, Color) override {}
  void stroke_line(Point, Point, Color, float) override {}
  void draw_text(std::string_view s, Point origin, const FontSpec&,
                 Color) override {
    texts.emplace_back(s);
    positions.push_back(origin);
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

KeyEvent key_down(uint32_t vk, bool ctrl = false, bool shift = false,
                  bool accel = false) {
  return {KeyKind::Down, 0, vk, ctrl, false, shift, accel};
}

struct Doc {
  std::string text;
  std::vector<size_t> starts;
};

Doc make_doc() {
  constexpr int kParagraphs = 80;
  constexpr int kWords = 40;
  Doc doc;
  for (int i = 0; i < kParagraphs; ++i) {
    doc.starts.push_back(doc.text.size());
    char token[16];
    std::snprintf(token, sizeof(token), "P%03d", i);
    doc.text += token;
    for (int j = 1; j < kWords; ++j) doc.text += " word";
    if (i + 1 < kParagraphs) doc.text += '\n';
  }
  return doc;
}

struct Fixture {
  RootView root;
  TextArea* area = nullptr;

  Fixture(float width, float height) {
    root.set_size({3000.0f, 800.0f});
    area = root.add_child(std::make_unique<TextArea>());
    area->set_bounds({0, 0, width, height});
    area->set_min_lines(1);
    area->set_max_lines(1000);
    root.set_focus(area);
  }
};

void check_visible_filled(Fixture& f, const FontSpec& font,
                          const std::string& what) {
  TestCanvas canvas;
  f.root.dispatch_paint(canvas);
  const bool has_text = !canvas.texts.empty();
  float last_baseline = -1.0f;
  for (const Point& p : canvas.positions)
    last_baseline = std::max(last_baseline, p.y);
  const float lh = ui_line_height(font);
  const float height = f.area->bounds().h;
  check(has_text && last_baseline > height - 2.5f * lh,
        what + ": visible area filled with text");
}

void check_up_down(Fixture& f, const Doc& doc, const std::string& what) {
  constexpr size_t kParagraph = 40;
  const size_t start = doc.starts[kParagraph];
  const size_t prev_start = doc.starts[kParagraph - 1];
  const size_t next_start = doc.starts[kParagraph + 1];

  f.area->set_caret(start);
  f.root.dispatch_key(key_down(kKeyUp));
  const size_t up = f.area->caret();
  check(up < start && up > prev_start,
        what + ": Up moves one visual line into the previous paragraph");
  f.root.dispatch_key(key_down(kKeyDown));
  check(f.area->caret() == start, what + ": Down returns after Up");

  f.area->set_caret(start);
  f.root.dispatch_key(key_down(kKeyDown));
  const size_t down = f.area->caret();
  check(down > start && down < next_start,
        what + ": Down moves one visual line inside the paragraph");
  f.root.dispatch_key(key_down(kKeyUp));
  check(f.area->caret() == start, what + ": Up returns after Down");
}

void check_page_up(Fixture& f, const FontSpec& font,
                   const std::string& what) {
  const float lh = std::max(1.0f, ui_line_height(font));
  const float viewport = std::max(1.0f, f.area->bounds().h - 12.0f);
  const int page_lines =
      std::max(1, static_cast<int>(std::floor(viewport / lh)));
  const size_t start = f.area->text().size() / 2;
  const auto place_start = [&] {
    f.area->set_caret(f.area->text().size());
    f.area->set_caret(start);
  };
  place_start();
  const float before_scroll = f.area->scroll_offset();
  TestCanvas before;
  f.root.dispatch_paint(before);

  f.root.dispatch_key(key_down(kKeyPageUp));
  const size_t page_caret = f.area->caret();
  const float after_scroll = f.area->scroll_offset();
  TestCanvas after;
  f.root.dispatch_paint(after);
  check(page_caret < start && after_scroll < before_scroll - 1.0f,
        what + ": Page Up moves up a page");
  std::set<std::string> old_texts(before.texts.begin(), before.texts.end());
  bool new_text = false;
  for (const std::string& text : after.texts)
    if (old_texts.count(text) == 0) new_text = true;
  check(new_text, what + ": Page Up reveals text that was not visible");
  const Rect caret = f.area->ime_caret_rect();
  check(caret.y >= -0.5f &&
            caret.y + caret.h <= f.area->bounds().h + 0.5f,
        what + ": Page Up leaves the caret visible");

  place_start();
  for (int i = 0; i < page_lines; ++i)
    f.root.dispatch_key(key_down(kKeyUp));
  check(f.area->caret() == page_caret,
        what + ": Page Up moves the same lines as repeated Up");
}

std::string token_text(int paragraph) {
  char token[16];
  std::snprintf(token, sizeof(token), "P%03d", paragraph);
  return token;
}

void check_wheel(Fixture& f, const Doc& doc, const std::string& what) {
  constexpr float kWheelStep = 24.0f;
  const std::string needle = token_text(40);
  f.area->set_caret(f.area->text().size());
  f.area->set_caret(doc.starts[40]);
  TestCanvas before;
  f.root.dispatch_paint(before);
  float y = -1.0f;
  for (size_t i = 0; i < before.texts.size(); ++i)
    if (before.texts[i].find(needle) != std::string::npos)
      y = before.positions[i].y;
  check(y >= 0.0f, what + ": wheel test line visible");
  if (y < 0.0f) return;
  for (int step = 0; step < 3; ++step) {
    f.root.dispatch_mouse(
        {MouseKind::Wheel, {20.0f, 20.0f}, MouseButton::None, 1.0f});
    TestCanvas next;
    f.root.dispatch_paint(next);
    float next_y = -1.0f;
    for (size_t i = 0; i < next.texts.size(); ++i)
      if (next.texts[i].find(needle) != std::string::npos)
        next_y = next.positions[i].y;
    bool ok = next_y >= 0.0f &&
              std::fabs((next_y - y) - kWheelStep) < 0.1f;
    check(ok, what + ": wheel step moves text by " +
                  std::to_string(static_cast<int>(kWheelStep)) +
                  " each time");
    if (!ok) return;
    y = next_y;
  }
}

void run_width_tests(const Doc& doc) {
  const FontSpec font{13};

  // Row 1: 120 to 2400 wide, 400 high.
  {
    Fixture f(120.0f, 400.0f);
    f.area->set_text(doc.text);
    f.area->set_bounds({0, 0, 2400.0f, 400.0f});
    f.area->set_caret(0);
    check_visible_filled(f, font, "width 120 to 2400");
  }

  // Row 2: 2400 to 300 wide, Up/Down and Page Up.
  {
    Fixture f(2400.0f, 400.0f);
    f.area->set_text(doc.text);
    f.area->set_bounds({0, 0, 300.0f, 400.0f});
    check_visible_filled(f, font, "width 2400 to 300");
    f.area->set_caret(0);
    check_up_down(f, doc, "width 2400 to 300");
    check_page_up(f, font, "width 2400 to 300");
  }

  // Row 3: 2400 to 300 wide, wheel up.
  {
    Fixture f(2400.0f, 400.0f);
    f.area->set_text(doc.text);
    f.area->set_bounds({0, 0, 300.0f, 400.0f});
    check_wheel(f, doc, "width 2400 to 300");
  }
}

#if defined(KUMIKOKIT_TEST_TEXTAREA_BASE_STYLE)
void run_font_change_tests(const Doc& doc) {
  for (float size : {7.0f, 26.0f}) {
    const std::string label =
        std::string("font 13 to ") + std::to_string(static_cast<int>(size));
    const FontSpec font{size};
    {
      Fixture f(300.0f, 400.0f);
      f.area->set_text(doc.text);
      f.area->set_caret(0);
      f.area->set_base_style(font);
      check_visible_filled(f, font, label);
    }
    {
      Fixture f(300.0f, 400.0f);
      f.area->set_text(doc.text);
      f.area->set_caret(0);
      f.area->set_base_style(font);
      check_up_down(f, doc, label);
      check_page_up(f, font, label);
    }
    {
      Fixture f(300.0f, 400.0f);
      f.area->set_text(doc.text);
      f.area->set_base_style(font);
      check_wheel(f, doc, label);
    }
  }
}
#endif

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  const Doc doc = make_doc();
  run_width_tests(doc);
#if defined(KUMIKOKIT_TEST_TEXTAREA_BASE_STYLE)
  run_font_change_tests(doc);
#else
  std::printf("SKIP: TextArea base style API absent\n");
#endif
  if (g_failures == 0) std::printf("textarea_layout_test: all checks passed\n");
  return g_failures == 0 ? 0 : 1;
}
