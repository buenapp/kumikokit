// TextArea logical line geometry queries, scrolling to lines, and the
// caret/scroll and line layout notifications.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "kumikokit/a11y.h"
#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/clipboard.h"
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

class RecordingCanvas final : public Canvas {
 public:
  std::vector<std::string> texts;
  std::vector<Point> positions;
  std::vector<FontSpec> fonts;

  void fill_rect(const Rect&, Color) override {}
  void stroke_rect(const Rect&, Color, float) override {}
  void fill_rounded_rect(const Rect&, float, Color) override {}
  void stroke_line(Point, Point, Color, float) override {}
  void draw_text(std::string_view s, Point origin, const FontSpec& font,
                 Color) override {
    texts.emplace_back(s);
    positions.push_back(origin);
    fonts.push_back(font);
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

KeyEvent char_key(char ch) {
  return {KeyKind::Char, static_cast<char32_t>(ch), 0, false, false, false,
          false};
}

MouseEvent mouse(MouseKind kind, float x, float y, MouseButton button) {
  return {kind, {x, y}, button, 0.0f};
}

MouseEvent wheel(float x, float y, float delta) {
  return {MouseKind::Wheel, {x, y}, MouseButton::None, delta};
}

class FakeClipboard final : public Clipboard {
 public:
  std::string data;
  void set_text(std::string_view text) override {
    data = std::string(text);
  }
  std::string get_text() override { return data; }
  bool has_text() override { return !data.empty(); }
};

size_t pump() {
  return detail::pump_loop_for_test(std::chrono::steady_clock::now());
}

struct Fixture {
  RootView root;
  TextArea* area = nullptr;
  FakeClipboard clip;

  Fixture(float width = 300.0f, float height = 200.0f) {
    root.set_size({600.0f, 500.0f});
    area = root.add_child(std::make_unique<TextArea>());
    area->set_bounds({0, 0, width, height});
    area->set_min_lines(1);
    area->set_max_lines(1000);
    area->set_clipboard(&clip);
    root.set_focus(area);
  }
};

struct CallbackLog {
  int changed = 0;
  int layout = 0;
  int view = 0;
  std::vector<std::string> order;
  std::string text_seen;
  TextArea* area = nullptr;

  void attach(TextArea& a) {
    area = &a;
    a.set_on_changed([this](const std::string& text) {
      ++changed;
      order.push_back("changed");
      text_seen = text;
    });
    a.set_on_line_layout_changed([this] {
      ++layout;
      order.push_back("layout");
    });
    a.set_on_caret_scroll_changed([this] {
      ++view;
      order.push_back("view");
    });
  }

  void reset() {
    changed = 0;
    layout = 0;
    view = 0;
    order.clear();
    text_seen.clear();
  }
};

void reset_layout(TextArea& area) {
  area.reset_layout_counters();
  area.reset_scan_steps();
}

std::string make_lines(int count, const std::string& prefix = "line") {
  std::string text;
  for (int i = 0; i < count; ++i) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%s %03d", prefix.c_str(), i);
    if (i > 0) text += '\n';
    text += buf;
  }
  return text;
}

std::string make_words(int count) {
  static const char* words[] = {"alpha", "beta",  "gamma", "delta",
                                "epsilon", "zeta", "eta", "theta"};
  std::string text;
  for (int i = 0; i < count; ++i) {
    if (i > 0) text += ' ';
    text += words[i % 8];
  }
  return text;
}

void check_canvas_matches(const Fixture& f, const RecordingCanvas& canvas,
                          const std::string& what) {
  const std::vector<TextArea::LogicalLine> lines = f.area->visible_lines();
  const float field_h = f.area->bounds().h;
  bool visible_bounds = true;
  bool ordered = true;
  bool baseline = true;
  for (size_t i = 0; i < lines.size(); ++i) {
    const TextArea::LogicalLine& line = lines[i];
    if (line.top + line.height <= 0.0f || line.top >= field_h) {
      visible_bounds = false;
    }
    if (line.height + 0.01f < line.first_row_height) baseline = false;
    if (i > 0 && line.index <= lines[i - 1].index) ordered = false;
  }
  check(visible_bounds, what + ": lines intersect field bounds");
  check(ordered, what + ": visible line indices ordered");
  check(baseline, what + ": full height includes first row");

  const std::string& text = f.area->text();
  bool first_rows_drawn = true;
  for (const TextArea::LogicalLine& line : lines) {
    const size_t end = text.find('\n', line.byte_offset);
    const size_t limit = end == std::string::npos ? text.size() : end;
    if (limit <= line.byte_offset) continue;
    const float expected = line.top + line.first_row_height * 0.8f;
    bool found = false;
    for (const Point& p : canvas.positions) {
      if (std::fabs(p.y - expected) < 0.15f) {
        found = true;
        break;
      }
    }
    if (!found) first_rows_drawn = false;
  }
  check(first_rows_drawn, what + ": first row baselines match drawn text");

  bool all_drawn_inside = true;
  for (const Point& p : canvas.positions) {
    bool inside = false;
    for (const TextArea::LogicalLine& line : lines) {
      if (p.y > line.top && p.y <= line.top + line.height + 0.15f) {
        inside = true;
        break;
      }
    }
    if (!inside) all_drawn_inside = false;
  }
  check(all_drawn_inside, what + ": drawn text belongs to visible lines");
}

void test_visible_lines_and_drawing() {
  {
    Fixture f(140.0f, 260.0f);
    f.area->set_text(
        "alpha beta gamma delta epsilon\nsecond line\n\nlast line");
    RecordingCanvas canvas;
    f.root.dispatch_paint(canvas);
    const auto lines = f.area->visible_lines();
    check(lines.size() == 4, "visible lines: four logical lines");
    if (lines.size() == 4) {
      check(lines[0].index == 0 && lines[0].byte_offset == 0,
            "visible lines: first line index and offset");
      check(lines[0].height > lines[0].first_row_height + 1.0f,
            "visible lines: wrapped line height spans rows");
      check(lines[1].index == 1 &&
                lines[1].byte_offset ==
                    std::string("alpha beta gamma delta epsilon\n").size(),
            "visible lines: second line offset");
      check(lines[2].index == 2 && lines[2].byte_offset ==
                                       std::string("alpha beta gamma delta "
                                                   "epsilon\nsecond line\n")
                                           .size(),
            "visible lines: empty middle line");
      check(lines[3].index == 3 && lines[3].byte_offset ==
                                       std::string("alpha beta gamma delta "
                                                   "epsilon\nsecond line\n\n")
                                           .size(),
            "visible lines: last line offset");
    }
    check_canvas_matches(f, canvas, "visible lines wrapped");

    // A larger font updates first row heights, heights and baselines.
    const FontSpec large{22.0f};
    f.area->set_base_style(large);
    const float lh = ui_line_height(large);
    RecordingCanvas large_canvas;
    f.root.dispatch_paint(large_canvas);
    const auto large_lines = f.area->visible_lines();
    check(!large_lines.empty(), "font change: visible lines present");
    if (!large_lines.empty()) {
      check(std::fabs(large_lines[0].first_row_height - lh) < 0.6f,
            "font change: first row height follows font");
      check(large_lines[0].height > large_lines[0].first_row_height + 1.0f,
            "font change: wrapped height follows font");
    }
    check_canvas_matches(f, large_canvas, "font change baselines");
  }

  // Empty field and empty trailing line.
  {
    Fixture f(200.0f, 120.0f);
    const float lh = ui_line_height(FontSpec{13});
    RecordingCanvas canvas;
    f.root.dispatch_paint(canvas);
    const auto lines = f.area->visible_lines();
    check(f.area->logical_line_count() == 1,
          "empty field: one logical line");
    check(lines.size() == 1 && lines[0].index == 0 &&
              lines[0].byte_offset == 0,
          "empty field: one visible line");
    if (lines.size() == 1) {
      check(std::fabs(lines[0].first_row_height - lh) < 0.6f,
            "empty field: row height from font");
      check(std::fabs(lines[0].height - lh) < 0.6f,
            "empty field: full height from font");
    }
    f.area->set_text("one\n");
    const auto trailing = f.area->visible_lines();
    check(f.area->logical_line_count() == 2,
          "trailing newline: two logical lines");
    check(trailing.size() == 2 && trailing[1].index == 1 &&
              trailing[1].byte_offset == 4,
          "trailing newline: empty last line visible");
  }

  // Partly visible line at the top and at the bottom.
  {
    Fixture f(220.0f, 300.0f);
    f.area->set_text(make_lines(30));
    RecordingCanvas top_canvas;
    f.root.dispatch_paint(top_canvas);
    const float pad_top = f.area->visible_lines().front().top;
    f.area->scroll_to_line(1);
    RecordingCanvas canvas;
    f.root.dispatch_paint(canvas);
    const auto lines = f.area->visible_lines();
    bool top_partial = false;
    for (const auto& line : lines) {
      if (line.index == 0 && line.top < -0.01f &&
          line.top + line.height > 0.01f)
        top_partial = true;
    }
    check(top_partial, "partly visible: first line cut at top");
    check_canvas_matches(f, canvas, "partly visible top");

    f.area->set_caret(0);
    f.area->scroll_to_line(0);
    RecordingCanvas settled_canvas;
    f.root.dispatch_paint(settled_canvas);
    const float content_top = f.area->visible_lines().front().top;
    const float lh = ui_line_height(FontSpec{13});
    const float height = content_top + lh * 2.5f;
    f.area->set_bounds({0, 0, 220.0f, height});
    RecordingCanvas bottom_canvas;
    f.root.dispatch_paint(bottom_canvas);
    const auto bottom_lines = f.area->visible_lines();
    bool bottom_partial = false;
    for (const auto& line : bottom_lines) {
      if (line.top < height - 0.01f &&
          line.top + line.height > height + 0.01f)
        bottom_partial = true;
    }
    check(bottom_partial, "partly visible: last line cut at bottom");
    check_canvas_matches(f, bottom_canvas, "partly visible bottom");
  }
}

void test_line_queries_and_scroll() {
  {
    Fixture f(220.0f, 160.0f);
    f.area->set_text("a\n\nb\n");
    check(f.area->logical_line_count() == 4,
          "line count: empty middle and trailing lines");
    check(f.area->logical_line_at(0) == 0, "line at: start of line 0");
    check(f.area->logical_line_at(1) == 0, "line at: newline belongs before");
    check(f.area->logical_line_at(2) == 1, "line at: empty line start");
    check(f.area->logical_line_at(3) == 2, "line at: start of line 2");
    check(f.area->logical_line_at(4) == 2, "line at: newline of line 2");
    check(f.area->logical_line_at(5) == 3, "line at: empty last line");
    check(f.area->logical_line_at(99) == 3, "line at: past end is last line");
    check(f.area->logical_line_at(0) ==
              f.area->logical_line_at(0),
          "line at: repeated query stable");
  }
  {
    Fixture f(220.0f, 120.0f);
    f.area->set_text("");
    check(f.area->logical_line_count() == 1,
          "line queries: empty field has one line");
    check(f.area->logical_line_at(0) == 0,
          "line queries: empty field offset is zero");
    check(f.area->logical_line_at(50) == 0,
          "line queries: empty field past end is zero");
    check(f.area->visible_lines().size() == 1,
          "line queries: empty field visible line");
  }
  {
    Fixture f(200.0f, 100.0f);
    f.area->set_text(make_lines(60));
    f.area->set_caret(0);
    f.area->scroll_to_line(0);
    RecordingCanvas canvas;
    f.root.dispatch_paint(canvas);
    const float pad_top = f.area->visible_lines().front().top;
    f.area->set_caret(17);
    f.area->set_caret(25, true);
    const size_t caret_before = f.area->caret();
    const TextArea::Range sel_before = f.area->selection();

    f.area->scroll_to_line(10);
    const auto lines = f.area->visible_lines();
    const TextArea::LogicalLine* target = nullptr;
    for (const auto& line : lines)
      if (line.index == 10) target = &line;
    check(target != nullptr, "scroll to line: target visible");
    if (target) {
      check(std::fabs(target->top - pad_top) < 0.6f,
            "scroll to line: target top aligns with content top");
    }
    check(f.area->caret() == caret_before,
          "scroll to line: caret unchanged");
    check(f.area->selection().begin == sel_before.begin &&
              f.area->selection().end == sel_before.end,
          "scroll to line: selection unchanged");

    f.area->scroll_to_line(9999);
    const auto last = f.area->visible_lines();
    check(!last.empty() && last.back().index == 59,
          "scroll to line past end: last line visible");
    if (!last.empty()) {
      check(last.back().top + last.back().height <= f.area->bounds().h + 0.6f,
            "scroll to line past end: clamped at bottom");
    }
    check(f.area->caret() == caret_before,
          "scroll to line past end: caret unchanged");

    f.area->scroll_to_line(0);
    check(f.area->scroll_offset() == 0.0f,
          "scroll to line zero: scroll at top");
    check(f.area->selection().begin == sel_before.begin &&
              f.area->selection().end == sel_before.end,
          "scroll to line zero: selection unchanged");
  }
}

void test_layout_counters_queries_and_scroll() {
  Fixture f(180.0f, 110.0f);
  f.area->set_text(make_lines(500, "wrapped words here"));
  RecordingCanvas canvas;
  f.root.dispatch_paint(canvas);
  reset_layout(*f.area);
  for (int i = 0; i < 20; ++i) {
    const auto lines = f.area->visible_lines();
    check(!lines.empty(), "layout counter: visible lines nonempty");
    (void)f.area->logical_line_count();
    (void)f.area->logical_line_at(static_cast<size_t>(i) * 37);
  }
  for (size_t i : {size_t{0}, size_t{5}, size_t{100}, size_t{499}, size_t{9999}}) {
    f.area->scroll_to_line(i);
    (void)f.area->visible_lines();
  }
  f.root.dispatch_mouse(wheel(30.0f, 30.0f, -3.0f));
  f.root.dispatch_mouse(wheel(30.0f, 30.0f, 1.0f));
  check(f.area->line_layouts() == 0 && f.area->layout_bytes() == 0,
        "layout counter: queries and scrolling cause no layout");
}

void test_callbacks_order_and_counts() {
  // Typing: on_changed first, then line layout, then caret and scroll.
  {
    Fixture f(220.0f, 160.0f);
    f.area->set_text("one");
    CallbackLog log;
    log.attach(*f.area);
    check(f.area->visible_lines().size() == 1,
          "callbacks typing: setup query");
    log.reset();
    f.root.dispatch_key(char_key('x'));
    check(log.changed == 1 && log.layout == 1 && log.view == 1,
          "callbacks typing: each fires once");
    check(log.order == std::vector<std::string>{"changed", "layout", "view"},
          "callbacks typing: on_changed, layout, view order");
    check(log.text_seen == "onex", "callbacks typing: new text passed");
  }
  // Updated values are visible inside every callback.
  {
    Fixture f(220.0f, 160.0f);
    f.area->set_text("one\ntwo");
    std::string at_changed;
    size_t at_layout_lines = 0;
    size_t at_view_caret = 0;
    float at_layout_height = 0.0f;
    f.area->set_on_changed([&](const std::string& text) {
      at_changed = text;
    });
    f.area->set_on_line_layout_changed([&] {
      at_layout_lines = f.area->logical_line_count();
      const auto lines = f.area->visible_lines();
      at_layout_height = lines.empty() ? 0.0f : lines.front().height;
    });
    f.area->set_on_caret_scroll_changed([&] {
      at_view_caret = f.area->caret();
    });
    f.root.dispatch_key(key_down(kKeyDown, false, false, true));
    f.root.dispatch_key(char_key('Z'));
    check(at_changed == "one\ntwoZ", "callbacks values: new text seen");
    check(at_layout_lines == 2 && at_layout_height > 0.0f,
          "callbacks values: new line layout seen");
    check(at_view_caret == f.area->text().size(),
          "callbacks values: new caret seen");
  }
  // No-op keys and set_caret.
  {
    Fixture f(220.0f, 160.0f);
    f.area->set_text("abc");
    f.area->set_caret(0);
    CallbackLog log;
    log.attach(*f.area);
    log.reset();
    f.root.dispatch_key(key_down(kKeyLeft));
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "callbacks no-op: Left at start fires none");
    f.root.dispatch_key(key_down(kKeyBackspace));
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "callbacks no-op: Backspace at start fires none");
    f.area->set_caret(0);
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "callbacks no-op: set_caret same position fires none");
    f.root.dispatch_key(key_down(kKeyRight));
    check(log.changed == 0 && log.layout == 0 && log.view == 1,
          "callbacks keys: Right moves caret once");
    log.reset();
    f.area->set_caret(1, true);
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "callbacks no-op: same selection fires none");
    f.area->set_caret(3, true);
    check(log.changed == 0 && log.layout == 0 && log.view == 1,
          "callbacks keys: selection extension once");
  }
  // set_text, replace, undo, redo, paste, cut.
  {
    Fixture f(220.0f, 160.0f);
    f.area->set_text("abcdef");
    CallbackLog log;
    log.attach(*f.area);
    log.reset();
    f.area->set_text("one\ntwo");
    check(log.changed == 0 && log.layout == 1 && log.view == 1,
          "callbacks set_text: layout and view, no on_changed");
    check(log.order == std::vector<std::string>{"layout", "view"},
          "callbacks set_text: layout before view");
    log.reset();
    f.area->set_text("one\ntwo");
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "callbacks set_text: same text fires none");

    log.reset();
    check(f.area->replace({0, 3}, "ONE"), "callbacks replace: succeeds");
    check(log.changed == 1 && log.layout == 1 && log.view == 1,
          "callbacks replace: each fires once");
    check(log.order == std::vector<std::string>{"changed", "layout", "view"},
          "callbacks replace: order");

    log.reset();
    f.area->undo();
    check(log.changed == 1 && log.layout == 1 && log.view == 1,
          "callbacks undo: each fires once");
    check(log.order == std::vector<std::string>{"changed", "layout", "view"},
          "callbacks undo: order");
    log.reset();
    f.area->redo();
    check(log.changed == 1 && log.layout == 1 && log.view == 1,
          "callbacks redo: each fires once");

    log.reset();
    check(f.area->replace({0, 3}, "ONE"), "callbacks replace same: succeeds");
    check(log.changed == 1 && log.layout == 1 && log.view == 0,
          "callbacks replace same: on_changed and layout fire");

    f.area->set_caret(f.area->text().size());
    log.reset();
    f.clip.data = "paste";
    f.root.dispatch_key(key_down('V', false, false, true));
    check(log.changed == 1 && log.layout == 1 && log.view == 1,
          "callbacks paste: each fires once");
    check(log.order == std::vector<std::string>{"changed", "layout", "view"},
          "callbacks paste: order");
    log.reset();
    f.clip.data.clear();
    f.root.dispatch_key(key_down('V', false, false, true));
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "callbacks paste empty: fires none");

    f.area->select_all();
    log.reset();
    f.root.dispatch_key(key_down('X', false, false, true));
    check(log.changed == 1 && log.layout == 1 && log.view == 1,
          "callbacks cut: each fires once");
  }
  // Wheel at limit and scrolling.
  {
    Fixture f(200.0f, 100.0f);
    f.area->set_text(make_lines(40));
    f.area->set_caret(0);
    f.area->scroll_to_line(0);
    RecordingCanvas canvas;
    f.root.dispatch_paint(canvas);
    CallbackLog log;
    log.attach(*f.area);
    log.reset();
    f.root.dispatch_mouse(wheel(30.0f, 30.0f, 3.0f));
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "callbacks wheel: at top limit fires none");
    f.root.dispatch_mouse(wheel(30.0f, 30.0f, -2.0f));
    check(log.changed == 0 && log.layout == 0 && log.view == 1,
          "callbacks wheel: scroll fires view once");
    f.root.dispatch_mouse(wheel(30.0f, 30.0f, -999.0f));
    log.reset();
    f.root.dispatch_mouse(wheel(30.0f, 30.0f, -1.0f));
    check(log.view == 0, "callbacks wheel: at bottom limit fires none");
  }
  // select_all and set_caret.
  {
    Fixture f(200.0f, 100.0f);
    f.area->set_text(make_lines(20));
    f.area->set_caret(0);
    CallbackLog log;
    log.attach(*f.area);
    log.reset();
    f.root.dispatch_key(key_down('A', false, false, true));
    check(log.changed == 0 && log.layout == 0 && log.view == 1,
          "callbacks select_all: view once");
    log.reset();
    f.root.dispatch_key(key_down('A', false, false, true));
    check(log.view == 0, "callbacks select_all: repeated fires none");
    log.reset();
    f.area->set_caret(0);
    check(log.view == 1, "callbacks set_caret: move fires view");
    log.reset();
    f.area->set_caret(0);
    check(log.view == 0, "callbacks set_caret: same fires none");
  }
  // Resize, font change and color-only change.
  {
    Fixture f(300.0f, 400.0f);
    f.area->set_text(make_words(40));
    f.area->set_caret(0);
    CallbackLog log;
    log.attach(*f.area);
    log.reset();
    f.area->set_bounds({0, 0, 120.0f, 400.0f});
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "callbacks resize: notifications deferred during resize");
    pump();
    check(log.changed == 0 && log.layout == 1 && log.view == 0,
          "callbacks resize: width change layout once after loop");
    log.reset();
    f.area->set_bounds({0, 0, 120.0f, 200.0f});
    pump();
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "callbacks resize: height only no layout change");
    log.reset();
    f.area->set_base_style(FontSpec{21.0f});
    check(log.changed == 0 && log.layout == 1 && log.view == 0,
          "callbacks font: layout once");
    log.reset();
    f.area->set_base_style(FontSpec{21.0f}, Color::rgb(1, 2, 3));
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "callbacks color only: fires none");
    log.reset();
    f.area->set_base_style(FontSpec{21.0f}, Color::rgb(1, 2, 3));
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "callbacks same style: fires none");
  }
  // Mouse selection and dragging past the edge.
  {
    Fixture f(220.0f, 90.0f);
    f.area->set_text(make_lines(30));
    f.area->set_caret(0);
    CallbackLog log;
    log.attach(*f.area);
    log.reset();
    f.root.dispatch_mouse(
        mouse(MouseKind::Down, 30.0f, 12.0f, MouseButton::Left));
    check(log.changed == 0 && log.layout == 0 && log.view == 1,
          "callbacks mouse: down changes caret once");
    f.root.dispatch_mouse(
        mouse(MouseKind::Up, 30.0f, 12.0f, MouseButton::Left));
    check(log.changed == 0 && log.layout == 0 && log.view == 1,
          "callbacks mouse: up fires none");
    log.reset();
    f.root.dispatch_mouse(
        mouse(MouseKind::Down, 20.0f, 12.0f, MouseButton::Left));
    log.reset();
    f.root.dispatch_mouse(
        mouse(MouseKind::Move, 70.0f, 12.0f, MouseButton::Left));
    check(log.changed == 0 && log.layout == 0 && log.view == 1,
          "callbacks mouse: drag selection once");
    log.reset();
    f.root.dispatch_mouse(
        mouse(MouseKind::Move, 70.0f, 12.0f, MouseButton::Left));
    check(log.view == 0, "callbacks mouse: same drag position fires none");
    const float before_scroll = f.area->scroll_offset();
    log.reset();
    f.root.dispatch_mouse(
        mouse(MouseKind::Move, 70.0f, 400.0f, MouseButton::Left));
    check(f.area->scroll_offset() > before_scroll, "callbacks mouse: drag edge scrolls");
    check(log.changed == 0 && log.layout == 0 && log.view == 1,
          "callbacks mouse: drag past edge view once");
    f.root.dispatch_mouse(
        mouse(MouseKind::Up, 70.0f, 400.0f, MouseButton::Left));
  }
  // Accessibility SetValue.
  {
    Fixture f(220.0f, 160.0f);
    f.area->set_text("before");
    CallbackLog log;
    log.attach(*f.area);
    log.reset();
    check(a11y::perform(f.root, f.area->a11y_id(), a11y::Action::SetValue,
                        "after", 0),
          "callbacks a11y: SetValue succeeds");
    check(log.changed == 1 && log.layout == 1 && log.view == 1,
          "callbacks a11y: each fires once");
    check(log.order == std::vector<std::string>{"changed", "layout", "view"},
          "callbacks a11y: order");
    log.reset();
    check(a11y::perform(f.root, f.area->a11y_id(), a11y::Action::SetValue,
                        "after", 0),
          "callbacks a11y same: SetValue succeeds");
    check(log.changed == 1 && log.layout == 0 && log.view == 0,
          "callbacks a11y same: only on_changed fires");
  }
  // Enter inserts a newline; submit does not change the text.
  {
    Fixture f(220.0f, 160.0f);
    f.area->set_text("ab");
    f.area->set_caret(2);
    CallbackLog log;
    log.attach(*f.area);
    log.reset();
    f.root.dispatch_key(key_down(kKeyEnter));
    check(log.changed == 1 && log.layout == 1 && log.view == 1,
          "callbacks enter: newline each once");
    check(log.order == std::vector<std::string>{"changed", "layout", "view"},
          "callbacks enter: order");
    f.area->set_submit_on_enter(true);
    log.reset();
    f.root.dispatch_key(key_down(kKeyEnter));
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "callbacks submit enter: text unchanged fires none");
  }
}

void test_composition_callbacks() {
  // Composition start and updates within one row do not change the rows.
  {
    Fixture f(140.0f, 400.0f);
    f.area->set_text("ab");
    f.area->set_caret(0);
    CallbackLog log;
    log.attach(*f.area);
    log.reset();
    f.area->ime_composition_begin();
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "composition begin: no rows changed fires none");
    IMEComposition comp;
    comp.text = "ni";
    comp.caret = 2;
    f.area->ime_composition_update(comp);
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "composition update same row: fires none");
    comp.text = make_words(40);
    comp.caret = comp.text.size();
    log.reset();
    f.area->ime_composition_update(comp);
    check(log.changed == 0 && log.layout == 1,
          "composition update wrapping: line layout once");
    log.reset();
    f.area->ime_composition_cancel();
    check(log.changed == 0 && log.layout == 1 && log.view == 0,
          "composition cancel: rows revert layout once");
    log.reset();
    f.area->ime_composition_cancel();
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "composition cancel inactive: fires none");
  }
  // Commit replaces preedit with text and fires on_changed first.
  {
    Fixture f(220.0f, 200.0f);
    f.area->set_text("ab");
    f.area->set_caret(0);
    CallbackLog log;
    log.attach(*f.area);
    log.reset();
    f.area->ime_composition_begin();
    IMEComposition comp;
    comp.text = "ni";
    comp.caret = 2;
    f.area->ime_composition_update(comp);
    log.reset();
    f.area->ime_composition_commit("N");
    check(log.changed == 1 && log.layout == 1 && log.view == 1,
          "composition commit: each fires once");
    check(log.order == std::vector<std::string>{"changed", "layout", "view"},
          "composition commit: order");
    check(f.area->text() == "Nab", "composition commit: text inserted");
  }
}

void test_callbacks_paint_and_measure() {
  // Measuring at another width and back gives no callback.
  {
    Fixture f(300.0f, 200.0f);
    f.area->set_text(make_words(60));
    RecordingCanvas initial;
    f.root.dispatch_paint(initial);
    CallbackLog log;
    log.attach(*f.area);
    log.reset();
    (void)f.area->preferred_height_for_width(120.0f);
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "measure other width: no direct callback");
    pump();
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "measure other width: no posted callback");
    (void)f.area->preferred_height_for_width(300.0f);
    pump();
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "measure width and back: no callback");
    RecordingCanvas canvas;
    f.root.dispatch_paint(canvas);
    pump();
    check(log.changed == 0 && log.layout == 0 && log.view == 0,
          "measure and repaint: no callback");
  }
  // A layout change first seen while painting is delivered once after paint.
  {
    Fixture f(300.0f, 200.0f);
    f.area->set_text(make_words(60));
    RecordingCanvas initial;
    f.root.dispatch_paint(initial);
    (void)f.area->preferred_height_for_width(120.0f);
    int layouts = 0;
    int views = 0;
    f.area->set_on_line_layout_changed([&] { ++layouts; });
    f.area->set_on_caret_scroll_changed([&] { ++views; });
    RecordingCanvas canvas;
    f.root.dispatch_paint(canvas);
    check(layouts == 0 && views == 0,
          "paint first seen: no callback during paint");
    pump();
    check(layouts == 1 && views == 0,
          "paint first seen: delivered once after paint");
    pump();
    check(layouts == 1 && views == 0,
          "paint first seen: not delivered twice");
  }
  // A posted notification after paint does not run after the field is gone.
  {
    Fixture f(300.0f, 200.0f);
    f.area->set_text(make_words(60));
    RecordingCanvas initial;
    f.root.dispatch_paint(initial);
    (void)f.area->preferred_height_for_width(120.0f);
    int layouts = 0;
    f.area->set_on_line_layout_changed([&] { ++layouts; });
    RecordingCanvas canvas;
    f.root.dispatch_paint(canvas);
    check(layouts == 0, "paint deleted: no direct callback");
    f.root.remove_child(f.area);
    f.area = nullptr;
    pump();
    check(layouts == 0, "paint deleted: posted callback dropped");
  }
}

void test_callback_reentrancy_and_lifetime() {
  // on_changed may change text; the new state is delivered once.
  {
    Fixture f(220.0f, 160.0f);
    f.area->set_text("base");
    int layouts = 0;
    std::string layout_text;
    int views = 0;
    f.area->set_on_changed([&](const std::string&) {
      f.area->set_text("changed");
    });
    f.area->set_on_line_layout_changed([&] {
      ++layouts;
      layout_text = f.area->text();
    });
    f.area->set_on_caret_scroll_changed([&] { ++views; });
    f.root.dispatch_key(char_key('x'));
    check(f.area->text() == "changed",
          "callback mutation: on_changed text replaced");
    check(layouts == 1 && layout_text == "changed",
          "callback mutation: layout sees final text once");
    check(views == 1, "callback mutation: view delivered once");
  }
  // Setting the same value again does not loop from any callback.
  {
    Fixture f(220.0f, 160.0f);
    f.area->set_text("abc");
    int changes = 0;
    int layouts = 0;
    int views = 0;
    f.area->set_on_changed([&](const std::string&) {
      ++changes;
      f.area->set_text(f.area->text());
    });
    f.area->set_on_line_layout_changed([&] {
      ++layouts;
      f.area->set_text(f.area->text());
      f.area->set_base_style(f.area->base_font());
    });
    f.area->set_on_caret_scroll_changed([&] {
      ++views;
      f.area->set_caret(f.area->caret());
    });
    f.root.dispatch_key(char_key('x'));
    check(changes == 1 && layouts == 1 && views == 1,
          "callback same value: one notification each");
    check(f.area->text() == "abcx", "callback same value: text kept");
  }
  // on_changed may clear its callback.
  {
    Fixture f(220.0f, 160.0f);
    int changes = 0;
    f.area->set_on_changed([&](const std::string&) {
      ++changes;
      f.area->set_on_changed({});
    });
    f.root.dispatch_key(char_key('a'));
    f.root.dispatch_key(char_key('b'));
    check(changes == 1 && f.area->text() == "ab",
          "callback clear: on_changed cleared during call");
  }
  // New callbacks may clear or replace themselves.
  {
    Fixture f(220.0f, 160.0f);
    f.area->set_text("abc");
    int layouts = 0;
    int views = 0;
    f.area->set_on_line_layout_changed([&] {
      ++layouts;
      f.area->set_on_line_layout_changed({});
    });
    f.area->set_on_caret_scroll_changed([&] {
      ++views;
      f.area->set_on_caret_scroll_changed({});
    });
    f.root.dispatch_key(char_key('x'));
    f.root.dispatch_key(char_key('y'));
    check(layouts == 1, "callback clear: line layout cleared itself");
    check(views == 1, "callback clear: caret/scroll cleared itself");
  }
  // A change made from a later callback is not lost.
  {
    Fixture f(220.0f, 100.0f);
    f.area->set_text(make_lines(30));
    f.area->set_caret(f.area->text().size());
    std::vector<std::string> order;
    float scroll_at_view = -1.0f;
    f.area->set_on_changed([&](const std::string&) {
      order.push_back("changed");
    });
    f.area->set_on_line_layout_changed([&] {
      order.push_back("layout");
      f.area->scroll_to_line(0);
    });
    f.area->set_on_caret_scroll_changed([&] {
      order.push_back("view");
      scroll_at_view = f.area->scroll_offset();
    });
    f.root.dispatch_key(char_key('x'));
    check(order == std::vector<std::string>{"changed", "layout", "view"},
          "callback scroll change: order preserved");
    check(f.area->scroll_offset() == 0.0f && scroll_at_view == 0.0f,
          "callback scroll change: scroll notification delivered");
  }
  // A change to the caret from on_changed reaches the view callback.
  {
    Fixture f(220.0f, 160.0f);
    f.area->set_text("abc");
    f.area->set_caret(3);
    size_t caret_at_view = 99;
    f.area->set_on_changed([&](const std::string&) {
      f.area->set_caret(1);
    });
    f.area->set_on_caret_scroll_changed([&] {
      caret_at_view = f.area->caret();
    });
    f.root.dispatch_key(char_key('x'));
    check(caret_at_view == 1, "callback caret change: view sees final caret");
  }
  // A view callback changing the text delivers the line layout change.
  {
    Fixture f(220.0f, 160.0f);
    f.area->set_text("abc");
    f.area->set_caret(0);
    int layouts = 0;
    int views = 0;
    f.area->set_on_line_layout_changed([&] { ++layouts; });
    f.area->set_on_caret_scroll_changed([&] {
      ++views;
      if (views == 1) f.area->set_text("replacement");
    });
    f.area->set_caret(2);
    check(views == 2, "callback text change: view delivered for final caret");
    check(layouts == 1 && f.area->text() == "replacement",
          "callback text change: layout delivered for new text");
  }

  // Deleting the field from each callback is safe.
  {
    Fixture f(220.0f, 160.0f);
    f.area->set_text("abc");
    TextArea* area = f.area;
    f.area->set_on_changed([&](const std::string&) {
      f.root.remove_child(area);
      f.area = nullptr;
    });
    f.root.dispatch_key(char_key('x'));
    check(f.area == nullptr && f.root.children().empty(),
          "callback delete: from on_changed");
  }
  {
    Fixture f(220.0f, 160.0f);
    f.area->set_text("abc");
    TextArea* area = f.area;
    int views = 0;
    f.area->set_on_line_layout_changed([&] {
      f.root.remove_child(area);
      f.area = nullptr;
    });
    f.area->set_on_caret_scroll_changed([&] { ++views; });
    f.root.dispatch_key(char_key('x'));
    check(f.area == nullptr && f.root.children().empty(),
          "callback delete: from line layout");
    check(views == 0, "callback delete: later callback skipped");
  }
  {
    Fixture f(220.0f, 160.0f);
    f.area->set_text("abc");
    TextArea* area = f.area;
    f.area->set_on_caret_scroll_changed([&] {
      f.root.remove_child(area);
      f.area = nullptr;
    });
    f.area->set_caret(1);
    check(f.area == nullptr && f.root.children().empty(),
          "callback delete: from caret/scroll");
  }
  {
    Fixture f(300.0f, 200.0f);
    f.area->set_text(make_words(60));
    TextArea* area = f.area;
    f.area->set_on_line_layout_changed([&] {
      f.root.remove_child(area);
      f.area = nullptr;
    });
    f.area->set_bounds({0, 0, 120.0f, 200.0f});
    check(f.area != nullptr && f.root.children().size() == 1,
          "callback delete: resize notification deferred");
    pump();
    check(f.area == nullptr && f.root.children().empty(),
          "callback delete: from resize after loop");
  }
  {
    Fixture f(220.0f, 90.0f);
    f.area->set_text(make_lines(40));
    f.area->set_caret(0);
    f.area->scroll_to_line(0);
    TextArea* area = f.area;
    f.area->set_on_caret_scroll_changed([&] {
      f.root.remove_child(area);
      f.area = nullptr;
    });
    f.root.dispatch_mouse(wheel(30.0f, 30.0f, -2.0f));
    check(f.area == nullptr && f.root.children().empty(),
          "callback delete: from wheel scroll");
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_visible_lines_and_drawing();
  test_line_queries_and_scroll();
  test_layout_counters_queries_and_scroll();
  test_callbacks_order_and_counts();
  test_composition_callbacks();
  test_callbacks_paint_and_measure();
  test_callback_reentrancy_and_lifetime();
  if (g_failures == 0) {
    std::printf("textarea_lines_test: all checks passed\n");
  }
  return g_failures == 0 ? 0 : 1;
}
