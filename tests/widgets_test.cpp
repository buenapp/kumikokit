// Headless tests for the M2 view tree and widgets: hierarchy, hit-testing,
// focus traversal, Button activation, TextField editing/selection/clipboard.
// No window is created; RootView is driven with synthetic events.
// TextField::index_at depends on real font metrics, so mouse-position tests
// stick to coordinates guaranteed to map to the text extremes.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "core/app_loop.h"
#include "core/loop_core.h"
#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/clipboard.h"
#include "kumikokit/embed.h"
#include "kumikokit/events.h"
#include "kumikokit/image.h"
#include "kumikokit/measure.h"
#include "kumikokit/notify.h"
#include "kumikokit/text_layout.h"
#include "kumikokit/theme.h"
#include "kumikokit/ui/button.h"
#include "kumikokit/ui/checkbox.h"
#include "kumikokit/ui/codeview.h"
#include "kumikokit/ui/combobox.h"
#include "kumikokit/ui/groupbox.h"
#include "kumikokit/ui/icon_button.h"
#include "kumikokit/ui/imageview.h"
#include "kumikokit/ui/progressbar.h"
#include "kumikokit/ui/radio.h"
#include "kumikokit/ui/slider.h"
#include "kumikokit/ui/switch.h"
#include "kumikokit/ui/tab_strip.h"
#include "kumikokit/ui/tabs.h"
#include "kumikokit/ui/text_edit.h"
#include "kumikokit/ui/textarea.h"
#include "kumikokit/ui/label.h"
#include "kumikokit/ui/listview.h"
#include "kumikokit/ui/dialog.h"
#include "kumikokit/ui/menubar.h"
#include "kumikokit/ui/root_view.h"
#include "kumikokit/ui/scrollview.h"
#include "kumikokit/ui/splitview.h"
#include "kumikokit/ui/textfield.h"
#include "kumikokit/ui/textview.h"
#include "kumikokit/ui/toolbar_button.h"
#include "kumikokit/ui/tooltip.h"
#include "kumikokit/ui/tree_row.h"
#include "kumikokit/ui/widget.h"
#include "platform/click_counter.h"
#include "platform/folder_icon.h"
#include "platform/unix_common/xsettings_parse.h"
#include "raster/blend2d_canvas.h"
#include "raster/text_clusters.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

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

class NullCanvas final : public Canvas {
 public:
  using Canvas::draw_text;
  using Canvas::measure_text;
  using Canvas::line_height;
  int saves = 0, restores = 0, clips = 0, unclips = 0, strokes = 0;
  int vertical_strokes = 0;
  int rounded_rects = 0;
  int fills = 0;
  std::vector<Rect> rounded_bounds;
  std::vector<Rect> fill_bounds;
  std::vector<Color> fill_colors;
  std::vector<Color> rounded_colors;
  std::vector<Color> line_colors;
  std::vector<Color> text_colors;
  std::vector<std::pair<Color, Color>> gradient_colors;
  int images = 0;
  Rect last_image_dest;
  void fill_rect(const Rect& r, Color c) override {
    ++fills;
    fill_bounds.push_back(r);
    fill_colors.push_back(c);
  }
  void stroke_rect(const Rect&, Color c, float) override {
    line_colors.push_back(c);
  }
  void fill_rounded_rect(const Rect& r, float, Color c) override {
    ++rounded_rects;
    rounded_bounds.push_back(r);
    rounded_colors.push_back(c);
  }
  void fill_rounded_rect_gradient(const Rect& r, float, Color top,
                                  Color bottom) override {
    ++rounded_rects;
    rounded_bounds.push_back(r);
    gradient_colors.emplace_back(top, bottom);
  }
  void stroke_line(Point a, Point b, Color c, float) override {
    ++strokes;
    line_colors.push_back(c);
    if (a.x == b.x) ++vertical_strokes;
  }
  std::vector<std::string> texts;
  std::vector<Point> text_positions;
  std::vector<FontSpec> text_fonts;
  void draw_text(std::string_view s, Point origin, const FontSpec& font,
                 Color c) override {
    texts.emplace_back(s);
    text_positions.push_back(origin);
    text_fonts.push_back(font);
    text_colors.push_back(c);
  }
  float measure_text(std::string_view s, const FontSpec& font) override {
    return s.size() * font.size * 0.5f;
  }
  float line_height(const FontSpec& font) override { return font.size * 1.2f; }
  void draw_image(const Image&, const Rect& dest) override {
    ++images;
    last_image_dest = dest;
  }
  void push_clip(const Rect&) override { ++clips; }
  void pop_clip() override { ++unclips; }
  void save() override { ++saves; }
  void restore() override { ++restores; }
  void translate(Point) override {}
};

class SequenceCanvas final : public Canvas {
 public:
  struct Entry {
    bool text = false;
    Color color;
    Rect rect;
    std::string value;
  };
  std::vector<Entry> entries;
  void fill_rect(const Rect& r, Color c) override {
    entries.push_back({false, c, r, {}});
  }
  void stroke_rect(const Rect&, Color, float) override {}
  void fill_rounded_rect(const Rect&, float, Color) override {}
  void stroke_line(Point, Point, Color, float) override {}
  void draw_text(std::string_view s, Point, const FontSpec&, Color c) override {
    entries.push_back({true, c, {}, std::string(s)});
  }
  float measure_text(std::string_view s, const FontSpec& font) override {
    return s.size() * font.size * 0.5f;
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

int fill_count(const NullCanvas& canvas, Color color) {
  int count = 0;
  for (Color c : canvas.fill_colors)
    if (c == color) ++count;
  return count;
}

std::vector<Rect> fill_rects(const NullCanvas& canvas, Color color) {
  std::vector<Rect> out;
  for (size_t i = 0; i < canvas.fill_colors.size(); ++i)
    if (canvas.fill_colors[i] == color) out.push_back(canvas.fill_bounds[i]);
  return out;
}

bool rects_have_overlap(const std::vector<Rect>& rects) {
  for (size_t i = 0; i < rects.size(); ++i)
    for (size_t j = i + 1; j < rects.size(); ++j)
      if (!rects[i].intersected(rects[j]).is_empty()) return true;
  return false;
}

double linear_channel(uint8_t value) {
  const double c = value / 255.0;
  return c <= 0.04045 ? c / 12.92
                      : std::pow((c + 0.055) / 1.055, 2.4);
}

double color_luminance(Color c) {
  return 0.2126 * linear_channel(c.r) + 0.7152 * linear_channel(c.g) +
         0.0722 * linear_channel(c.b);
}

Color composite_over(Color top, Color bottom) {
  const double a = top.a / 255.0;
  auto channel = [&](uint8_t t, uint8_t b) {
    return static_cast<uint8_t>(top.a == 255
                                    ? t
                                    : static_cast<double>(t) * a +
                                          static_cast<double>(b) * (1.0 - a) +
                                          0.5);
  };
  return Color::rgb(channel(top.r, bottom.r), channel(top.g, bottom.g),
                    channel(top.b, bottom.b));
}

double contrast_ratio(Color a, Color b) {
  const double la = color_luminance(a);
  const double lb = color_luminance(b);
  const double hi = std::max(la, lb);
  const double lo = std::min(la, lb);
  return (hi + 0.05) / (lo + 0.05);
}

class CountingTextMeasurer final : public TextMeasurer {
 public:
  float measure(std::string_view utf8, const FontSpec& font) override {
    ++calls;
    bytes += utf8.size();
    return utf8.size() * font.size * 0.5f;
  }
  float line_height(const FontSpec& font) override {
    return font.size * 1.2f;
  }
  void reset() {
    calls = 0;
    bytes = 0;
  }
  size_t calls = 0;
  size_t bytes = 0;
};

class ScopedTextMeasurer final {
 public:
  explicit ScopedTextMeasurer(TextMeasurer* measurer) {
    set_ui_text_measurer(measurer);
  }
  ~ScopedTextMeasurer() { set_ui_text_measurer(nullptr); }
  ScopedTextMeasurer(const ScopedTextMeasurer&) = delete;
  ScopedTextMeasurer& operator=(const ScopedTextMeasurer&) = delete;
};

class FakeClipboard final : public Clipboard {
 public:
  std::string data;
  void set_text(std::string_view utf8) override { data = utf8; }
  std::string get_text() override { return data; }
  bool has_text() override { return !data.empty(); }
};

class ProbeView final : public View {
 public:
  int paints = 0;
  void on_paint(Canvas&) override { ++paints; }
};

class SolidFillView final : public View {
 public:
  explicit SolidFillView(Color color) : color_(color) {}
  void set_color(Color color) { color_ = color; }
  void on_paint(Canvas& canvas) override {
    const Size s = size();
    canvas.fill_rect({0, 0, s.w, s.h}, color_);
  }

 private:
  Color color_;
};

MouseEvent mouse(MouseKind kind, float x, float y,
                 MouseButton btn = MouseButton::None, int click_count = 0) {
  return {kind, {x, y}, btn, 0, click_count};
}

KeyEvent key_down(uint32_t vk, bool ctrl = false, bool shift = false,
                  bool accel = false) {
  return {KeyKind::Down, 0, vk, ctrl, false, shift, accel};
}

KeyEvent key_up(uint32_t vk, bool shift = false) {
  return {KeyKind::Up, 0, vk, false, false, shift, false};
}
KeyEvent key_repeat_down(uint32_t vk) {
  KeyEvent e = key_down(vk);
  e.repeat = true;
  return e;
}
KeyEvent char_key(char32_t ch) { return {KeyKind::Char, ch, 0, false, false, false}; }
void press_key(RootView& root, uint32_t vk, char32_t ch = 0) {
  root.dispatch_key(key_down(vk));
  if (ch != 0) root.dispatch_key(char_key(ch));
  root.dispatch_key(key_up(vk));
}
void press_char(RootView& root, char32_t ch) {
  uint32_t vk = ch;
  bool shift = false;
  if (ch >= 'a' && ch <= 'z') {
    vk = ch - ('a' - 'A');
  } else if (ch >= 'A' && ch <= 'Z') {
    shift = true;
  }
  root.dispatch_key({KeyKind::Down, 0, vk, false, false, shift, false});
  root.dispatch_key({KeyKind::Char, ch, 0, false, false, shift, false});
  root.dispatch_key({KeyKind::Up, 0, vk, false, false, shift, false});
}
KeyEvent key_alt(uint32_t vk, bool shift = false) {
  return {KeyKind::Down, 0, vk, false, true, shift, false};
}

// --- View tree: hierarchy, hit-testing, paint dispatch -------------------

void test_view_tree() {
  RootView root;
  root.set_size({800, 600});
  auto* box = root.add_child(std::make_unique<ProbeView>());
  box->set_bounds({10, 10, 100, 100});
  auto* inner = box->add_child(std::make_unique<ProbeView>());
  inner->set_bounds({10, 10, 50, 50});
  auto* hidden = box->add_child(std::make_unique<ProbeView>());
  hidden->set_bounds({70, 70, 30, 30});
  hidden->set_visible(false);

  CHECK(root.hit_test({25, 25}) == inner);
  CHECK(root.hit_test({70, 70}) == box);     // inside box, outside inner
  CHECK(root.hit_test({85, 85}) == box);     // hidden child not hit
  CHECK(root.hit_test({5, 5}) == &root);
  CHECK(root.hit_test({900, 900}) == nullptr);

  NullCanvas canvas;
  root.dispatch_paint(canvas);
  CHECK(static_cast<ProbeView*>(box)->paints == 1);
  CHECK(static_cast<ProbeView*>(inner)->paints == 1);
  CHECK(static_cast<ProbeView*>(hidden)->paints == 0);
  CHECK(canvas.saves == canvas.restores);
  CHECK(canvas.clips == canvas.unclips);

  // Coordinate conversion round-trip.
  Point p = inner->point_to_root({5, 5});
  CHECK(p.x == 25 && p.y == 25);
  Point q = inner->point_from_root(p);
  CHECK(q.x == 5 && q.y == 5);
}

// --- Focus traversal -------------------------------------------------------

struct FocusFixture {
  RootView root;
  TextField* field1;
  TextField* field2;
  Button* button;
  FakeClipboard clip1, clip2;

  FocusFixture() {
    root.set_size({640, 360});
    field1 = static_cast<TextField*>(
        root.add_child(std::make_unique<TextField>()));
    field1->set_bounds({10, 10, 200, 30});
    field1->set_clipboard(&clip1);
    field2 = static_cast<TextField*>(
        root.add_child(std::make_unique<TextField>()));
    field2->set_bounds({10, 50, 200, 30});
    field2->set_clipboard(&clip2);
    button = static_cast<Button*>(
        root.add_child(std::make_unique<Button>("OK")));
    button->set_bounds({10, 90, 80, 28});
  }
};

void test_focus_traversal() {
  FocusFixture f;
  CHECK(f.root.focused() == nullptr);
  f.root.dispatch_key(key_down(kKeyTab));
  CHECK(f.root.focused() == f.field1);
  f.root.dispatch_key(key_down(kKeyTab));
  CHECK(f.root.focused() == f.field2);
  f.root.dispatch_key(key_down(kKeyTab));
  CHECK(f.root.focused() == f.button);
  f.root.dispatch_key(key_down(kKeyTab));  // wraps
  CHECK(f.root.focused() == f.field1);
  f.root.dispatch_key(key_down(kKeyTab, false, true));  // shift+tab wraps back
  CHECK(f.root.focused() == f.button);

  // Disabled button is skipped.
  f.button->set_enabled(false);
  f.root.set_focus(f.field2);
  f.root.dispatch_key(key_down(kKeyTab));
  CHECK(f.root.focused() == f.field1);
}

void test_focus_click_rules() {
  FocusFixture f;
  // Click on a TextField focuses it.
  f.root.dispatch_mouse(mouse(MouseKind::Down, 20, 60, MouseButton::Left));
  f.root.dispatch_mouse(mouse(MouseKind::Up, 20, 60, MouseButton::Left));
  CHECK(f.root.focused() == f.field2);
  // Click on a Button clears focus instead of taking it.
  f.root.dispatch_mouse(mouse(MouseKind::Down, 20, 100, MouseButton::Left));
  f.root.dispatch_mouse(mouse(MouseKind::Up, 20, 100, MouseButton::Left));
  CHECK(f.root.focused() == nullptr);
}

// --- Button -----------------------------------------------------------------

void test_button_mouse() {
  FocusFixture f;
  int clicks = 0;
  f.button->set_on_click([&] { ++clicks; });

  // Press + release inside: click.
  f.root.dispatch_mouse(mouse(MouseKind::Down, 20, 100, MouseButton::Left));
  f.root.dispatch_mouse(mouse(MouseKind::Up, 20, 100, MouseButton::Left));
  CHECK(clicks == 1);

  // Press inside, drag off (implicit grab keeps the target), release outside:
  // no click.
  f.root.dispatch_mouse(mouse(MouseKind::Down, 20, 100, MouseButton::Left));
  f.root.dispatch_mouse(mouse(MouseKind::Move, 400, 300));
  f.root.dispatch_mouse(mouse(MouseKind::Up, 400, 300, MouseButton::Left));
  CHECK(clicks == 1);

  // Disabled: no click.
  f.button->set_enabled(false);
  f.root.dispatch_mouse(mouse(MouseKind::Down, 20, 100, MouseButton::Left));
  f.root.dispatch_mouse(mouse(MouseKind::Up, 20, 100, MouseButton::Left));
  CHECK(clicks == 1);
}

void test_button_keyboard() {
  FocusFixture f;
  int clicks = 0;
  f.button->set_on_click([&] { ++clicks; });
  f.root.set_focus(f.button);
  f.root.dispatch_key(key_down(kKeyEnter));
  CHECK(clicks == 1);
  f.root.dispatch_key(key_down(kKeySpace));
  CHECK(clicks == 2);
  // A Char event for space (typing) must not activate the button.
  f.root.dispatch_key(char_key(' '));
  CHECK(clicks == 2);
  f.button->set_enabled(false);
  f.root.dispatch_key(key_down(kKeyEnter));
  CHECK(clicks == 2);
}

void test_button_preferred_size() {
  Theme::Scope theme(classic_modern_theme());
  const float old_scale = ui_scale();
  const FontSpec font{12};
  constexpr float kPadX = 12.0f;
  constexpr float kPadY = 5.0f;
  constexpr float kBaselineFactor = 0.35f;
  auto close_to = [](float a, float b) {
    return std::fabs(a - b) <= 0.02f;
  };
  auto expected_size = [&](const std::string& label) -> Size {
    if (label.empty()) return {2.0f * kPadX, 2.0f * kPadY};
    return {measure_ui_text(label, font) + 2.0f * kPadX,
            ui_line_height(font) + 2.0f * kPadY};
  };

  const std::vector<std::string> labels = {
      "OK", "A much longer button label", "", "Größe", "Настройки", "保存"};
  for (float scale : {1.0f, 1.25f, 2.0f}) {
    set_ui_scale(scale);
    for (const std::string& label : labels) {
      Button button("Before paint");
      const Size before = button.preferred_size();
      const Size expected_before = expected_size("Before paint");
      CHECK(close_to(before.w, expected_before.w));
      CHECK(close_to(before.h, expected_before.h));

      button.set_label(label);
      const Size after_label = button.preferred_size();
      const Size expected = expected_size(label);
      CHECK(close_to(after_label.w, expected.w));
      CHECK(close_to(after_label.h, expected.h));

      button.set_bounds({0.0f, 0.0f, 120.0f, 28.0f});
      NullCanvas paint_canvas;
      button.paint_tree(paint_canvas);
      const Size after_paint = button.preferred_size();
      CHECK(close_to(after_paint.w, expected.w));
      CHECK(close_to(after_paint.h, expected.h));

      button.set_label(label + " changed");
      const Size after_change = button.preferred_size();
      const Size expected_change = expected_size(label + " changed");
      CHECK(close_to(after_change.w, expected_change.w));
      CHECK(close_to(after_change.h, expected_change.h));
    }
  }

  for (float scale : {1.0f, 1.25f, 2.0f}) {
    set_ui_scale(scale);
    RootView root;
    root.set_size({400.0f, 120.0f});
    auto* button = root.add_child(std::make_unique<Button>("OK"));
    const Size expected = expected_size("OK");
    button->set_bounds({0.0f, 0.0f, expected.w, expected.h});
    CHECK(close_to(button->preferred_size().w, expected.w));
    CHECK(close_to(button->preferred_size().h, expected.h));

    button->set_default(true);
    CHECK(close_to(button->preferred_size().w, expected.w));
    CHECK(close_to(button->preferred_size().h, expected.h));

    CHECK(button->on_mouse(mouse(MouseKind::Move, 4.0f, 4.0f)));
    CHECK(close_to(button->preferred_size().w, expected.w));
    CHECK(close_to(button->preferred_size().h, expected.h));

    button->set_enabled(false);
    CHECK(close_to(button->preferred_size().w, expected.w));
    CHECK(close_to(button->preferred_size().h, expected.h));

    button->set_enabled(true);
    root.set_focus(button);
    CHECK(root.focused() == button);
    CHECK(close_to(button->preferred_size().w, expected.w));
    CHECK(close_to(button->preferred_size().h, expected.h));
  }

  class RingCanvas final : public Canvas {
   public:
    std::vector<Rect> dots;
    std::vector<std::string> texts;
    std::vector<Point> origins;
    void fill_rect(const Rect& r, Color) override {
      if (std::fabs(r.w - 1.0f) <= 0.01f && std::fabs(r.h - 1.0f) <= 0.01f)
        dots.push_back(r);
    }
    void stroke_rect(const Rect&, Color, float) override {}
    void fill_rounded_rect(const Rect&, float, Color) override {}
    void stroke_line(Point, Point, Color, float) override {}
    void draw_text(std::string_view s, Point origin, const FontSpec&,
                   Color) override {
      texts.emplace_back(s);
      origins.push_back(origin);
    }
    float measure_text(std::string_view s, const FontSpec& f) override {
      return measure_ui_text(s, f);
    }
    float line_height(const FontSpec& f) override {
      return ui_line_height(f);
    }
    void draw_image(const Image&, const Rect&) override {}
    void push_clip(const Rect&) override {}
    void pop_clip() override {}
    void save() override {}
    void restore() override {}
    void translate(Point) override {}
  };

  RootView root;
  root.set_size({500.0f, 160.0f});
  auto* focused = root.add_child(std::make_unique<Button>("Server monitoring"));
  root.set_focus(focused);
  const std::string ring_label = "Server monitoring";
  for (float scale : {1.0f, 1.25f, 2.0f}) {
    set_ui_scale(scale);
    const Size size = focused->preferred_size();
    focused->set_bounds({0.0f, 0.0f, size.w, size.h});
    RingCanvas canvas;
    focused->paint_tree(canvas);
    CHECK(canvas.texts.size() == 1 && canvas.texts[0] == ring_label);
    CHECK(!canvas.dots.empty());
    if (canvas.texts.size() != 1 || canvas.dots.empty()) continue;
    Rect ring = canvas.dots[0];
    for (const Rect& dot : canvas.dots) {
      const float x0 = std::min(ring.x, dot.x);
      const float y0 = std::min(ring.y, dot.y);
      const float x1 = std::max(ring.right(), dot.right());
      const float y1 = std::max(ring.bottom(), dot.bottom());
      ring = {x0, y0, x1 - x0, y1 - y0};
    }
    const Point origin = canvas.origins[0];
    const float label_w = measure_ui_text(ring_label, font);
    const float line_h = ui_line_height(font);
    const float label_left = origin.x;
    const float label_right = origin.x + label_w;
    const float line_top =
        origin.y - line_h * 0.5f - font.size * kBaselineFactor;
    const float line_bottom = line_top + line_h;
    constexpr float kClearance = 0.2f;
    CHECK(label_left > ring.x + 1.0f + kClearance);
    CHECK(label_right < ring.right() - 1.0f - kClearance);
    CHECK(line_top > ring.y + 1.0f + kClearance);
    CHECK(line_bottom < ring.bottom() - 1.0f - kClearance);
  }
  set_ui_scale(old_scale);
}

// --- TextField ---------------------------------------------------------------

void test_icon_button() {
  RootView root;
  root.set_size({200, 80});
  auto* button = root.add_child(
      std::make_unique<IconButton>(ButtonIcon::Search, "Scan keys"));
  button->set_bounds({10, 10, 30, 28});
  int clicks = 0;
  button->set_on_click([&] { ++clicks; });
  bool hover = false;
  button->set_on_hover([&](bool value) { hover = value; });
  CHECK(button->a11y_exposed());
  CHECK(button->a11y_role() == a11y::Role::Button);
  CHECK(button->a11y_name() == "Scan keys");
  root.layout();
  NullCanvas canvas;
  root.dispatch_paint(canvas);
  CHECK(canvas.strokes > 0);

  root.dispatch_mouse(mouse(MouseKind::Move, 20, 20));
  CHECK(hover);
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 20, MouseButton::Left));
  CHECK(clicks == 0);
  root.dispatch_mouse(mouse(MouseKind::Up, 20, 20, MouseButton::Left));
  CHECK(clicks == 1);
  root.dispatch_mouse(mouse(MouseKind::Leave, 20, 20));
  CHECK(!hover);

  root.set_focus(button);
  root.dispatch_key(key_down(kKeySpace));
  CHECK(clicks == 2);
  root.dispatch_key(key_down(kKeyEnter));
  CHECK(clicks == 3);

  button->set_icon(ButtonIcon::Refresh);
  CHECK(button->icon() == ButtonIcon::Refresh);
  button->set_accessible_name("Refresh keys");
  CHECK(button->a11y_name() == "Refresh keys");
  button->set_enabled(false);
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 20, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 20, 20, MouseButton::Left));
  CHECK(clicks == 3);
  root.dispatch_key(key_down(kKeySpace));
  CHECK(clicks == 3);
}

void test_textfield_editing() {
  FocusFixture f;
  TextField& tf = *f.field1;
  f.root.set_focus(&tf);

  f.root.dispatch_key(char_key('a'));
  f.root.dispatch_key(char_key('b'));
  CHECK(tf.text() == "ab");
  f.root.dispatch_key(key_down(kKeyLeft));
  f.root.dispatch_key(char_key('x'));
  CHECK(tf.text() == "axb");
  f.root.dispatch_key(key_down(kKeyHome));
  f.root.dispatch_key(char_key(0xE9));  // é, multi-byte
  CHECK(tf.text() == "\xc3\xa9" "axb");
  f.root.dispatch_key(key_down(kKeyBackspace));  // deletes the whole é
  CHECK(tf.text() == "axb");
  f.root.dispatch_key(key_down(kKeyEnd));
  f.root.dispatch_key(key_down(kKeyBackspace));
  CHECK(tf.text() == "ax");
  f.root.dispatch_key(key_down(kKeyHome));
  f.root.dispatch_key(key_down(kKeyDelete));
  CHECK(tf.text() == "x");
  // Enter submits.
  std::string submitted;
  tf.set_on_submit([&](const std::string& t) { submitted = t; });
  f.root.dispatch_key(key_down(kKeyEnter));
  CHECK(submitted == "x");
  // Tab is not eaten by the field (focus traversal).
  f.root.dispatch_key(key_down(kKeyTab));
  CHECK(f.root.focused() == f.field2);
}

void test_private_use_chars_type_in_text_widgets() {
  const std::string expected = "\xEF\x9C\x80" "\xEF\xA3\xBF";
  RootView root;
  root.set_size({320, 160});
  auto* field = root.add_child(std::make_unique<TextField>());
  field->set_bounds({10, 10, 160, 28});
  root.set_focus(field);
  root.dispatch_key(char_key(0xF700));
  root.dispatch_key(char_key(0xF8FF));
  CHECK(field->text() == expected);

  auto* area = root.add_child(std::make_unique<TextArea>());
  area->set_bounds({10, 50, 160, 60});
  root.set_focus(area);
  root.dispatch_key(char_key(0xF700));
  root.dispatch_key(char_key(0xF8FF));
  CHECK(area->text() == expected);
}

void test_textfield_selection_clipboard() {
  FocusFixture f;
  TextField& tf = *f.field1;
  tf.set_text("hello");
  f.root.set_focus(&tf);
  f.root.dispatch_key(key_down(kKeyEnd));
  f.root.dispatch_key(key_down(kKeyLeft, false, true));
  f.root.dispatch_key(key_down(kKeyLeft, false, true));
  CHECK(tf.selection().begin == 3 && tf.selection().end == 5);

  // Shortcuts fire on the accel modifier — macOS style (accel alone) and
  // win32/X11 style (ctrl+accel together). A bare ctrl chord (physical
  // Ctrl on macOS) must not fire.
  f.root.dispatch_key(key_down('C', false, false, true));
  CHECK(f.clip1.data == "lo");
  f.clip1.data.clear();
  f.root.dispatch_key(key_down('C', true));
  CHECK(f.clip1.data.empty());
  f.root.dispatch_key(key_down('C', true, false, true));
  CHECK(f.clip1.data == "lo");

  f.root.dispatch_key(key_down('X', false, false, true));
  CHECK(tf.text() == "hel");
  CHECK(tf.selection().begin == tf.selection().end);

  f.root.dispatch_key(key_down('V', false, false, true));
  CHECK(tf.text() == "hello");

  f.root.dispatch_key(key_down('A', false, false, true));
  CHECK(tf.selection().begin == 0 && tf.selection().end == 5);
  f.root.dispatch_key(char_key('z'));  // replaces selection
  CHECK(tf.text() == "z");
  CHECK(tf.caret() == 1);

  // Paste flattens to the first line.
  f.clip1.data = "one\ntwo";
  f.root.dispatch_key(key_down('A', false, false, true));
  f.root.dispatch_key(key_down('V', false, false, true));
  CHECK(tf.text() == "one");

  // Editing consumes only its own chords; host shortcuts can propagate.
  CHECK(!f.root.dispatch_key(key_down('T', true, false, true)));
  CHECK(tf.text() == "one");
  CHECK(f.root.dispatch_key(key_down('A', false, false, true)));
}

void test_textfield_password_masking() {
  FocusFixture f;
  TextField& tf = *f.field1;
  tf.set_text("s3cret");
  tf.set_password(true);
  CHECK(tf.password());
  CHECK(tf.text() == "s3cret");
  f.root.set_focus(&tf);

  NullCanvas canvas;
  f.root.dispatch_paint(canvas);
  bool leaked = false;
  for (const std::string& drawn : canvas.texts) {
    if (drawn.find("s3cret") != std::string::npos) leaked = true;
  }
  CHECK(canvas.rounded_rects >= 6);  // one bullet dot per hidden byte
  CHECK(!leaked);
  auto mask_dots = [](const NullCanvas& c) {
    std::vector<Rect> dots;
    for (const Rect& r : c.rounded_bounds)
      if (std::fabs(r.w - 4.0f) < 0.01f && std::fabs(r.h - 4.0f) < 0.01f)
        dots.push_back(r);
    return dots;
  };
  auto dots = mask_dots(canvas);
  CHECK(dots.size() == 6);
  bool uniform_pitch = dots.size() >= 2;
  for (size_t i = 1; i < dots.size(); ++i) {
    if (std::fabs((dots[i].x - dots[i - 1].x) -
                  (dots[1].x - dots[0].x)) > 0.01f ||
        std::fabs(dots[i].y - dots[0].y) > 0.01f) {
      uniform_pitch = false;
    }
  }
  CHECK(uniform_pitch);

  // Copy and cut are blocked in password mode.
  f.root.dispatch_key(key_down('A', false, false, true));
  f.root.dispatch_key(key_down('C', false, false, true));
  CHECK(f.clip1.data.empty());
  f.root.dispatch_key(key_down('X', false, false, true));
  CHECK(tf.text() == "s3cret");
  CHECK(f.clip1.data.empty());

  // The accessibility value does not expose the secret.
  a11y::Node tree = a11y::snapshot(f.root);
  for (const a11y::Node& node : tree.children) {
    if (node.role == a11y::Role::TextField) CHECK(node.value.empty());
  }

  // While masked, typing still edits the real value.
  tf.set_text("ab");
  f.root.dispatch_key(key_down(kKeyEnd));
  f.root.dispatch_key(char_key('c'));
  CHECK(tf.text() == "abc");

  // Multi-byte codepoints get one dot each, still on a uniform pitch.
  tf.set_text("\xc3\xa9\xc3\xa9");
  canvas.rounded_bounds.clear();
  f.root.dispatch_paint(canvas);
  auto utf8_dots = mask_dots(canvas);
  CHECK(utf8_dots.size() == 2);
  if (utf8_dots.size() == 2) {
    CHECK(std::fabs((utf8_dots[1].x - utf8_dots[0].x) -
                    (dots.size() >= 2 ? dots[1].x - dots[0].x : 0.0f)) <
          0.01f);
  }

  tf.set_text("abc");
  tf.set_password(false);
  canvas.texts.clear();
  f.root.dispatch_paint(canvas);
  bool visible = false;
  for (const std::string& drawn : canvas.texts)
    if (drawn == "abc") visible = true;
  CHECK(visible);
}

void test_textfield_mouse_selection() {
  FocusFixture f;
  TextField& tf = *f.field1;
  tf.set_text("drag me");
  // Click at the field's right edge (past the text end) -> caret at end;
  // drag to far left -> selects back to the start.
  f.root.dispatch_mouse(mouse(MouseKind::Down, 200, 20, MouseButton::Left));
  CHECK(f.root.focused() == &tf);
  CHECK(tf.caret() == tf.text().size());
  f.root.dispatch_mouse(mouse(MouseKind::Move, -50, 20));  // grab: still ours
  f.root.dispatch_mouse(mouse(MouseKind::Up, -50, 20, MouseButton::Left));
  CHECK(tf.selection().begin == 0);
  CHECK(tf.selection().end == tf.text().size());
}

void test_text_edit_model() {
  TextEditModel model;
  CHECK(model.text().empty());
  CHECK(model.caret() == 0 && model.anchor() == 0);
  CHECK(model.insert_text("abc", true));
  CHECK(model.text() == "abc" && model.caret() == 3);
  CHECK(model.undo());
  CHECK(model.text().empty());
  CHECK(!model.can_undo());
  CHECK(model.can_redo());
  CHECK(model.redo());
  CHECK(model.text() == "abc");

  // Consecutive typing coalesces; caret movement breaks the group.
  model.set_text("");
  model.insert_text("a", true);
  model.insert_text("b", true);
  model.insert_text("c", true);
  CHECK(model.text() == "abc");
  CHECK(model.undo());
  CHECK(model.text().empty());
  model.set_text("");
  model.insert_text("a", true);
  model.insert_text("b", true);
  model.set_caret(1);
  model.insert_text("X", true);
  CHECK(model.text() == "aXb");
  CHECK(model.undo());
  CHECK(model.text() == "ab");

  // Consecutive backspace coalesces.
  model.set_text("abcd");
  model.set_caret(4);
  CHECK(model.backspace());
  CHECK(model.backspace());
  CHECK(model.text() == "ab");
  CHECK(model.undo());
  CHECK(model.text() == "abcd");

  // Bounded history.
  model.set_text("");
  for (int i = 0; i < 300; ++i) model.insert_text("x", false);
  size_t undos = 0;
  while (model.can_undo() && model.undo()) ++undos;
  CHECK(undos > 0 && undos <= 128);

  // Grapheme, word and hard-line helpers.
  const std::string combining = "e\xCC\x81";
  model.set_text(combining);
  CHECK(model.next_grapheme(0) == combining.size());
  CHECK(model.prev_grapheme(combining.size()) == 0);
  const std::string family = "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9";
  model.set_text(family);
  CHECK(model.next_grapheme(0) == family.size());
  CHECK(model.prev_grapheme(family.size()) == 0);
  const std::string bad = "a\xFF" "b";
  model.set_text(bad);
  CHECK(model.next_grapheme(0) == 1);
  CHECK(model.next_grapheme(1) == 2);
  CHECK(model.next_grapheme(2) == 3);
  model.set_text("one two\nthree");
  CHECK(model.next_word(0) == 4);
  CHECK(model.prev_word(5) == 4);
  CHECK(model.prev_word(4) == 0);
  CHECK(model.line_start(8) == 8);
  CHECK(model.line_end(0) == 7);
  CHECK(model.line_start(3) == 0);
  CHECK(model.line_end(8) == 13);
}

struct TextAreaFixture {
  RootView root;
  TextArea* area = nullptr;
  FakeClipboard clip;

  TextAreaFixture() {
    root.set_size({400, 300});
    area = root.add_child(std::make_unique<TextArea>());
    area->set_bounds({0, 0, 300, 150});
    area->set_clipboard(&clip);
    root.set_focus(area);
  }
};

void test_text_area_editing_and_history() {
  TextAreaFixture f;
  TextArea& area = *f.area;
  CHECK(area.text().empty());
  CHECK(area.caret() == 0);
  CHECK(area.selection().begin == 0 && area.selection().end == 0);

  for (char ch : std::string("abc")) {
    f.root.dispatch_key(char_key(static_cast<unsigned char>(ch)));
  }
  CHECK(area.text() == "abc");
  CHECK(area.caret() == 3);
  f.root.dispatch_key(key_down(kKeyEnter));
  CHECK(area.text() == "abc\n");
  f.root.dispatch_key(char_key('d'));
  CHECK(area.text() == "abc\nd");

  // Paste normalizes CRLF and CR to LF.
  f.clip.data = "one\r\ntwo\rthree\n";
  f.root.dispatch_key(key_down('V', false, false, true));
  CHECK(area.text() == "abc\ndone\ntwo\nthree\n");
  CHECK(area.caret() == area.text().size());

  // Selection, copy, cut, select all.
  f.root.dispatch_key(key_down('A', false, false, true));
  CHECK(area.selection().begin == 0 &&
        area.selection().end == area.text().size());
  f.root.dispatch_key(key_down('C', false, false, true));
  CHECK(f.clip.data == area.text());
  f.root.dispatch_key(key_down('X', false, false, true));
  CHECK(area.text().empty());
  f.clip.data = "xy";
  f.root.dispatch_key(key_down('V', false, false, true));
  CHECK(area.text() == "xy");

  // Enter / Shift+Enter behavior is selectable and submit keeps text.
  std::string submitted;
  std::string text_at_submit;
  area.set_on_submit([&](const std::string& t) {
    submitted = t;
    text_at_submit = area.text();
  });
  area.set_submit_on_enter(false);
  f.root.dispatch_key(key_down(kKeyEnter, false, false, false));
  CHECK(submitted.empty());
  CHECK(area.text() == "xy\n");
  f.root.dispatch_key(key_down(kKeyEnter, false, true, false));
  CHECK(submitted == "xy\n");
  CHECK(text_at_submit == "xy\n");
  CHECK(area.text() == "xy\n");

  area.set_submit_on_enter(true);
  submitted.clear();
  f.root.dispatch_key(key_down(kKeyEnter, false, true, false));
  CHECK(submitted.empty());
  CHECK(area.text() == "xy\n\n");
  f.root.dispatch_key(key_down(kKeyEnter, false, false, false));
  CHECK(submitted == "xy\n\n");
  CHECK(area.text() == "xy\n\n");

  // Undo/redo with grouped typing.
  area.set_text("");
  for (char ch : std::string("abc")) {
    f.root.dispatch_key(char_key(static_cast<unsigned char>(ch)));
  }
  CHECK(area.text() == "abc");
  f.root.dispatch_key(key_down('Z', false, false, true));
  CHECK(area.text().empty());
  f.root.dispatch_key(key_down('Y', false, false, true));
  CHECK(area.text() == "abc");

  f.root.dispatch_key(key_down('Z', false, false, true));
  f.root.dispatch_key(char_key('a'));
  f.root.dispatch_key(char_key('b'));
  f.root.dispatch_key(key_down(kKeyLeft));
  f.root.dispatch_key(char_key('X'));
  CHECK(area.text() == "aXb");
  f.root.dispatch_key(key_down('Z', false, false, true));
  CHECK(area.text() == "ab");

  // Key hook sees keys before the control and can consume them.
  area.set_text("ab\ncd");
  f.root.dispatch_key(key_down(kKeyHome, false, false, true));
  f.root.dispatch_key(key_down(kKeyRight));
  f.root.dispatch_key(key_down(kKeyRight));
  CHECK(area.caret() == 2);
  int seen = 0;
  bool consume = true;
  area.set_key_hook([&](const KeyEvent& e) {
    ++seen;
    if (e.kind == KeyKind::Down && (e.vk == kKeyUp || e.vk == kKeyTab ||
                                    e.vk == kKeyEscape)) {
      return consume;
    }
    if (e.kind == KeyKind::Down && e.vk == kKeyEnter) return consume;
    return false;
  });
  f.root.dispatch_key(key_down(kKeyUp));
  CHECK(area.caret() == 2);
  f.root.dispatch_key(key_down(kKeyTab));
  CHECK(f.root.focused() == &area);
  f.root.dispatch_key(key_down(kKeyEnter));
  CHECK(area.text() == "ab\ncd");
  consume = false;
  f.root.dispatch_key(key_down(kKeyUp));
  CHECK(area.caret() < 2);
  area.set_key_hook({});
  CHECK(seen >= 3);
}

void test_text_area_replace_and_set_caret() {
  TextAreaFixture f;
  TextArea& area = *f.area;
  area.set_bounds({0, 0, 200, 60});
  area.set_min_lines(1);
  area.set_max_lines(3);
  int changes = 0;
  std::string changed;
  area.set_on_changed([&](const std::string& text) {
    ++changes;
    changed = text;
  });

  area.set_text("hello world");
  CHECK(area.caret() == area.text().size());
  CHECK(area.selection().begin == area.text().size() &&
        area.selection().end == area.text().size());

  changes = 0;
  CHECK(area.replace({0, 4}, "HI"));
  CHECK(area.text() == "HIo world");
  CHECK(area.caret() == 2);
  CHECK(area.selection().begin == 2 && area.selection().end == 2);
  CHECK(changes == 1);
  CHECK(changed == "HIo world");
  area.undo();
  CHECK(area.text() == "hello world");
  CHECK(area.caret() == area.text().size());
  area.redo();
  CHECK(area.text() == "HIo world");
  CHECK(area.caret() == 2);

  area.set_caret(0);
  changes = 0;
  CHECK(area.replace({0, 0}, "a\r\nb\rc"));
  CHECK(area.text() == "a\nb\ncHIo world");
  CHECK(area.caret() == 5);
  CHECK(changes == 1);
  CHECK(changed == "a\nb\ncHIo world");

  area.set_text("abc");
  changes = 0;
  CHECK(area.replace({3, 1}, "X"));
  CHECK(area.text() == "aX");
  CHECK(area.caret() == 2);
  CHECK(changes == 1);

  area.set_text("abc");
  CHECK(area.replace({99, 100}, "!"));
  CHECK(area.text() == "abc!");
  CHECK(area.caret() == 4);

  area.set_text("a\xC3\xA9" "b");
  CHECK(area.replace({2, 3}, "e"));
  CHECK(area.text() == "aeb");
  CHECK(area.caret() == 2);

  area.set_text("abc");
  changes = 0;
  CHECK(!area.replace({1, 1}, ""));
  CHECK(area.text() == "abc");
  CHECK(changes == 0);

  area.set_text("abcd");
  changes = 0;
  CHECK(area.replace({1, 3}, ""));
  CHECK(area.text() == "ad");
  CHECK(area.caret() == 1);
  CHECK(changes == 1);
  area.undo();
  CHECK(area.text() == "abcd");
  CHECK(area.caret() == 4);

  area.set_text("hello");
  changes = 0;
  area.set_caret(5);
  area.ime_composition_begin();
  IMEComposition comp;
  comp.text = "ni";
  comp.caret = 2;
  area.ime_composition_update(comp);
  CHECK(area.ime_composing());
  CHECK(area.replace({0, 5}, "bye"));
  CHECK(!area.ime_composing());
  CHECK(area.text() == "bye");
  CHECK(area.caret() == 3);
  CHECK(changes == 1);
  area.undo();
  CHECK(area.text() == "hello");

  area.set_text("ab");
  area.set_caret(2);
  f.root.dispatch_key(char_key('c'));
  f.root.dispatch_key(char_key('d'));
  CHECK(area.text() == "abcd");
  CHECK(area.replace({0, 1}, "Z"));
  CHECK(area.text() == "Zbcd");
  area.undo();
  CHECK(area.text() == "abcd");
  area.undo();
  CHECK(area.text() == "ab");

  area.set_text("start");
  area.set_caret(0);
  CHECK(area.scroll_offset() == 0);
  CHECK(area.replace({0, 0}, "\n\n\n\n\n\n\n\n\n\nEND"));
  CHECK(area.caret() > 0);
  CHECK(area.scroll_offset() > 0);
  const Rect caret_rect = area.ime_caret_rect();
  CHECK(caret_rect.y >= -1.0f);
  CHECK(caret_rect.y + caret_rect.h <= area.size().h + 1.0f);

  changes = 0;
  area.set_text("one\ntwo\nthree\nfour\nfive");
  CHECK(area.caret() == area.text().size());
  area.set_caret(0);
  CHECK(area.caret() == 0);
  CHECK(area.selection().begin == 0 && area.selection().end == 0);
  CHECK(area.scroll_offset() == 0);
  CHECK(changes == 0);
  area.set_caret(area.text().size());
  CHECK(area.caret() == area.text().size());
  CHECK(area.scroll_offset() > 0);
  CHECK(changes == 0);
  area.set_caret(2, true);
  CHECK(area.caret() == 2);
  CHECK(area.selection().begin == 2 &&
        area.selection().end == area.text().size());
  CHECK(changes == 0);
  area.set_caret(999);
  CHECK(area.caret() == area.text().size());
  CHECK(area.selection().begin == area.text().size() &&
        area.selection().end == area.text().size());

  area.set_text("e\xCC\x81x");
  area.set_caret(2);
  CHECK(area.caret() == 0);
  area.set_caret(3);
  CHECK(area.caret() == 3);
}

void test_text_field_replace_set_caret_and_set_text_caret() {
  RootView root;
  root.set_size({300, 100});
  auto* field = root.add_child(std::make_unique<TextField>());
  field->set_bounds({0, 0, 120, 30});
  root.set_focus(field);
  int changes = 0;
  std::string changed;
  field->set_on_changed([&](const std::string& text) {
    ++changes;
    changed = text;
  });

  field->set_text("hello world");
  CHECK(field->caret() == field->text().size());
  CHECK(field->selection().begin == field->text().size() &&
        field->selection().end == field->text().size());

  changes = 0;
  CHECK(field->replace({0, 5}, "hi"));
  CHECK(field->text() == "hi world");
  CHECK(field->caret() == 2);
  CHECK(field->selection().begin == 2 && field->selection().end == 2);
  CHECK(changes == 1);
  CHECK(changed == "hi world");
  root.dispatch_key(key_down('Z', false, false, true));
  CHECK(field->text() == "hello world");
  root.dispatch_key(key_down('Z', false, true, true));
  CHECK(field->text() == "hi world");
  CHECK(field->caret() == 2);

  changes = 0;
  field->set_caret(3);
  CHECK(field->caret() == 3);
  CHECK(field->selection().begin == 3 && field->selection().end == 3);
  field->set_caret(0, true);
  CHECK(field->caret() == 0);
  CHECK(field->selection().begin == 0 && field->selection().end == 3);
  CHECK(changes == 0);
  field->set_caret(999);
  CHECK(field->caret() == field->text().size());
  CHECK(field->selection().begin == field->text().size() &&
        field->selection().end == field->text().size());
  CHECK(changes == 0);

  field->set_text("e\xCC\x81x");
  field->set_caret(2);
  CHECK(field->caret() == 0);
  field->set_caret(3);
  CHECK(field->caret() == 3);

  field->set_text("hello");
  changes = 0;
  field->set_caret(5);
  field->ime_composition_begin();
  IMEComposition comp;
  comp.text = "ni";
  comp.caret = 2;
  field->ime_composition_update(comp);
  CHECK(field->ime_composing());
  CHECK(field->replace({0, 5}, "bye"));
  CHECK(!field->ime_composing());
  CHECK(field->text() == "bye");
  CHECK(field->caret() == 3);
  CHECK(changes == 1);

  field->set_text("abcdef");
  field->set_caret(2, true);
  field->set_text("xy");
  CHECK(field->caret() == 2);
  CHECK(field->selection().begin == 2 && field->selection().end == 2);
  changes = 0;
  CHECK(!field->replace({1, 1}, ""));
  CHECK(changes == 0);
}

void test_text_area_utf8_and_navigation() {
  TextAreaFixture f;
  TextArea& area = *f.area;

  // Combining mark cluster.
  const std::string combining = "e\xCC\x81";
  area.set_text(combining);
  f.root.dispatch_key(key_down(kKeyEnd));
  CHECK(area.caret() == combining.size());
  f.root.dispatch_key(key_down(kKeyLeft));
  CHECK(area.caret() == 0);
  f.root.dispatch_key(key_down(kKeyRight));
  CHECK(area.caret() == combining.size());
  f.root.dispatch_key(key_down(kKeyBackspace));
  CHECK(area.text().empty());

  // ZWJ emoji cluster.
  const std::string family = "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9";
  area.set_text(family);
  f.root.dispatch_key(key_down(kKeyEnd));
  CHECK(area.caret() == family.size());
  f.root.dispatch_key(key_down(kKeyLeft));
  CHECK(area.caret() == 0);
  f.root.dispatch_key(key_down(kKeyRight));
  CHECK(area.caret() == family.size());
  f.root.dispatch_key(key_down(kKeyBackspace));
  CHECK(area.text().empty());

  // Invalid UTF-8 byte behaves as a one-byte cluster.
  const std::string bad = "a\xFF" "b";
  area.set_text(bad);
  f.root.dispatch_key(key_down(kKeyHome));
  f.root.dispatch_key(key_down(kKeyRight));
  CHECK(area.caret() == 1);
  f.root.dispatch_key(key_down(kKeyRight));
  CHECK(area.caret() == 2);
  f.root.dispatch_key(key_down(kKeyBackspace));
  CHECK(area.text() == "ab");

  // Empty line, many lines, trailing newline and word movement.
  area.set_text("one two\n\nthree\n");
  f.root.dispatch_key(key_down(kKeyHome, false, false, true));
  CHECK(area.caret() == 0);
  f.root.dispatch_key(key_down(kKeyRight, false, false, false));
  f.root.dispatch_key(key_alt(kKeyRight));
  CHECK(area.caret() == 4);  // start of "two"
  f.root.dispatch_key(key_alt(kKeyLeft));
  CHECK(area.caret() == 0);
  f.root.dispatch_key(key_down(kKeyEnd));
  CHECK(area.caret() == 7);  // end of first visual line caption
  f.root.dispatch_key(key_down(kKeyRight));
  CHECK(area.caret() == 8);  // after newline, empty line
  f.root.dispatch_key(key_down(kKeyDown));
  CHECK(area.caret() == 9);  // start of "three"
  f.root.dispatch_key(key_down(kKeyEnd));
  CHECK(area.caret() == 14);
  f.root.dispatch_key(key_down(kKeyRight));
  f.root.dispatch_key(key_down(kKeyRight));
  CHECK(area.caret() == area.text().size());
  f.root.dispatch_key(key_down(kKeyDown));
  CHECK(area.caret() == area.text().size());
  f.root.dispatch_key(key_down(kKeyUp));
  CHECK(area.caret() == 9);

  // Document start/end with the platform accel modifier.
  f.root.dispatch_key(key_down(kKeyHome, false, false, true));
  CHECK(area.caret() == 0);
  f.root.dispatch_key(key_down(kKeyEnd, false, false, true));
  CHECK(area.caret() == area.text().size());

  // Shift extends selection over grapheme and line movements.
  area.set_text("abc\ndef");
  f.root.dispatch_key(key_down(kKeyHome, false, false, true));
  f.root.dispatch_key(key_down(kKeyRight, false, true));
  f.root.dispatch_key(key_down(kKeyRight, false, true));
  CHECK(area.selection().begin == 0 && area.selection().end == 2);
  f.root.dispatch_key(key_down(kKeyDown, false, true));
  CHECK(area.selection().begin == 0 &&
        area.selection().end >= area.text().size() - 1);

  // Up/Down preserve horizontal position across empty lines and ends.
  area.set_text("abcd\n\nxy");
  f.root.dispatch_key(key_down(kKeyHome, false, false, true));
  f.root.dispatch_key(key_down(kKeyRight));
  f.root.dispatch_key(key_down(kKeyRight));
  CHECK(area.caret() == 2);
  f.root.dispatch_key(key_down(kKeyDown));
  CHECK(area.caret() == 5);  // empty line
  f.root.dispatch_key(key_down(kKeyDown));
  CHECK(area.caret() == 8);  // "xy" end clamped to x of column 2
  f.root.dispatch_key(key_down(kKeyUp));
  CHECK(area.caret() == 5);
  f.root.dispatch_key(key_down(kKeyUp));
  CHECK(area.caret() == 2);
  f.root.dispatch_key(key_down(kKeyDown, false, false, true));
  CHECK(area.caret() == area.text().size());
  f.root.dispatch_key(key_down(kKeyUp, false, false, true));
  CHECK(area.caret() == 0);

  // Page movement uses the viewport height without crashing at ends.
  area.set_bounds({0, 0, 300, 60});
  std::string many;
  for (int i = 0; i < 60; ++i) many += "line " + std::to_string(i) + "\n";
  area.set_text(many);
  f.root.dispatch_key(key_down(kKeyHome, false, false, true));
  CHECK(area.caret() == 0);
  f.root.dispatch_key(key_down(kKeyPageDown));
  CHECK(area.caret() > 0);
  const size_t after_page = area.caret();
  f.root.dispatch_key(key_down(kKeyPageDown));
  CHECK(area.caret() > after_page);
  f.root.dispatch_key(key_down(kKeyPageUp));
  CHECK(area.caret() < area.text().size());
}

void test_text_area_mouse_selection_and_scroll() {
  RootView root;
  root.set_size({400, 300});
  auto* area = root.add_child(std::make_unique<TextArea>());
  area->set_bounds({0, 0, 300, 120});
  FakeClipboard clip;
  area->set_clipboard(&clip);

  // Clicking an empty control focuses it and places the caret.
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 20, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 20, 20, MouseButton::Left));
  CHECK(root.focused() == area);
  CHECK(area->caret() == 0);
  NullCanvas canvas;
  area->on_paint(canvas);
  CHECK(canvas.texts.empty());  // no placeholder set

  area->set_placeholder("Write here");
  area->on_paint(canvas);
  bool placeholder_drawn = false;
  for (const auto& t : canvas.texts)
    if (t.find("Write here") != std::string::npos) placeholder_drawn = true;
  CHECK(placeholder_drawn);

  area->set_enabled(false);
  root.dispatch_key(char_key('x'));
  CHECK(area->text().empty());
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 20, MouseButton::Left));
  CHECK(area->text().empty());
  root.set_focus(area);
  area->set_enabled(true);

  // Click, drag selection, double click word, triple click line.
  const FontSpec font{13};
  const float lh = ui_line_height(font);
  area->set_text("alpha beta gamma\nsecond line");
  const float beta_x =
      10.0f + measure_ui_text("alpha ", font) + 2.0f;
  const float y = 6.0f + lh * 0.5f;
  root.dispatch_mouse(
      mouse(MouseKind::Down, beta_x, y, MouseButton::Left, 1));
  root.dispatch_mouse(mouse(MouseKind::Up, beta_x, y, MouseButton::Left));
  root.dispatch_mouse(
      mouse(MouseKind::Down, beta_x, y, MouseButton::Left, 2));
  root.dispatch_mouse(mouse(MouseKind::Up, beta_x, y, MouseButton::Left));
  CHECK(area->selection().begin == 6 && area->selection().end == 10);
  const std::string text = area->text();
  CHECK(text.substr(area->selection().begin,
                    area->selection().end - area->selection().begin) ==
        "beta");

  const float line2_y = 6.0f + lh * 1.5f;
  root.dispatch_mouse(
      mouse(MouseKind::Down, 30.0f, line2_y, MouseButton::Left, 1));
  root.dispatch_mouse(mouse(MouseKind::Up, 30.0f, line2_y, MouseButton::Left));
  root.dispatch_mouse(
      mouse(MouseKind::Down, 30.0f, line2_y, MouseButton::Left, 2));
  root.dispatch_mouse(mouse(MouseKind::Up, 30.0f, line2_y, MouseButton::Left));
  root.dispatch_mouse(
      mouse(MouseKind::Down, 30.0f, line2_y, MouseButton::Left, 3));
  root.dispatch_mouse(mouse(MouseKind::Up, 30.0f, line2_y, MouseButton::Left));
  CHECK(area->selection().begin == 17 &&
        area->selection().end == text.size());

  root.dispatch_mouse(
      mouse(MouseKind::Down, 10.0f, y, MouseButton::Left, 1));
  root.dispatch_mouse(mouse(MouseKind::Up, 10.0f, y, MouseButton::Left));
  root.dispatch_mouse(
      mouse(MouseKind::Down, 10.0f, y, MouseButton::Left, 2));
  root.dispatch_mouse(mouse(MouseKind::Up, 10.0f, y, MouseButton::Left));
  CHECK(area->selection().begin == 0 && area->selection().end == 5);

  // Drag past the bottom edge selects further and scrolls.
  std::string lines;
  for (int i = 0; i < 40; ++i) lines += "line " + std::to_string(i) + "\n";
  area->set_text(lines);
  root.dispatch_mouse(mouse(MouseKind::Down, 10, y, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Move, 10, 400));
  CHECK(area->scroll_offset() > 0);
  CHECK(area->caret() > 0);
  root.dispatch_mouse(mouse(MouseKind::Up, 10, 400, MouseButton::Left));

  // Wheel scrolls vertically and clamps at the top.
  area->set_bounds({0, 0, 300, 80});
  root.dispatch_mouse({MouseKind::Wheel, {50, 40}, MouseButton::None, -3});
  CHECK(area->scroll_offset() > 0);
  root.dispatch_mouse({MouseKind::Wheel, {50, 40}, MouseButton::None, 99});
  CHECK(area->scroll_offset() == 0);

  // a11y exposes role, value, selection and SetValue action.
  area->set_text("hello");
  area->select_all();
  a11y::Node tree = a11y::snapshot(root);
  const a11y::Node* node = nullptr;
  for (const auto& child : tree.children)
    if (child.role == a11y::Role::TextField) node = &child;
  CHECK(node != nullptr);
  if (node) {
    CHECK(node->value == "hello");
    CHECK(node->has_text_selection && node->selection_start == 0 &&
          node->selection_end == 5);
    CHECK(a11y::has_action(node->actions, a11y::Action::SetValue));
  }
  CHECK(a11y::perform(root, area->a11y_id(), a11y::Action::SetValue,
                      "changed", 0));
  CHECK(area->text() == "changed");
}

void test_click_counter() {
  platform::ClickCounter counter;
  const platform::ClickThresholds thresholds{500, 4.0f, 4.0f};
  auto press_with = [&](uint32_t t, float x, float y, MouseButton button,
                        uintptr_t window,
                        const platform::ClickThresholds& th) {
    return counter.press(t, {x, y}, button, window, th);
  };
  auto press = [&](uint32_t t, float x, float y, MouseButton button,
                   uintptr_t window) {
    return press_with(t, x, y, button, window, thresholds);
  };

  // Single, double, triple and continuing fast clicks.
  CHECK(press(100, 10, 10, MouseButton::Left, 1) == 1);
  CHECK(press(200, 12, 14, MouseButton::Left, 1) == 2);
  CHECK(press(300, 12, 14, MouseButton::Left, 1) == 3);
  CHECK(press(400, 12, 14, MouseButton::Left, 1) == 4);

  // A click after the time window restarts, including at the boundary.
  counter.reset();
  CHECK(press(100, 10, 10, MouseButton::Left, 1) == 1);
  CHECK(press(600, 10, 10, MouseButton::Left, 1) == 2);
  CHECK(press(1101, 10, 10, MouseButton::Left, 1) == 1);

  // Movement is checked per axis against the maximum distance.
  counter.reset();
  CHECK(press(100, 10, 10, MouseButton::Left, 1) == 1);
  CHECK(press(150, 14, 10, MouseButton::Left, 1) == 2);
  CHECK(press(200, 14, 14.01f, MouseButton::Left, 1) == 1);
  counter.reset();
  CHECK(press(100, 10, 10, MouseButton::Left, 1) == 1);
  CHECK(press(150, 14.01f, 10, MouseButton::Left, 1) == 1);

  // A full rectangle, as used for the Win32 metrics, is centered on the
  // first click: width 4 and height 6 give half extents 2 and 3.
  const platform::ClickThresholds rectangle{500, 2.0f, 3.0f};
  counter.reset();
  CHECK(press_with(100, 20, 20, MouseButton::Left, 7, rectangle) == 1);
  CHECK(press_with(150, 22, 23, MouseButton::Left, 7, rectangle) == 2);
  CHECK(press_with(200, 22, 23, MouseButton::Left, 7, rectangle) == 3);
  counter.reset();
  CHECK(press_with(100, 20, 20, MouseButton::Left, 7, rectangle) == 1);
  CHECK(press_with(150, 23, 20, MouseButton::Left, 7, rectangle) == 1);

  // Another button or window starts a new sequence.
  counter.reset();
  CHECK(press(100, 10, 10, MouseButton::Left, 1) == 1);
  CHECK(press(150, 10, 10, MouseButton::Right, 1) == 1);
  CHECK(press(200, 10, 10, MouseButton::Right, 1) == 2);
  CHECK(press(250, 10, 10, MouseButton::Right, 2) == 1);
  CHECK(press(300, 10, 10, MouseButton::Right, 2) == 2);

  // 32-bit millisecond stamps wrap around.
  counter.reset();
  CHECK(press(0xFFFFFFF0u, 5, 5, MouseButton::Left, 3) == 1);
  CHECK(press(0x00000010u, 5, 5, MouseButton::Left, 3) == 2);
  CHECK(press(0x00000205u, 5, 5, MouseButton::Left, 3) == 1);
  counter.reset();
  CHECK(press(0xFFFFFF00u, 5, 5, MouseButton::Left, 3) == 1);
  CHECK(press(0x000000F5u, 5, 5, MouseButton::Left, 3) == 1);

  counter.reset();
  CHECK(press(100, 5, 5, MouseButton::Left, 3) == 1);
  CHECK(press(150, 5, 5, MouseButton::Left, 3) == 2);
  counter.reset();
  CHECK(press(200, 5, 5, MouseButton::Left, 3) == 1);
}

class ClickCountProbe final : public View {
 public:
  std::vector<int> down_counts;
  std::vector<int> up_counts;
  bool on_mouse(const MouseEvent& e) override {
    if (e.kind == MouseKind::Down) down_counts.push_back(e.click_count);
    if (e.kind == MouseKind::Up) up_counts.push_back(e.click_count);
    return true;
  }
};

void test_root_click_count_reset() {
  RootView root;
  root.set_size({300, 200});
  auto* a = root.add_child(std::make_unique<ClickCountProbe>());
  a->set_bounds({0, 0, 150, 200});
  auto* b = root.add_child(std::make_unique<ClickCountProbe>());
  b->set_bounds({150, 0, 150, 200});

  const auto click = [&](float x, float y, MouseButton button, int count) {
    root.dispatch_mouse(mouse(MouseKind::Down, x, y, button, count));
    root.dispatch_mouse(mouse(MouseKind::Up, x, y, button));
  };

  // A default hand-built press arrives as a single click; Up carries 0.
  click(20, 20, MouseButton::Left, 0);
  CHECK(a->down_counts == std::vector<int>({1}));
  CHECK(!a->up_counts.empty() && a->up_counts.back() == 0);

  // Continuation and counts past triple are preserved on one widget.
  click(20, 20, MouseButton::Left, 2);
  click(20, 20, MouseButton::Left, 3);
  click(20, 20, MouseButton::Left, 4);
  CHECK(a->down_counts == std::vector<int>({1, 2, 3, 4}));

  // Another button restarts and continues from there.
  click(20, 20, MouseButton::Right, 5);
  click(20, 20, MouseButton::Right, 6);
  CHECK(a->down_counts.back() == 2);

  // Another widget restarts and continues from there.
  click(180, 20, MouseButton::Left, 7);
  click(180, 20, MouseButton::Left, 8);
  CHECK(b->down_counts == std::vector<int>({1, 2}));

  // A reset from a view that was not the last click target is ignored.
  root.reset_click_count(a);
  click(180, 20, MouseButton::Left, 9);
  click(180, 20, MouseButton::Left, 10);
  CHECK(b->down_counts == std::vector<int>({1, 2, 3, 4}));

  // A reset from the last click target restarts at 1; a backend restart
  // also begins at 1.
  root.reset_click_count(b);
  click(180, 20, MouseButton::Left, 11);
  click(180, 20, MouseButton::Left, 12);
  CHECK(b->down_counts == std::vector<int>({1, 2, 3, 4, 1, 2}));
  click(180, 20, MouseButton::Left, 1);
  click(180, 20, MouseButton::Left, 2);
  CHECK(b->down_counts == std::vector<int>({1, 2, 3, 4, 1, 2, 1, 2}));
}

void test_other_widgets_ignore_click_count() {
  RootView root;
  root.set_size({300, 100});
  auto* field = root.add_child(std::make_unique<TextField>());
  field->set_bounds({0, 0, 200, 30});
  field->set_text("hello world");
  int clicks = 0;
  auto* button = root.add_child(std::make_unique<Button>("Other"));
  button->set_bounds({220, 0, 60, 30});
  button->set_on_click([&] { ++clicks; });

  root.dispatch_mouse(mouse(MouseKind::Down, 20, 15, MouseButton::Left, 1));
  root.dispatch_mouse(mouse(MouseKind::Up, 20, 15, MouseButton::Left));
  CHECK(field->selection().begin == field->selection().end);
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 15, MouseButton::Left, 2));
  root.dispatch_mouse(mouse(MouseKind::Up, 20, 15, MouseButton::Left));
  CHECK(field->selection().begin == field->selection().end);

  root.dispatch_mouse(mouse(MouseKind::Down, 240, 15, MouseButton::Left, 3));
  root.dispatch_mouse(mouse(MouseKind::Up, 240, 15, MouseButton::Left));
  CHECK(clicks == 1);
}

void test_text_area_click_counts() {
  RootView root;
  root.set_size({400, 300});
  auto* area = root.add_child(std::make_unique<TextArea>());
  area->set_bounds({0, 0, 300, 150});
  const FontSpec font{13};
  const float lh = ui_line_height(font);
  area->set_text("alpha beta gamma\nsecond line");
  const float beta_x = 10.0f + measure_ui_text("alpha ", font) + 2.0f;
  const float y = 6.0f + lh * 0.5f;

  const auto click = [&](int count) {
    root.dispatch_mouse(
        mouse(MouseKind::Down, beta_x, y, MouseButton::Left, count));
    root.dispatch_mouse(mouse(MouseKind::Up, beta_x, y, MouseButton::Left));
  };
  const auto selection_text = [&] {
    const auto r = area->selection();
    return area->text().substr(r.begin, r.end - r.begin);
  };

  click(1);
  CHECK(area->selection().begin == area->selection().end);
  click(2);
  CHECK(selection_text() == "beta");
  click(3);
  CHECK(selection_text() == "alpha beta gamma");
  click(4);
  CHECK(selection_text() == "alpha beta gamma");

  // A restarted sequence is a single click again.
  click(1);
  CHECK(area->selection().begin == area->selection().end);

  // Replacing the text resets the sequence without losing double clicks
  // once a fresh sequence starts.
  click(1);
  area->set_text("alpha beta gamma\nsecond line");
  click(2);
  CHECK(area->selection().begin == area->selection().end);
  click(3);
  CHECK(selection_text() == "beta");

  // Losing focus does the same.
  root.set_focus(nullptr);
  click(4);
  CHECK(area->selection().begin == area->selection().end);
  click(5);
  CHECK(selection_text() == "beta");
}

void test_text_area_click_reset_is_per_view() {
  const FontSpec font{13};
  const float lh = ui_line_height(font);
  const float beta_x = 10.0f + measure_ui_text("alpha ", font) + 2.0f;
  const float y = 6.0f + lh * 0.5f;
  const auto selection_text = [](TextArea* area) {
    const auto r = area->selection();
    return area->text().substr(r.begin, r.end - r.begin);
  };

  {
    RootView root;
    root.set_size({600, 300});
    auto* first = root.add_child(std::make_unique<TextArea>());
    first->set_bounds({0, 0, 300, 150});
    auto* second = root.add_child(std::make_unique<TextArea>());
    second->set_bounds({300, 0, 300, 150});
    first->set_text("alpha beta gamma");
    second->set_text("log");
    const auto click_first = [&](int count) {
      root.dispatch_mouse(
          mouse(MouseKind::Down, beta_x, y, MouseButton::Left, count));
      root.dispatch_mouse(
          mouse(MouseKind::Up, beta_x, y, MouseButton::Left));
    };

    click_first(1);
    CHECK(first->selection().begin == first->selection().end);
    // Changing another area must not cancel the double click on this one.
    second->set_text("log line updated");
    click_first(2);
    CHECK(selection_text(first) == "beta");
  }
  {
    RootView root;
    root.set_size({400, 300});
    auto* area = root.add_child(std::make_unique<TextArea>());
    area->set_bounds({0, 0, 300, 150});
    area->set_text("alpha beta gamma");
    const auto click_area = [&](int count) {
      root.dispatch_mouse(
          mouse(MouseKind::Down, beta_x, y, MouseButton::Left, count));
      root.dispatch_mouse(mouse(MouseKind::Up, beta_x, y, MouseButton::Left));
    };

    click_area(1);
    area->set_text("alpha beta gamma");
    click_area(2);
    CHECK(area->selection().begin == area->selection().end);
    click_area(3);
    CHECK(selection_text(area) == "beta");
  }
  {
    RootView root;
    root.set_size({600, 300});
    auto* first = root.add_child(std::make_unique<TextArea>());
    first->set_bounds({0, 0, 300, 150});
    auto* second = root.add_child(std::make_unique<TextArea>());
    second->set_bounds({300, 0, 300, 150});
    first->set_text("alpha beta gamma");
    second->set_text("other");
    const auto click_first = [&](int count) {
      root.dispatch_mouse(
          mouse(MouseKind::Down, beta_x, y, MouseButton::Left, count));
      root.dispatch_mouse(
          mouse(MouseKind::Up, beta_x, y, MouseButton::Left));
    };

    click_first(1);
    CHECK(first->selection().begin == first->selection().end);
    // Blur of a view that was not the last click target is ignored.
    second->on_blur();
    click_first(2);
    CHECK(selection_text(first) == "beta");
  }
}

void test_text_area_click_widgets_and_popup() {
  const FontSpec font{13};
  const float lh = ui_line_height(font);
  {
    RootView root;
    root.set_size({400, 300});
    auto* area = root.add_child(std::make_unique<TextArea>());
    area->set_bounds({0, 0, 250, 150});
    auto* other = root.add_child(std::make_unique<Button>("Other"));
    other->set_bounds({300, 0, 80, 30});
    area->set_text("alpha beta gamma");
    const float beta_x = 10.0f + measure_ui_text("alpha ", font) + 2.0f;
    const float y = 6.0f + lh * 0.5f;
    const auto click = [&](float x, float cy, int count) {
      root.dispatch_mouse(
          mouse(MouseKind::Down, x, cy, MouseButton::Left, count));
      root.dispatch_mouse(mouse(MouseKind::Up, x, cy, MouseButton::Left));
    };

    click(beta_x, y, 1);
    CHECK(area->selection().begin == area->selection().end);
    click(320, 15, 2);
    click(beta_x, y, 3);
    CHECK(area->selection().begin == area->selection().end);
    click(beta_x, y, 4);
    const auto r = area->selection();
    CHECK(area->text().substr(r.begin, r.end - r.begin) == "beta");
  }
  {
    RootView root;
    root.set_size({400, 300});
    auto* area = root.add_child(std::make_unique<TextArea>());
    area->set_bounds({0, 0, 300, 150});
    area->set_text("alpha beta gamma");
    const float beta_x = 10.0f + measure_ui_text("alpha ", font) + 2.0f;
    const float y = 6.0f + lh * 0.5f;

    root.dispatch_mouse(
        mouse(MouseKind::Down, beta_x, y, MouseButton::Left, 1));
    root.dispatch_mouse(mouse(MouseKind::Up, beta_x, y, MouseButton::Left));
    CHECK(area->selection().begin == area->selection().end);

    auto* layer = root.add_child(std::make_unique<MenuLayer>(
        [](int) {}));
    layer->set_bounds({0, 0, 400, 300});
    Menu menu;
    MenuItem item;
    item.id = 1;
    item.label = "Item";
    menu.add(item);
    layer->open(menu.items, {300, 200});
    CHECK(root.children().size() == 2);
    CHECK(layer->popup_count() == 1);

    // The outside press closes the menu and is forwarded to the area as a
    // fresh single click even though the backend count continued.
    root.dispatch_mouse(
        mouse(MouseKind::Down, beta_x, y, MouseButton::Left, 2));
    root.dispatch_mouse(mouse(MouseKind::Up, beta_x, y, MouseButton::Left));
    CHECK(root.children().size() == 1);
    CHECK(area->selection().begin == area->selection().end);

    // The next click can start a new double click on the field.
    root.dispatch_mouse(
        mouse(MouseKind::Down, beta_x, y, MouseButton::Left, 3));
    root.dispatch_mouse(mouse(MouseKind::Up, beta_x, y, MouseButton::Left));
    const auto r = area->selection();
    CHECK(area->text().substr(r.begin, r.end - r.begin) == "beta");
  }
}

void test_text_area_highlights_draw() {
  const FontSpec mono{13, false, true};
  ThemeColors tc = classic_modern_theme();
  tc.text = colors::kBlack;
  tc.field_bg = colors::kWhite;
  tc.text_highlight = Color::rgba(10, 20, 30, 80);
  tc.text_highlight_current = Color::rgba(40, 50, 60, 112);
  tc.selection = Color::rgba(70, 80, 90, 60);
  Theme::Scope scope(tc);
  TextAreaFixture f;
  TextArea& area = *f.area;
  area.set_base_style(mono);
  area.set_text("alpha beta gamma\nsecond line\n\nlast");

  area.set_highlights({{0, 5}, {3, 8}, {6, 10}}, 1);
  NullCanvas c;
  area.paint_tree(c);
  CHECK(fill_count(c, tc.text_highlight) == 2);
  CHECK(fill_count(c, tc.text_highlight_current) == 1);
  const auto normal = fill_rects(c, tc.text_highlight);
  const auto current = fill_rects(c, tc.text_highlight_current);
  auto all = normal;
  all.insert(all.end(), current.begin(), current.end());
  CHECK(!rects_have_overlap(all));
  if (normal.size() == 2 && current.size() == 1) {
    const float pad = 10.0f;
    CHECK(std::fabs(normal[0].x - pad) < 0.05f);
    CHECK(std::fabs(normal[0].w - measure_ui_text("alp", mono)) < 0.05f);
    CHECK(std::fabs(current[0].x - (pad + measure_ui_text("alp", mono))) <
          0.05f);
    CHECK(std::fabs(current[0].w - measure_ui_text("ha be", mono)) < 0.05f);
    CHECK(std::fabs(normal[1].x -
                    (pad + measure_ui_text("alpha be", mono))) < 0.05f);
    CHECK(std::fabs(normal[1].w - measure_ui_text("ta", mono)) < 0.05f);
  }

  // Touching normal ranges become one fill.
  area.set_text("hello");
  area.set_highlights({{0, 2}, {2, 4}, {1, 5}});
  NullCanvas touching;
  area.paint_tree(touching);
  const auto touch_rects = fill_rects(touching, tc.text_highlight);
  CHECK(touch_rects.size() == 1);
  if (!touch_rects.empty()) {
    CHECK(std::fabs(touch_rects[0].w - measure_ui_text("hello", mono)) <
          0.05f);
  }

  // Empty, inverted and out-of-bounds byte ranges.
  area.set_text("hello");
  area.set_highlights({{5, 5}, {7, 999}});
  NullCanvas empty_canvas;
  area.paint_tree(empty_canvas);
  CHECK(fill_count(empty_canvas, tc.text_highlight) == 0);

  area.set_highlights({{3, 1}});
  NullCanvas inverted;
  area.paint_tree(inverted);
  const auto inv_rects = fill_rects(inverted, tc.text_highlight);
  CHECK(inv_rects.size() == 1);
  if (!inv_rects.empty()) {
    CHECK(std::fabs(inv_rects[0].x - (10.0f + measure_ui_text("h", mono))) <
          0.05f);
    CHECK(std::fabs(inv_rects[0].w - measure_ui_text("el", mono)) < 0.05f);
  }

  area.set_highlights({{999, 2}});
  NullCanvas clamped;
  area.paint_tree(clamped);
  const auto clamp_rects = fill_rects(clamped, tc.text_highlight);
  CHECK(clamp_rects.size() == 1);
  if (!clamp_rects.empty()) {
    CHECK(std::fabs(clamp_rects[0].x -
                    (10.0f + measure_ui_text("he", mono))) < 0.05f);
    CHECK(std::fabs(clamp_rects[0].w - measure_ui_text("llo", mono)) <
          0.05f);
  }

  // UTF-8 byte ranges.
  const std::string utf8 = "caf\xC3\xA9 \xE6\xBC\xA2\xE5\xAD\x97";
  area.set_text(utf8);
  const std::string han = "\xE6\xBC\xA2\xE5\xAD\x97";
  const size_t begin = utf8.find(han);
  area.set_highlights({{begin, begin + han.size()}});
  NullCanvas cu;
  area.paint_tree(cu);
  const auto ur = fill_rects(cu, tc.text_highlight);
  CHECK(ur.size() == 1);
  if (!ur.empty()) {
    CHECK(std::fabs(ur[0].x - (10.0f + measure_ui_text("caf\xC3\xA9 ", mono))) <
          0.1f);
    CHECK(std::fabs(ur[0].w - measure_ui_text(han, mono)) < 0.1f);
  }

  // Highlights show without focus and hide when disabled.
  area.set_text("alpha beta");
  area.set_highlights({{0, 5}});
  f.root.set_focus(nullptr);
  NullCanvas unfocused;
  area.paint_tree(unfocused);
  CHECK(fill_count(unfocused, tc.text_highlight) == 1);
  area.set_enabled(false);
  NullCanvas disabled;
  area.paint_tree(disabled);
  CHECK(fill_count(disabled, tc.text_highlight) == 0);
  CHECK(!disabled.texts.empty());
  area.set_enabled(true);
  NullCanvas enabled;
  area.paint_tree(enabled);
  CHECK(fill_count(enabled, tc.text_highlight) == 1);

  // Highlights draw before selection and before text.
  area.set_text("hello");
  f.root.set_focus(&area);
  area.select_all();
  area.set_highlights({{0, 5}});
  SequenceCanvas seq;
  area.paint_tree(seq);
  bool seen_highlight = false, seen_selection = false, seen_text = false;
  bool bad_order = false;
  for (const auto& entry : seq.entries) {
    if (entry.text) {
      seen_text = true;
      if (!seen_highlight || !seen_selection) bad_order = true;
    } else if (entry.color == tc.text_highlight) {
      if (seen_selection || seen_text) bad_order = true;
      seen_highlight = true;
    } else if (entry.color == tc.selection) {
      if (!seen_highlight || seen_text) bad_order = true;
      seen_selection = true;
    }
  }
  CHECK(seen_highlight && seen_selection && seen_text && !bad_order);

  // Setting the same list and current again does not repaint.
  area.set_text("alpha beta");
  f.root.take_damage();
  area.set_highlights({{0, 5}, {6, 10}}, 1);
  f.root.take_damage();
  const std::vector<TextArea::Range> same{{0, 5}, {6, 10}};
  area.set_highlights(same, 1);
  Damage d = f.root.take_damage();
  CHECK(!d.full && d.rects.empty());
  area.set_highlights({{6, 10}, {0, 5}}, 0);
  d = f.root.take_damage();
  CHECK(!d.full && d.rects.empty());
  area.set_highlights(same, 0);
  d = f.root.take_damage();
  CHECK(d.full || !d.rects.empty());
  area.set_highlights(same, 0);
  f.root.take_damage();
  area.clear_highlights();
  d = f.root.take_damage();
  CHECK(d.full || !d.rects.empty());
  area.clear_highlights();
  d = f.root.take_damage();
  CHECK(!d.full && d.rects.empty());
}

void test_text_area_highlights_shape_and_style() {
  const FontSpec mono{13, false, true};
  ThemeColors tc = classic_modern_theme();
  tc.text = colors::kBlack;
  tc.field_bg = colors::kWhite;
  const Color shared = Color::rgba(5, 6, 7, 100);
  tc.text_highlight = shared;
  tc.selection = shared;
  tc.text_highlight_current = Color::rgba(20, 30, 40, 120);
  Theme::Scope scope(tc);
  TextAreaFixture f;
  TextArea& area = *f.area;
  area.set_base_style(mono);
  area.set_bounds({0, 0, 110, 240});
  area.set_min_lines(1);
  area.set_max_lines(100);
  area.set_text("one two three\n\nfour five six");
  const size_t n = area.text().size();
  area.set_highlights({{0, n}});
  NullCanvas hc;
  area.paint_tree(hc);
  const auto hr = fill_rects(hc, shared);
  CHECK(!hr.empty());
  CHECK(hr.size() > 1);
  area.clear_highlights();
  area.select_all();
  f.root.set_focus(&area);
  NullCanvas sc;
  area.paint_tree(sc);
  const auto sr = fill_rects(sc, shared);
  CHECK(hr.size() == sr.size());
  if (hr.size() == sr.size()) {
    for (size_t i = 0; i < hr.size(); ++i) {
      CHECK(std::fabs(hr[i].x - sr[i].x) < 0.001f);
      CHECK(std::fabs(hr[i].y - sr[i].y) < 0.001f);
      CHECK(std::fabs(hr[i].w - sr[i].w) < 0.001f);
      CHECK(std::fabs(hr[i].h - sr[i].h) < 0.001f);
    }
  }

  // Font, width and theme changes keep the highlights.
  area.set_caret(0);
  area.set_text("alpha beta\ngamma");
  area.set_bounds({0, 0, 300, 160});
  const size_t highlight_end = 10;
  area.set_highlights({{0, highlight_end}});
  area.set_base_style(FontSpec{20, false, true});
  NullCanvas font_canvas;
  area.paint_tree(font_canvas);
  CHECK(fill_count(font_canvas, shared) > 0);
  area.set_bounds({0, 0, 80, 160});
  NullCanvas width_canvas;
  area.paint_tree(width_canvas);
  CHECK(fill_count(width_canvas, shared) > 0);
  ThemeColors tc2 = tc;
  tc2.text_highlight = Color::rgba(90, 80, 70, 120);
  Theme::Scope theme_scope(tc2);
  NullCanvas theme_canvas;
  area.paint_tree(theme_canvas);
  CHECK(fill_count(theme_canvas, tc2.text_highlight) > 0);
}

void test_text_area_highlights_clear_on_text_changes() {
  ThemeColors tc = classic_modern_theme();
  tc.text_highlight = Color::rgba(10, 20, 30, 80);
  tc.text_highlight_current = Color::rgba(40, 50, 60, 112);
  Theme::Scope scope(tc);
  const auto fills = [&](TextArea& area) {
    NullCanvas c;
    area.paint_tree(c);
    return fill_count(c, tc.text_highlight) +
           fill_count(c, tc.text_highlight_current);
  };

  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_text("alpha");
    area.set_caret(5);
    area.set_highlights({{0, 5}});
    CHECK(fills(area) > 0);
    f.root.dispatch_key(char_key('x'));
    CHECK(area.text() == "alphax");
    CHECK(fills(area) == 0);
  }
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_text("alpha");
    area.set_caret(5);
    area.set_highlights({{0, 5}});
    f.root.dispatch_key(key_down(kKeyBackspace));
    CHECK(area.text() == "alph");
    CHECK(fills(area) == 0);
  }
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_text("alpha");
    area.set_caret(0);
    area.set_highlights({{0, 5}});
    f.root.dispatch_key(key_down(kKeyDelete));
    CHECK(area.text() == "lpha");
    CHECK(fills(area) == 0);
  }
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_text("alpha");
    area.select_all();
    area.set_highlights({{0, 5}});
    f.root.dispatch_key(key_down('X', true, false, true));
    CHECK(area.text().empty());
    CHECK(fills(area) == 0);
  }
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_text("alpha");
    area.set_caret(5);
    f.clip.data = "!";
    area.set_highlights({{0, 5}});
    f.root.dispatch_key(key_down('V', true, false, true));
    CHECK(area.text() == "alpha!");
    CHECK(fills(area) == 0);
  }
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_text("alpha");
    area.set_highlights({{0, 5}});
    CHECK(area.replace({0, 1}, "Z"));
    CHECK(area.text() == "Zlpha");
    CHECK(fills(area) == 0);
  }
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_text("alpha");
    area.set_highlights({{0, 5}});
    area.set_text("beta");
    CHECK(fills(area) == 0);
    area.set_highlights({{0, 4}});
    area.set_text("beta");
    CHECK(fills(area) == 0);
  }
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_text("alpha");
    f.root.dispatch_key(char_key('x'));
    area.set_highlights({{0, 5}});
    area.undo();
    CHECK(area.text() == "alpha");
    CHECK(fills(area) == 0);
  }
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_text("alpha");
    f.root.dispatch_key(char_key('x'));
    area.undo();
    area.set_highlights({{0, 5}});
    area.redo();
    CHECK(area.text() == "alphax");
    CHECK(fills(area) == 0);
  }
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_text("alpha");
    area.set_caret(5);
    area.set_highlights({{0, 5}});
    area.ime_composition_begin();
    area.ime_composition_commit("x");
    CHECK(area.text() == "alphax");
    CHECK(fills(area) == 0);
  }
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_text("alpha");
    area.set_highlights({{0, 5}});
    CHECK(a11y::perform(f.root, area.a11y_id(), a11y::Action::SetValue,
                        "beta", 0));
    CHECK(area.text() == "beta");
    CHECK(fills(area) == 0);
  }
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    const FontSpec mono{13, false, true};
    area.set_base_style(mono);
    area.set_text("alpha");
    area.set_caret(5);
    int calls = 0;
    area.set_on_changed([&](const std::string&) {
      ++calls;
      area.set_highlights({{0, 1}});
    });
    area.set_highlights({{0, 5}});
    f.root.dispatch_key(char_key('!'));
    CHECK(calls == 1);
    CHECK(area.text() == "alpha!");
    NullCanvas c;
    area.paint_tree(c);
    const auto r = fill_rects(c, tc.text_highlight);
    CHECK(r.size() == 1);
    if (!r.empty()) {
      CHECK(std::fabs(r[0].w - measure_ui_text("a", mono)) < 0.05f);
    }
  }
}

void test_text_highlights_unused_draw_unchanged() {
  const FontSpec mono{13, false, true};
  ThemeColors tc = classic_modern_theme();
  tc.text = colors::kBlack;
  tc.field_bg = colors::kWhite;
  tc.text_highlight = Color::rgba(10, 20, 30, 80);
  tc.text_highlight_current = Color::rgba(40, 50, 60, 112);
  tc.selection = Color::rgba(70, 80, 90, 60);
  Theme::Scope scope(tc);
  RootView root;
  root.set_size({300, 100});
  auto* tv = root.add_child(std::make_unique<TextView>());
  tv->set_bounds({0, 0, 300, 100});
  tv->set_base_style(mono, tc.text);
  tv->set_plain_text("hello");
  tv->set_selection(1, 4);
  NullCanvas text_canvas;
  tv->paint_tree(text_canvas);
  CHECK(fill_count(text_canvas, tc.text_highlight) == 0);
  CHECK(fill_count(text_canvas, tc.text_highlight_current) == 0);
  CHECK(fill_count(text_canvas, tc.selection) == 1);
  CHECK(text_canvas.texts.size() == 1 && text_canvas.texts[0] == "hello");

  TextAreaFixture f;
  TextArea& area = *f.area;
  area.set_base_style(mono);
  area.set_text("hello");
  area.select_all();
  f.root.set_focus(&area);
  NullCanvas area_canvas;
  area.paint_tree(area_canvas);
  CHECK(fill_count(area_canvas, tc.text_highlight) == 0);
  CHECK(fill_count(area_canvas, tc.text_highlight_current) == 0);
  CHECK(fill_count(area_canvas, tc.selection) == 1);
  CHECK(area_canvas.texts.size() == 1 && area_canvas.texts[0] == "hello");
}

void test_text_area_highlights_composition_and_disabled() {
  ThemeColors tc = classic_modern_theme();
  tc.text_highlight = Color::rgba(10, 20, 30, 80);
  tc.text_highlight_current = Color::rgba(40, 50, 60, 112);
  Theme::Scope scope(tc);
  TextAreaFixture f;
  TextArea& area = *f.area;
  area.set_base_style(FontSpec{13, false, true});
  area.set_text("abcd");
  area.set_caret(2);
  area.set_highlights({{1, 3}});
  NullCanvas before;
  area.paint_tree(before);
  CHECK(fill_count(before, tc.text_highlight) == 1);

  area.ime_composition_begin();
  IMEComposition comp;
  comp.text = "XY";
  comp.caret = 2;
  area.ime_composition_update(comp);
  NullCanvas composing;
  area.paint_tree(composing);
  CHECK(fill_count(composing, tc.text_highlight) == 0);
  area.ime_composition_cancel();
  NullCanvas cancelled;
  area.paint_tree(cancelled);
  CHECK(fill_count(cancelled, tc.text_highlight) == 1);

  area.ime_composition_begin();
  area.ime_composition_commit("Z");
  NullCanvas committed;
  area.paint_tree(committed);
  CHECK(fill_count(committed, tc.text_highlight) == 0);

  area.set_text("hello");
  area.set_highlights({{0, 5}});
  area.set_enabled(false);
  NullCanvas disabled;
  area.paint_tree(disabled);
  CHECK(fill_count(disabled, tc.text_highlight) == 0);
  area.set_enabled(true);
  NullCanvas enabled;
  area.paint_tree(enabled);
  CHECK(fill_count(enabled, tc.text_highlight) == 1);
}

void test_text_area_highlights_visible_cost() {
  const FontSpec mono{13, false, true};
  ThemeColors tc = classic_modern_theme();
  tc.text_highlight = Color::rgb(11, 22, 33);
  tc.text_highlight_current = Color::rgb(44, 55, 66);
  Theme::Scope scope(tc);
  TextAreaFixture f;
  TextArea& area = *f.area;
  area.set_base_style(mono);
  area.set_bounds({0, 0, 300, 100});
  area.set_min_lines(1);
  area.set_max_lines(1);
  std::string text;
  std::vector<size_t> starts;
  for (int i = 0; i < 200; ++i) {
    char line[32];
    std::snprintf(line, sizeof(line), "match %03d done\n", i);
    starts.push_back(text.size());
    text += line;
  }
  area.set_text(text);
  area.set_highlights({{starts[150], starts[150] + 5}});
  area.scroll_to_line(0);
  NullCanvas off;
  area.paint_tree(off);
  CHECK(fill_count(off, tc.text_highlight) == 0);
  area.scroll_to_line(150);
  NullCanvas on;
  area.paint_tree(on);
  CHECK(fill_count(on, tc.text_highlight) >= 1);

  std::vector<TextArea::Range> many;
  many.reserve(starts.size() * 2);
  for (size_t start : starts) {
    many.push_back({start, start + 5});
    many.push_back({start + 10, start + 14});
  }
  area.set_highlights(many);
  area.scroll_to_line(150);
  NullCanvas many_canvas;
  area.paint_tree(many_canvas);
  const int visible_fills = fill_count(many_canvas, tc.text_highlight);
  CHECK(visible_fills > 0 && visible_fills < 40);

  area.set_highlights({{0, area.text().size()}});
  area.scroll_to_line(150);
  NullCanvas whole_canvas;
  area.paint_tree(whole_canvas);
  const int whole_fills = fill_count(whole_canvas, tc.text_highlight);
  CHECK(whole_fills > 0 && whole_fills < 20);
}

void test_text_area_highlight_work_cost() {
  CountingTextMeasurer measurer;
  ScopedTextMeasurer scoped(&measurer);
  const FontSpec mono{13, false, true};
  ThemeColors tc = classic_modern_theme();
  tc.text_highlight = Color::rgb(11, 22, 33);
  Theme::Scope theme(tc);
  TextAreaFixture f;
  TextArea& area = *f.area;
  area.set_base_style(mono);
  area.set_bounds({0, 0, 300, 100});
  area.set_min_lines(1);
  area.set_max_lines(1);
  std::string text;
  for (int i = 0; i < 4000; ++i) text += "abcde";
  std::vector<TextArea::Range> ranges;
  ranges.reserve(4000);
  for (int i = 0; i < 4000; ++i)
    ranges.push_back({static_cast<size_t>(i * 5),
                      static_cast<size_t>(i * 5 + 2)});
  area.set_text(text);
  area.set_caret(10000);
  measurer.reset();
  NullCanvas caret_canvas;
  area.paint_tree(caret_canvas);
  const size_t baseline_calls = measurer.calls;

  area.set_highlights(ranges);
  area.reset_highlight_counters();
  measurer.reset();
  NullCanvas canvas;
  area.paint_tree(canvas);
  CHECK(fill_count(canvas, tc.text_highlight) > 0);
  CHECK(area.highlight_range_visits() > 0);
  CHECK(area.highlight_range_visits() < 200);
  CHECK(area.highlight_cluster_measures() > 0);
  CHECK(area.highlight_cluster_measures() < 1000);
  CHECK(measurer.calls ==
        baseline_calls + area.highlight_cluster_measures());
}

void test_text_area_growth_wrap_ime_and_cost() {
  TextAreaFixture f;
  TextArea& area = *f.area;
  area.set_min_lines(1);
  area.set_max_lines(3);
  const float lh = ui_line_height(FontSpec{13});
  const float one_line = lh + 12.0f;
  CHECK(std::abs(area.preferred_height_for_width(200) - one_line) < 0.6f);
  area.set_text("one\ntwo");
  CHECK(std::abs(area.preferred_height_for_width(200) - (2 * lh + 12.0f)) <
        0.6f);
  area.set_text("a\r\nb\rc");
  CHECK(area.text() == "a\nb\nc");
  CHECK(std::abs(area.preferred_height_for_width(200) - (3 * lh + 12.0f)) <
        0.6f);
  std::string ten_lines;
  for (int i = 0; i < 10; ++i) ten_lines += "line\n";
  area.set_text(ten_lines);
  CHECK(std::abs(area.preferred_height_for_width(200) - (3 * lh + 12.0f)) <
        0.6f);

  // Soft wrap increases preferred height on a narrow width.
  area.set_min_lines(1);
  area.set_max_lines(20);
  area.set_text(std::string(120, 'w'));
  const float narrow = area.preferred_height_for_width(80);
  const float wide = area.preferred_height_for_width(1000);
  CHECK(narrow > wide);

  // Caret scrolling keeps the caret visible inside the capped height.
  area.set_max_lines(3);
  area.set_bounds({0, 0, 200, 3 * lh + 12.0f});
  area.set_text(ten_lines);
  f.root.dispatch_key(key_down(kKeyEnd, false, false, true));
  CHECK(area.scroll_offset() > 0);

  // IME composition is drawn inline and reported to the platform.
  area.set_text("ab");
  f.root.dispatch_key(key_down(kKeyHome));
  area.ime_composition_begin();
  IMEComposition comp;
  comp.text = "ni";
  comp.caret = 2;
  comp.spans.push_back({0, 2, true});
  area.ime_composition_update(comp);
  CHECK(area.ime_composing());
  CHECK(area.ime_composition().text == "ni");
  Rect caret_rect = area.ime_caret_rect();
  CHECK(caret_rect.w == 1 && caret_rect.h > 0);
  CHECK(area.ime_rect_at(0).x <= area.ime_rect_at(1).x);
  CHECK(area.ime_rect_at(1).x <= caret_rect.x);
  NullCanvas canvas;
  f.root.dispatch_paint(canvas);
  std::string drawn;
  for (const auto& t : canvas.texts) drawn += t;
  CHECK(drawn.find("ni") != std::string::npos);
  CHECK(canvas.strokes > 0);
  area.ime_composition_commit("N");
  CHECK(!area.ime_composing());
  CHECK(area.text() == "Nab");
  area.ime_composition_begin();
  area.ime_composition_update(comp);
  area.ime_composition_cancel();
  CHECK(!area.ime_composing());
  CHECK(area.text() == "Nab");

  // Cost counters on 100,000 bytes: typing lays out one line, pasting is
  // linear in the pasted text.
  std::string big;
  big.reserve(100000);
  for (int i = 0; i < 10000; ++i) {
    big += "abcdefghi";
    if (i + 1 < 10000) big += '\n';
    else big += 'z';
  }
  CHECK(big.size() == 100000);
  area.set_bounds({0, 0, 400, 300});
  area.set_text(big);
  CHECK(area.text().size() == 100000);
  area.reset_layout_counters();
  f.root.dispatch_key(char_key('X'));
  CHECK(area.text().size() == 100001);
  CHECK(area.line_layouts() == 1);
  CHECK(area.layout_bytes() <= 16);
  area.reset_layout_counters();
  for (int i = 0; i < 5; ++i) f.root.dispatch_key(key_down(kKeyDown));
  area.reset_layout_counters();
  f.root.dispatch_key(char_key('Y'));
  CHECK(area.line_layouts() == 1);
  CHECK(area.layout_bytes() <= 16);

  std::string pasted;
  pasted.reserve(100000);
  for (int i = 0; i < 10000; ++i) pasted += "012345678\n";
  CHECK(pasted.size() == 100000);
  f.clip.data = pasted;
  f.root.dispatch_key(key_down(kKeyEnd, false, false, true));
  area.reset_layout_counters();
  f.root.dispatch_key(key_down('V', false, false, true));
  CHECK(area.text().size() == 200002);
  CHECK(area.line_layouts() <= 10002);
  CHECK(area.layout_bytes() >= 100000);
  CHECK(area.layout_bytes() <= 100020);
}

void test_text_area_base_style() {
  auto font_is = [](const FontSpec& a, const FontSpec& b) {
    return a.size == b.size && a.bold == b.bold &&
           a.monospace == b.monospace && a.italic == b.italic;
  };
  auto all_text_color = [](const NullCanvas& c, Color wanted) {
    if (c.texts.empty() || c.text_colors.size() != c.texts.size()) return false;
    for (Color color : c.text_colors)
      if (!(color == wanted)) return false;
    return true;
  };
  auto all_text_font = [&](const NullCanvas& c, const FontSpec& font) {
    if (c.texts.empty() || c.text_fonts.size() != c.texts.size()) return false;
    for (const FontSpec& drawn : c.text_fonts)
      if (!font_is(drawn, font)) return false;
    return true;
  };

  ThemeColors custom_theme = classic_modern_theme();
  custom_theme.text = Color::rgb(0x10, 0x20, 0x30);
  custom_theme.text_dim = Color::rgb(0x40, 0x50, 0x60);
  custom_theme.text_disabled = Color::rgb(0x70, 0x80, 0x90);
  ThemeColors other_theme = classic_modern_theme();
  other_theme.text = Color::rgb(0xA0, 0xB0, 0xC0);
  other_theme.text_dim = Color::rgb(0xB0, 0xC0, 0xD0);
  other_theme.text_disabled = Color::rgb(0xC0, 0xD0, 0xE0);
  Theme::Scope theme_scope(custom_theme);

  // An untouched field keeps the default 13 regular look and theme text.
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    CHECK(area.base_font().size == 13.0f);
    CHECK(!area.base_font().bold && !area.base_font().monospace &&
          !area.base_font().italic);
    CHECK(!area.base_color().has_value());
    area.set_text("unchanged");
    const float lh = ui_line_height(FontSpec{13});
    CHECK(std::fabs(area.preferred_height_for_width(300) - (lh + 12.0f)) <
          0.6f);
    NullCanvas canvas;
    f.root.dispatch_paint(canvas);
    CHECK(canvas.texts.size() == 1 && canvas.texts[0] == "unchanged");
    CHECK(all_text_font(canvas, FontSpec{13}));
    CHECK(all_text_color(canvas, custom_theme.text));
    CHECK(std::fabs(area.ime_caret_rect().h - lh) < 0.6f);
  }

  // Monospace, bold, larger and smaller fonts drive layout, painting and
  // caret geometry.
  const std::vector<FontSpec> fonts = {
      {13.0f, false, true, false},
      {17.0f, true, false, false},
      {22.0f, false, false, false},
      {9.0f, false, false, false},
  };
  for (const FontSpec& font : fonts) {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_bounds({0, 0, 300, 150});
    area.set_min_lines(1);
    area.set_max_lines(10);
    area.set_text("alpha beta\ngamma");
    area.set_caret(2);
    area.set_base_style(font);
    CHECK(font_is(area.base_font(), font));
    CHECK(!area.base_color().has_value());
    const float lh = ui_line_height(font);
    CHECK(std::fabs(area.preferred_height_for_width(300) -
                    (2.0f * lh + 12.0f)) < 0.6f);
    CHECK(std::fabs(area.ime_caret_rect().h - lh) < 0.6f);
    NullCanvas canvas;
    f.root.dispatch_paint(canvas);
    CHECK(!canvas.texts.empty());
    CHECK(all_text_font(canvas, font));
    CHECK(all_text_color(canvas, custom_theme.text));
  }

  // Empty paragraphs and min/max line bounds use the new font height.
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    const FontSpec font{19.0f, true, true, false};
    area.set_min_lines(2);
    area.set_max_lines(4);
    area.set_text("\n\n");
    area.set_base_style(font);
    const float lh = ui_line_height(font);
    CHECK(std::fabs(area.preferred_height_for_width(300) -
                    (3.0f * lh + 12.0f)) < 0.6f);
    CHECK(std::fabs(area.ime_caret_rect().h - lh) < 0.6f);
    area.set_text("one\ntwo\nthree\nfour\nfive");
    CHECK(std::fabs(area.preferred_height_for_width(300) -
                    (4.0f * lh + 12.0f)) < 0.6f);
    area.set_max_lines(10);
    CHECK(std::fabs(area.preferred_height_for_width(300) -
                    (5.0f * lh + 12.0f)) < 0.6f);
    area.set_text("one");
    CHECK(std::fabs(area.preferred_height_for_width(300) -
                    (2.0f * lh + 12.0f)) < 0.6f);
  }

  // A width where the larger font wraps differently changes the height.
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    const std::string words = "alpha beta gamma delta";
    const FontSpec small_font{10.0f};
    const FontSpec large_font{22.0f, false, true, false};
    const float small_width = measure_ui_text(words, small_font);
    const float width = 20.0f + small_width + 2.0f;
    area.set_bounds({0, 0, width, 120});
    area.set_min_lines(1);
    area.set_max_lines(20);
    area.set_text(words);
    area.set_base_style(small_font);
    const float small_h = area.preferred_height_for_width(width);
    const float small_lh = ui_line_height(small_font);
    CHECK(small_h <= small_lh + 12.0f + 0.6f);
    area.set_base_style(large_font);
    const float large_h = area.preferred_height_for_width(width);
    const float large_lh = ui_line_height(large_font);
    CHECK(large_h > small_h + large_lh);
    CHECK(std::fabs(large_h -
                    (std::round((large_h - 12.0f) / large_lh) * large_lh +
                     12.0f)) < 0.6f);
  }

  // A click after the font change lands on the right character.
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_bounds({0, 0, 300, 150});
    area.set_text("abcdef\nsecond");
    const FontSpec font{22.0f, true, true, false};
    area.set_base_style(font);
    const float lh = ui_line_height(font);
    const float x =
        10.0f + measure_ui_text("ab", font) + measure_ui_text("c", font) * 0.25f;
    const float y = 6.0f + lh * 0.5f;
    f.root.dispatch_mouse(mouse(MouseKind::Down, x, y, MouseButton::Left));
    f.root.dispatch_mouse(mouse(MouseKind::Up, x, y, MouseButton::Left));
    CHECK(area.caret() == 2);
  }

  // Text, caret, selection and undo/redo stay put; on_changed does not run.
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_text("base");
    CHECK(area.replace({4, 4}, "!"));
    area.set_caret(1);
    area.set_caret(4, true);
    const std::string text_before = area.text();
    const size_t caret_before = area.caret();
    const TextArea::Range sel_before = area.selection();
    CHECK(sel_before.begin == 1 && sel_before.end == 4);
    int changes = 0;
    area.set_on_changed([&](const std::string&) { ++changes; });
    area.set_base_style(FontSpec{16.0f, true, false, false});
    CHECK(area.text() == text_before);
    CHECK(area.caret() == caret_before);
    CHECK(area.selection().begin == sel_before.begin &&
          area.selection().end == sel_before.end);
    CHECK(changes == 0);
    area.undo();
    CHECK(area.text() == "base");
    area.redo();
    CHECK(area.text() == "base!");
  }

  // A composition in progress survives and its caret follows the new font.
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_text("ab");
    area.set_caret(0);
    area.ime_composition_begin();
    IMEComposition comp;
    comp.text = "ni";
    comp.caret = 2;
    comp.spans.push_back({0, 2, true});
    area.ime_composition_update(comp);
    CHECK(area.ime_composing());
    const Rect old_caret = area.ime_caret_rect();
    const FontSpec font{24.0f, false, true, false};
    area.set_base_style(font);
    CHECK(area.ime_composing());
    CHECK(area.ime_composition().text == "ni");
    CHECK(area.text() == "ab");
    CHECK(area.caret() == 0);
    const float lh = ui_line_height(font);
    const Rect new_caret = area.ime_caret_rect();
    CHECK(std::fabs(new_caret.h - lh) < 0.6f);
    CHECK(new_caret.h > old_caret.h);
    CHECK(area.ime_rect_at(0).x <= area.ime_rect_at(1).x);
    NullCanvas canvas;
    f.root.dispatch_paint(canvas);
    bool has_composition = false;
    for (const std::string& text : canvas.texts)
      if (text.find("ni") != std::string::npos) has_composition = true;
    CHECK(has_composition);
    CHECK(all_text_font(canvas, font));
    area.ime_composition_commit("N");
    CHECK(area.text() == "Nab");
  }

  // Empty placeholder uses the new font and color rules.
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_placeholder("Write here");
    const FontSpec font{19.0f, true, true, false};
    const Color custom = Color::rgb(0x11, 0x22, 0x33);
    area.set_base_style(font, custom);
    const float lh = ui_line_height(font);
    CHECK(std::fabs(area.preferred_height_for_width(300) -
                    (lh + 12.0f)) < 0.6f);
    NullCanvas canvas;
    f.root.dispatch_paint(canvas);
    CHECK(canvas.texts.size() == 1 && canvas.texts[0] == "Write here");
    CHECK(all_text_font(canvas, font));
    CHECK(all_text_color(canvas, custom_theme.text_dim));
    area.set_enabled(false);
    NullCanvas disabled;
    f.root.dispatch_paint(disabled);
    CHECK(disabled.texts.size() == 1 && disabled.texts[0] == "Write here");
    CHECK(all_text_font(disabled, font));
    CHECK(all_text_color(disabled, custom_theme.text_disabled));
  }

  // Disabled fields always use the theme disabled color; font still changes.
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_text("locked");
    area.set_enabled(false);
    const FontSpec font{20.0f, true, false, false};
    const Color custom = Color::rgb(0x01, 0x02, 0x03);
    area.set_base_style(font, custom);
    CHECK(font_is(area.base_font(), font));
    CHECK(area.base_color().has_value() && *area.base_color() == custom);
    NullCanvas canvas;
    f.root.dispatch_paint(canvas);
    CHECK(all_text_font(canvas, font));
    CHECK(all_text_color(canvas, custom_theme.text_disabled));
    area.set_enabled(true);
    NullCanvas enabled;
    f.root.dispatch_paint(enabled);
    CHECK(all_text_color(enabled, custom));
  }

  // Color changes repaint without relayout; no color follows theme changes.
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_text("color");
    const Color chosen = Color::rgb(0x01, 0x02, 0x03);
    {
      Theme::Scope scope(custom_theme);
      NullCanvas base;
      f.root.dispatch_paint(base);
      CHECK(all_text_color(base, custom_theme.text));
      area.reset_layout_counters();
      area.set_base_style(area.base_font(), chosen);
      CHECK(area.base_color().has_value() && *area.base_color() == chosen);
      CHECK(area.line_layouts() == 0 && area.layout_bytes() == 0);
      NullCanvas custom;
      f.root.dispatch_paint(custom);
      CHECK(all_text_color(custom, chosen));
      CHECK(area.line_layouts() == 0 && area.layout_bytes() == 0);
      {
        Theme::Scope other(other_theme);
        NullCanvas still_custom;
        f.root.dispatch_paint(still_custom);
        CHECK(all_text_color(still_custom, chosen));
        area.reset_layout_counters();
        area.set_base_style(FontSpec{15.0f, false, true, false});
        CHECK(!area.base_color().has_value());
        NullCanvas follows_other;
        f.root.dispatch_paint(follows_other);
        CHECK(all_text_color(follows_other, other_theme.text));
      }
      NullCanvas follows_custom_theme;
      f.root.dispatch_paint(follows_custom_theme);
      CHECK(all_text_color(follows_custom_theme, custom_theme.text));
      area.set_base_style(FontSpec{15.0f, false, true, false}, chosen);
      area.reset_layout_counters();
      area.set_base_style(FontSpec{15.0f, false, true, false},
                          std::nullopt);
      CHECK(!area.base_color().has_value());
      CHECK(area.line_layouts() == 0 && area.layout_bytes() == 0);
      NullCanvas back_to_theme;
      f.root.dispatch_paint(back_to_theme);
      CHECK(all_text_color(back_to_theme, custom_theme.text));
    }
  }

  // Same style does nothing; invalid font sizes are ignored.
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_text("stable");
    const FontSpec font{18.0f, true, true, false};
    const Color color = Color::rgb(0x22, 0x33, 0x44);
    area.set_base_style(font, color);
    NullCanvas initial;
    f.root.dispatch_paint(initial);
    f.root.take_damage();
    int repaints = 0;
    f.root.set_invalidate_callback([&] { ++repaints; });
    repaints = 0;
    area.reset_layout_counters();
    area.set_base_style(font, color);
    CHECK(area.line_layouts() == 0 && area.layout_bytes() == 0);
    CHECK(repaints == 0);
    const Damage same_damage = f.root.take_damage();
    CHECK(!same_damage.full && same_damage.rects.empty());

    repaints = 0;
    area.reset_layout_counters();
    area.set_base_style(font, Color::rgb(0x33, 0x44, 0x55));
    CHECK(area.line_layouts() == 0 && area.layout_bytes() == 0);
    CHECK(repaints > 0);

    const FontSpec before_font = area.base_font();
    const std::optional<Color> before_color = area.base_color();
    repaints = 0;
    area.reset_layout_counters();
    const float bad_sizes[] = {
        0.0f,
        -1.0f,
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
    };
    for (float size : bad_sizes) {
      area.set_base_style(FontSpec{size, true, false, false},
                          Color::rgb(0xAA, 0xBB, 0xCC));
      CHECK(font_is(area.base_font(), before_font));
      CHECK(area.base_color() == before_color);
    }
    CHECK(area.line_layouts() == 0 && area.layout_bytes() == 0);
    CHECK(repaints == 0);
    NullCanvas still_works;
    f.root.dispatch_paint(still_works);
    CHECK(!still_works.texts.empty());
  }

  // View position and scroll limits survive a font change.
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_bounds({0, 0, 200, 90});
    area.set_min_lines(1);
    area.set_max_lines(1000);
    std::string lines;
    for (int i = 0; i < 40; ++i) {
      char buf[16];
      std::snprintf(buf, sizeof(buf), "L%03d", i);
      if (i > 0) lines += '\n';
      lines += buf;
    }
    area.set_text(lines);
    area.set_caret(0);
    while (area.scroll_offset() < ui_line_height(FontSpec{13}) * 10.0f) {
      f.root.dispatch_mouse(
          {MouseKind::Wheel, {20, 20}, MouseButton::None, -1});
    }
    NullCanvas before;
    f.root.dispatch_paint(before);
    CHECK(!before.texts.empty());
    const std::string first_visible = before.texts.front();
    const FontSpec larger{18.0f, true, true, false};
    area.set_base_style(larger);
    const float lh = ui_line_height(larger);
    const float pref = area.preferred_height_for_width(200);
    const float max_scroll = std::max(0.0f, pref - 90.0f);
    CHECK(area.scroll_offset() >= 0.0f);
    CHECK(area.scroll_offset() <= max_scroll + 0.01f);
    CHECK(area.caret() == 0);
    NullCanvas after;
    f.root.dispatch_paint(after);
    CHECK(!after.texts.empty());
    CHECK(after.texts.front() == first_visible);
    CHECK(all_text_font(after, larger));
    CHECK(std::fabs(area.ime_caret_rect().h - lh) < 0.6f);
  }

  // Caret visible at the scrolled end stays visible and clamped.
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_bounds({0, 0, 200, 90});
    area.set_min_lines(1);
    area.set_max_lines(1000);
    std::string lines;
    for (int i = 0; i < 60; ++i) {
      char buf[16];
      std::snprintf(buf, sizeof(buf), "E%03d", i);
      if (i > 0) lines += '\n';
      lines += buf;
    }
    area.set_text(lines);
    area.set_caret(lines.size());
    NullCanvas before;
    f.root.dispatch_paint(before);
    CHECK(!before.texts.empty());
    const std::string last_visible = before.texts.back();
    CHECK(area.scroll_offset() > 0.0f);
    const FontSpec larger{20.0f, false, false, false};
    area.set_base_style(larger);
    const float pref = area.preferred_height_for_width(200);
    const float max_scroll = std::max(0.0f, pref - 90.0f);
    CHECK(area.scroll_offset() >= 0.0f);
    CHECK(area.scroll_offset() <= max_scroll + 0.01f);
    const Rect caret = area.ime_caret_rect();
    CHECK(caret.y >= -0.5f && caret.y + caret.h <= 90.0f + 0.5f);
    NullCanvas after;
    f.root.dispatch_paint(after);
    CHECK(!after.texts.empty());
    CHECK(after.texts.back() == last_visible);
  }

  // Up/down kept column is measured again with the new font.
  {
    TextAreaFixture f;
    TextArea& area = *f.area;
    area.set_bounds({0, 0, 300, 150});
    area.set_text("abcdefgh\nabcdefgh");
    area.set_caret(4);
    f.root.dispatch_key(key_down(kKeyDown));
    CHECK(area.caret() == 13);
    area.set_base_style(FontSpec{22.0f, true, true, false});
    f.root.dispatch_key(key_down(kKeyUp));
    CHECK(area.caret() == 4);
  }

}

void test_text_layout_move_copy() {
  const FontSpec font{13};
  text::Layout original;
  original.set_base_style(font, colors::kBlack);
  original.set_runs(
      {{"ab", {font, colors::kBlack, true, "x"}}});
  original.layout(100);
  CHECK(original.fragments().size() == 1);
  if (original.fragments().size() != 1) return;
  CHECK(original.fragments()[0].text == "ab");
  CHECK(original.fragments()[0].href == "x");

  text::Layout moved(std::move(original));
  CHECK(moved.fragments().size() == 1);
  CHECK(moved.fragments()[0].text == "ab");
  CHECK(moved.fragments()[0].href == "x");

  text::Layout copied(moved);
  CHECK(copied.fragments().size() == 1);
  CHECK(copied.fragments()[0].text == "ab");
  CHECK(copied.fragments()[0].href == "x");

  text::Layout assigned;
  assigned = copied;
  CHECK(assigned.fragments().size() == 1);
  CHECK(assigned.fragments()[0].text == "ab");
  CHECK(assigned.fragments()[0].href == "x");

  text::Layout move_assigned;
  move_assigned = std::move(assigned);
  CHECK(move_assigned.fragments().size() == 1);
  CHECK(move_assigned.fragments()[0].text == "ab");
  CHECK(move_assigned.fragments()[0].href == "x");
}

void test_text_edit_efficiency_and_word_range() {
  TextEditModel model;
  const std::string big(8000, 'a');
  model.set_text(big);
  model.set_caret(big.size());
  model.reset_scan_steps();
  CHECK(model.prev_grapheme(big.size()) == big.size() - 1);
  CHECK(model.scan_steps() < 64);
  model.reset_scan_steps();
  CHECK(model.clamp_boundary(big.size() / 2) == big.size() / 2);
  CHECK(model.scan_steps() < 64);
  model.reset_scan_steps();
  CHECK(model.next_grapheme(0) == 1);
  CHECK(model.scan_steps() < 64);
  model.reset_scan_steps();
  CHECK(model.prev_word(big.size()) == 0);
  CHECK(model.scan_steps() < big.size() * 30);
  model.reset_scan_steps();
  CHECK(model.next_word(0) == big.size());
  CHECK(model.scan_steps() < big.size() * 30);

  model.set_text("word " + big);
  model.reset_scan_steps();
  const TextEditModel::Range word = model.word_range(5 + 4000);
  CHECK(word.begin == 5 && word.end == 5 + big.size());
  CHECK(model.scan_steps() < big.size() * 30);
  model.set_text("alpha beta");
  const TextEditModel::Range beta = model.word_range(7);
  CHECK(beta.begin == 6 && beta.end == 10);

  {
    TextAreaFixture f;
    f.area->set_bounds({0, 0, 300, 150});
    f.area->set_text(std::string(8000, 'a'));
    f.area->reset_scan_steps();
    f.root.dispatch_mouse(
        mouse(MouseKind::Down, 40, 15, MouseButton::Left, 1));
    f.root.dispatch_mouse(mouse(MouseKind::Up, 40, 15, MouseButton::Left));
    f.root.dispatch_mouse(
        mouse(MouseKind::Down, 40, 15, MouseButton::Left, 2));
    f.root.dispatch_mouse(mouse(MouseKind::Up, 40, 15, MouseButton::Left));
    CHECK(f.area->selection().begin == 0 &&
          f.area->selection().end == 8000);
    CHECK(f.area->scan_steps() < 8000 * 30);
    f.area->set_text(std::string(8000, 'a'));
    f.root.dispatch_key(key_down(kKeyEnd, false, false, true));
    f.area->reset_scan_steps();
    f.root.dispatch_key(key_down(kKeyLeft, true));
    CHECK(f.area->caret() == 0);
    CHECK(f.area->scan_steps() < 8000 * 30);
  }

  // Word boundaries end an undo group for consecutive typing.
  model.set_text("");
  const std::string phrase = "one two three. four five six";
  for (char ch : phrase)
    model.insert_text(std::string_view(&ch, 1), true);
  CHECK(model.text() == phrase);
  CHECK(model.undo());
  CHECK(model.text() == "one two three. four five ");
  CHECK(model.undo());
  CHECK(model.text() == "one two three. four ");
}

void test_text_edit_grapheme_boundaries_match_layout() {
  const std::string z_zwj_flags =
      "Z\xE2\x80\x8D\xF0\x9F\x87\xB8\xF0\x9F\x87\xBA";
  const std::string flag_selector_flag =
      "\xF0\x9F\x87\xBA\xEF\xB8\x8F\xF0\x9F\x87\xB8";
  const std::string accent_zwj_bad = "\xCC\x81\xE2\x80\x8D\x80";
  {
    TextEditModel model;
    model.set_text(z_zwj_flags);
    CHECK((text::utf8::cluster_lengths(z_zwj_flags) ==
           std::vector<uint32_t>{8, 4}));
    CHECK(model.next_grapheme(0) == 8);
    CHECK(model.next_grapheme(8) == 12);
    CHECK(model.prev_grapheme(12) == 8);
    CHECK(model.prev_grapheme(11) == 8);
    CHECK(model.prev_grapheme(8) == 0);
    CHECK(model.clamp_boundary(7) == 0);
    CHECK(model.clamp_boundary(8) == 8);
    CHECK(model.clamp_boundary(11) == 8);
  }
  {
    TextEditModel model;
    model.set_text(flag_selector_flag);
    CHECK((text::utf8::cluster_lengths(flag_selector_flag) ==
           std::vector<uint32_t>{11}));
    CHECK(model.next_grapheme(0) == 11);
    CHECK(model.prev_grapheme(11) == 0);
    CHECK(model.clamp_boundary(10) == 0);
  }
  {
    TextEditModel model;
    model.set_text(accent_zwj_bad);
    CHECK((text::utf8::cluster_lengths(accent_zwj_bad) ==
           std::vector<uint32_t>{6}));
    CHECK(model.next_grapheme(0) == 6);
    CHECK(model.prev_grapheme(6) == 0);
    CHECK(model.clamp_boundary(5) == 0);
  }

  const std::vector<std::string> atoms = {
      "a", "Z", " ", "\n", "\r", ".", "\xC3\xA9", "\xCC\x81",
      "\xE2\x80\x8D", "\xEF\xB8\x8F", "\xF0\x9F\x87\xBA",
      "\xF0\x9F\x87\xB8", "\xF0\x9F\x91\xA9", "\xF0\x9F\x8F\xBD",
      "\x80", "\xF0\x9F", "\xE2"};
  std::mt19937 rng(7);
  int stuck = 0, bad_next = 0, bad_prev = 0, bad_clamp = 0;
  for (int n = 0; n < 20000; ++n) {
    std::string s;
    for (int k = 1 + int(rng() % 9); k > 0; --k)
      s += atoms[rng() % atoms.size()];
    TextEditModel model;
    model.set_text(s);
    const std::vector<uint32_t> lengths = text::utf8::cluster_lengths(s);
    std::vector<size_t> bounds{0};
    for (uint32_t len : lengths) bounds.push_back(bounds.back() + len);
    if (bounds.back() != s.size()) {
      ++bad_next;
      continue;
    }
    size_t walk = 0;
    size_t index = 1;
    while (walk < s.size()) {
      const size_t next = model.next_grapheme(walk);
      if (next <= walk) {
        ++stuck;
        break;
      }
      if (index >= bounds.size() || next != bounds[index]) ++bad_next;
      walk = next;
      ++index;
    }
    for (size_t i = 1; i < bounds.size(); ++i) {
      if (model.prev_grapheme(bounds[i]) != bounds[i - 1]) ++bad_prev;
    }
    for (size_t i = 0; i + 1 < bounds.size(); ++i) {
      for (size_t p = bounds[i]; p < bounds[i + 1]; ++p) {
        if (model.clamp_boundary(p) != bounds[i]) ++bad_clamp;
        if (model.next_grapheme(p) <= p) ++stuck;
        const size_t want_prev =
            p == bounds[i] ? (i == 0 ? 0 : bounds[i - 1]) : bounds[i];
        if (model.prev_grapheme(p) != want_prev) ++bad_prev;
      }
      if (model.next_grapheme(bounds[i]) != bounds[i + 1]) ++bad_next;
    }
  }
  CHECK(stuck == 0);
  CHECK(bad_next == 0);
  CHECK(bad_prev == 0);
  CHECK(bad_clamp == 0);
}

void test_text_edit_grapheme_word_cost() {
  const std::pair<const char*, std::string> kinds[] = {
      {"letters", "a"},
      {"flags", "\xF0\x9F\x87\xBA"},
      {"joiners", "\xE2\x80\x8D"},
      {"accents", "\xCC\x81"}};
  const size_t sizes[] = {1000, 2000, 4000};
  for (const auto& [name, unit] : kinds) {
    (void)name;
    size_t prev_steps[3] = {};
    size_t next_steps[3] = {};
    for (size_t si = 0; si < 3; ++si) {
      std::string s = "a";
      for (size_t i = 0; i < sizes[si]; ++i) s += unit;
      TextEditModel model;
      model.set_text(s);
      model.reset_scan_steps();
      CHECK(model.prev_word(s.size()) == 0);
      prev_steps[si] = model.scan_steps();
      model.reset_scan_steps();
      CHECK(model.next_word(0) == s.size());
      next_steps[si] = model.scan_steps();
      CHECK(prev_steps[si] < s.size() * 30);
      CHECK(next_steps[si] < s.size() * 30);
    }
    CHECK(prev_steps[1] <= prev_steps[0] * 2 + 64);
    CHECK(prev_steps[2] <= prev_steps[1] * 2 + 64);
    CHECK(next_steps[1] <= next_steps[0] * 2 + 64);
    CHECK(next_steps[2] <= next_steps[1] * 2 + 64);
  }
}

void test_text_edit_midcluster_backspace() {
  const std::string us_u = "\xF0\x9F\x87\xBA";
  const std::string us_s = "\xF0\x9F\x87\xB8";
  const std::string zwj = "\xE2\x80\x8D";
  struct Case {
    const char* name;
    std::string before;
    std::string after;
    std::string typed;
    std::string expected;
  };
  const std::vector<Case> cases = {
      {"flag half", "ab", us_s, us_u, "ab" + us_s},
      {"flag before flag", "ab", us_u + us_s, us_u, "ab" + us_u + us_s},
      {"joiner", "ab", "cd", zwj, "acd"},
      {"cr before lf", "ab", "\ncd", "\r", "ab\ncd"}};
  for (const Case& tc : cases) {
    (void)tc.name;
    TextEditModel model;
    model.set_text(tc.before + tc.after);
    model.set_selection(tc.before.size(), tc.before.size());
    CHECK(model.caret() == tc.before.size());
    CHECK(model.insert_text(tc.typed, true));
    const std::string joined = model.text();
    const size_t joined_caret = model.caret();
    CHECK(model.clamp_boundary(joined_caret) < joined_caret);
    CHECK(model.backspace());
    CHECK(model.text() == tc.expected);
    CHECK(model.undo());
    CHECK(model.text() == joined);
    CHECK(model.caret() == joined_caret);
  }

  // Delete forward from inside a cluster keeps stopping at its end.
  {
    TextEditModel model;
    model.set_text("abcd");
    model.set_selection(2, 2);
    CHECK(model.insert_text(zwj, true));
    CHECK(model.caret() == 5);
    CHECK(model.delete_forward());
    CHECK(model.text() == "ab" + zwj + "d");
  }

  // An erase that joins two clusters leaves the caret inside the pair.
  {
    TextEditModel model;
    model.set_text(us_u + "x" + us_s);
    model.set_caret(us_u.size());
    CHECK(model.delete_forward());
    CHECK(model.text() == us_u + us_s);
    const size_t joined_caret = model.caret();
    CHECK(joined_caret == us_u.size());
    CHECK(model.clamp_boundary(joined_caret) < joined_caret);
    CHECK(model.backspace());
    CHECK(model.text() == us_s);
    CHECK(model.undo());
    CHECK(model.text() == us_u + us_s);
    CHECK(model.caret() == joined_caret);
  }

  // Word movement starts from the boundary immediately left of the position.
  {
    TextEditModel model;
    model.set_text("x a\xCC\x81" "b");
    CHECK(model.prev_grapheme(3) == 2);
    CHECK(model.prev_word(3) == 2);
    CHECK(model.prev_word(2) == 0);
  }

  // Random strings: prev_grapheme is the closest boundary strictly below pos.
  const std::vector<std::string> atoms = {
      "a", "Z", " ", "\n", "\r", ".", "\xC3\xA9", "\xCC\x81",
      "\xE2\x80\x8D", "\xEF\xB8\x8F", "\xF0\x9F\x87\xBA",
      "\xF0\x9F\x87\xB8", "\xF0\x9F\x91\xA9", "\xF0\x9F\x8F\xBD",
      "\x80", "\xF0\x9F", "\xE2"};
  std::mt19937 rng(11);
  int bad_prev = 0, bad_boundary = 0;
  for (int n = 0; n < 20000; ++n) {
    std::string s;
    for (int k = 1 + int(rng() % 9); k > 0; --k)
      s += atoms[rng() % atoms.size()];
    TextEditModel model;
    model.set_text(s);
    if (model.prev_grapheme(0) != 0) ++bad_prev;
    std::vector<size_t> bounds{0};
    for (uint32_t len : text::utf8::cluster_lengths(s))
      bounds.push_back(bounds.back() + len);
    for (size_t pos = 1; pos <= s.size(); ++pos) {
      const size_t prev = model.prev_grapheme(pos);
      if (prev >= pos || !std::binary_search(bounds.begin(), bounds.end(), prev))
        ++bad_prev;
      const auto next = std::upper_bound(bounds.begin(), bounds.end(), prev);
      if (next == bounds.end() || *next < pos) ++bad_boundary;
    }
  }
  CHECK(bad_prev == 0);
  CHECK(bad_boundary == 0);

  // Callers handle a caret inside a cluster: Left, Shift+Left and Ctrl+Left.
  const std::string half_flag = "ab" + us_s;
  {
    TextAreaFixture f;
    auto place_midcluster = [&](const std::string& initial, size_t at,
                                const std::string& typed) {
      f.area->set_text(initial);
      f.root.dispatch_key(key_down(kKeyHome, true));
      for (size_t i = 0; i < at; ++i)
        f.root.dispatch_key(key_down(kKeyRight));
      CHECK(f.area->caret() == at);
      f.area->ime_composition_commit(typed);
    };
    place_midcluster(half_flag, 2, us_u);
    CHECK(f.area->caret() == 6);
    f.root.dispatch_key(key_down(kKeyLeft));
    CHECK(f.area->caret() == 2);

    place_midcluster(half_flag, 2, us_u);
    CHECK(f.area->caret() == 6);
    f.root.dispatch_key(key_down(kKeyLeft, false, true));
    CHECK(f.area->caret() == 2);
    CHECK(f.area->selection().begin == 2 && f.area->selection().end == 6);

    place_midcluster("x " + us_s, 2, us_u);
    CHECK(f.area->caret() == 6);
    f.root.dispatch_key(key_down(kKeyLeft, true));
    CHECK(f.area->caret() == 2);

    place_midcluster(half_flag, 2, us_u);
    CHECK(f.area->caret() == 6);
    f.root.dispatch_key(key_down(kKeyBackspace));
    CHECK(f.area->text() == half_flag);
    f.root.dispatch_key(key_down('Z', false, false, true));
    CHECK(f.area->text() == "ab" + us_u + us_s);
    CHECK(f.area->caret() == 6);
  }
  {
    RootView root;
    root.set_size({300, 100});
    auto* field = root.add_child(std::make_unique<TextField>());
    field->set_bounds({0, 0, 200, 30});
    root.set_focus(field);
    field->set_text(half_flag);
    root.dispatch_key(key_down(kKeyHome));
    root.dispatch_key(key_down(kKeyRight));
    root.dispatch_key(key_down(kKeyRight));
    CHECK(field->caret() == 2);
    field->ime_composition_commit(us_u);
    CHECK(field->caret() == 6);
    root.dispatch_key(key_down(kKeyLeft));
    CHECK(field->caret() == 2);

    field->set_text(half_flag);
    root.dispatch_key(key_down(kKeyHome));
    root.dispatch_key(key_down(kKeyRight));
    root.dispatch_key(key_down(kKeyRight));
    field->ime_composition_commit(us_u);
    CHECK(field->caret() == 6);
    root.dispatch_key(key_down(kKeyLeft, false, true));
    CHECK(field->caret() == 2);
    CHECK(field->selection().begin == 2 && field->selection().end == 6);
  }
}

void test_text_area_wrap_caret_side() {
  {
    TextAreaFixture f;
    f.area->set_bounds({0, 0, 120, 200});
    f.area->set_text(
        "alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu");
    f.root.dispatch_key(key_down(kKeyHome, false, false, true));
    const Rect start = f.area->ime_caret_rect();
    f.root.dispatch_key(key_down(kKeyEnd));
    const size_t end_byte = f.area->caret();
    const Rect first_end = f.area->ime_caret_rect();
    CHECK(first_end.y > start.y - 0.01f);
    CHECK(first_end.x > start.x + 1.0f);
    f.root.dispatch_key(key_down(kKeyEnd));
    const Rect second_end = f.area->ime_caret_rect();
    CHECK(f.area->caret() == end_byte);
    CHECK(std::fabs(second_end.y - first_end.y) < 0.01f);
    CHECK(std::fabs(second_end.x - first_end.x) < 0.01f);
    f.root.dispatch_key(key_down(kKeyEnd));
    CHECK(f.area->caret() == end_byte);
    CHECK(std::fabs(f.area->ime_caret_rect().y - first_end.y) < 0.01f);
  }
  {
    TextAreaFixture f;
    f.area->set_bounds({0, 0, 120, 400});
    f.area->set_text(std::string(100, 'm'));
    f.root.dispatch_key(key_down(kKeyEnd, false, false, true));
    Rect prev = f.area->ime_caret_rect();
    for (int i = 0; i < 4; ++i) {
      f.root.dispatch_key(key_down(kKeyUp));
      const Rect cur = f.area->ime_caret_rect();
      CHECK(cur.y < prev.y - 1.0f);
      CHECK(std::fabs((prev.y - cur.y) - prev.h) < 0.6f);
      CHECK(std::fabs(cur.x - prev.x) < 0.6f);
      prev = cur;
    }
  }
  {
    TextAreaFixture f;
    f.area->set_bounds({0, 0, 120, 400});
    f.area->set_text(std::string(100, 'm'));
    f.root.dispatch_key(key_down(kKeyHome, false, false, true));
    f.root.dispatch_key(key_down(kKeyRight));
    f.root.dispatch_key(key_down(kKeyEnd));
    const size_t end1 = f.area->caret();
    const Rect rect1 = f.area->ime_caret_rect();
    f.root.dispatch_key(key_down(kKeyEnd));
    CHECK(f.area->caret() == end1);
    f.root.dispatch_key(key_down(kKeyDown));
    const Rect rect2 = f.area->ime_caret_rect();
    CHECK(std::fabs((rect2.y - rect1.y) - rect1.h) < 0.6f);
    CHECK(std::fabs(rect2.x - rect1.x) < 0.6f);
    f.root.dispatch_key(key_down(kKeyDown));
    const Rect rect3 = f.area->ime_caret_rect();
    CHECK(std::fabs((rect3.y - rect2.y) - rect2.h) < 0.6f);
  }
  {
    TextAreaFixture f;
    f.area->set_bounds({0, 0, 120, 200});
    f.area->set_text(
        "alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu");
    f.root.dispatch_mouse(mouse(MouseKind::Down, 118, 10, MouseButton::Left));
    f.root.dispatch_mouse(mouse(MouseKind::Up, 118, 10, MouseButton::Left));
    const Rect clicked = f.area->ime_caret_rect();
    CHECK(clicked.y < f.area->bounds().h / 2);
    f.root.dispatch_key(key_down(kKeyHome));
    CHECK(std::fabs(f.area->ime_caret_rect().y - clicked.y) < 0.6f);
  }
}

class CountingParentView final : public View {
 public:
  int layouts = 0;
  void layout() override { ++layouts; }
};

void test_text_area_wheel_relayout_and_growth() {
  {
    TextAreaFixture f;
    f.area->set_bounds({0, 0, 300, 60});
    std::string text;
    for (int i = 0; i < 40; ++i) text += "line\n";
    f.area->set_text(text);
    f.root.dispatch_key(key_down(kKeyEnd, false, false, true));
    const float at_end = f.area->scroll_offset();
    for (int i = 0; i < 5; ++i) {
      f.root.dispatch_mouse(
          {MouseKind::Wheel, {20, 20}, MouseButton::None, 3});
    }
    const float wheeled = f.area->scroll_offset();
    CHECK(wheeled != at_end);
    f.area->layout();
    CHECK(f.area->scroll_offset() == wheeled);
  }
  {
    RootView root;
    root.set_size({400, 300});
    auto* parent = root.add_child(std::make_unique<CountingParentView>());
    parent->set_bounds({0, 0, 400, 300});
    auto* area = parent->add_child(std::make_unique<TextArea>());
    area->set_bounds({0, 0, 300, area->preferred_height_for_width(300)});
    root.set_focus(area);
    root.dispatch_key(char_key('a'));
    parent->layouts = 0;
    const float before = area->preferred_height_for_width(300);
    root.dispatch_key(key_down(kKeyEnter));
    const float after = area->preferred_height_for_width(300);
    CHECK(after > before);
    CHECK(parent->layouts >= 1);
    parent->layouts = 0;
    root.dispatch_key(char_key('b'));
    CHECK(std::fabs(area->preferred_height_for_width(300) - after) < 0.01f);
    CHECK(parent->layouts == 0);
    root.dispatch_key(key_down(kKeyBackspace));
    CHECK(parent->layouts == 0);
    root.dispatch_key(key_down(kKeyBackspace));
    CHECK(parent->layouts >= 1);
  }
}

void test_text_area_composition_layout() {
  TextAreaFixture fresh;
  fresh.area->set_bounds({0, 0, 120, 60});
  fresh.area->set_max_lines(10);
  fresh.area->set_text("first\nsecond\nthird");
  NullCanvas fc;
  fresh.root.dispatch_paint(fc);
  float fresh_first = 1e9f;
  float fresh_second = -1.0f;
  for (size_t i = 0; i < fc.texts.size(); ++i) {
    fresh_first = std::min(fresh_first, fc.text_positions[i].y);
    if (fc.texts[i] == "second") fresh_second = fc.text_positions[i].y;
  }
  CHECK(fresh_second > fresh_first);
  const float line_h = ui_line_height(FontSpec{13});
  const float one_line = line_h + 12.0f;

  // Build a composition wider than the 100 px content area so it always
  // wraps, and keep only one line visible so its caret always needs to
  // scroll regardless of the platform font's metrics.
  std::string composition = "composed words that need several lines";
  while (composition.size() < 400 &&
         measure_ui_text("first" + composition, FontSpec{13}) <= 100.0f)
    composition += " more words";

  TextAreaFixture f;
  f.area->set_bounds({0, 0, 120, one_line});
  f.area->set_max_lines(10);
  f.area->set_text("first\nsecond\nthird");
  f.root.dispatch_key(key_down(kKeyHome, false, false, true));
  f.root.dispatch_key(key_down(kKeyEnd));
  const float before = f.area->preferred_height_for_width(120);
  f.area->ime_composition_begin();
  IMEComposition comp;
  comp.text = composition;
  comp.caret = comp.text.size();
  comp.spans.push_back({0, 8, false});
  comp.spans.push_back({9, comp.text.size(), true});
  f.area->ime_composition_update(comp);
  const float after = f.area->preferred_height_for_width(120);
  CHECK(after > before);
  NullCanvas c;
  f.root.dispatch_paint(c);
  float first_y = 1e9f;
  float second_y = -1.0f;
  bool has_composition = false;
  for (size_t i = 0; i < c.texts.size(); ++i) {
    first_y = std::min(first_y, c.text_positions[i].y);
    if (c.texts[i].find("composed") != std::string::npos ||
        c.texts[i].find("words") != std::string::npos ||
        c.texts[i].find("several") != std::string::npos)
      has_composition = true;
    if (c.texts[i] == "second") second_y = c.text_positions[i].y;
  }
  CHECK(has_composition);
  CHECK(second_y > first_y + line_h);
  CHECK((second_y - first_y) > (fresh_second - fresh_first) + 0.6f);
  const Rect caret = f.area->ime_caret_rect();
  CHECK(f.area->scroll_offset() > 0);
  CHECK(caret.y >= -0.5f);
  CHECK(caret.y + caret.h <= f.area->bounds().h + 0.5f);
  f.area->ime_composition_cancel();
  CHECK(std::fabs(f.area->preferred_height_for_width(120) - before) < 0.6f);
}

void test_text_area_callback_lifetimes() {
  {
    TextAreaFixture f;
    std::string seen;
    f.area->set_on_changed([&](const std::string& t) {
      seen = t;
      if (!t.empty()) f.area->set_text("");
    });
    f.root.dispatch_key(char_key('x'));
    CHECK(seen == "x");
    CHECK(f.area->text().empty());
  }
  {
    TextAreaFixture f;
    int calls = 0;
    f.area->set_on_changed([&](const std::string&) {
      ++calls;
      f.area->set_on_changed({});
    });
    f.root.dispatch_key(char_key('x'));
    CHECK(calls == 1 && f.area->text() == "x");
    f.root.dispatch_key(char_key('y'));
    CHECK(calls == 1 && f.area->text() == "xy");
  }
  {
    TextAreaFixture f;
    TextArea* area = f.area;
    bool called = false;
    area->set_on_changed([&](const std::string& t) {
      called = (t == "x");
      f.root.remove_child(f.area);
      f.area = nullptr;
    });
    f.root.dispatch_key(char_key('x'));
    CHECK(called);
    CHECK(f.root.children().empty());
  }
  {
    TextAreaFixture f;
    f.area->set_submit_on_enter(true);
    std::string submitted;
    f.area->set_on_submit([&](const std::string& t) {
      submitted = t;
      f.root.remove_child(f.area);
      f.area = nullptr;
    });
    f.root.dispatch_key(char_key('x'));
    f.root.dispatch_key(key_down(kKeyEnter));
    CHECK(submitted == "x");
    CHECK(f.root.children().empty());
  }
  {
    TextAreaFixture f;
    f.area->set_submit_on_enter(true);
    int calls = 0;
    std::string seen;
    f.area->set_on_submit([&](const std::string& t) {
      ++calls;
      seen = t;
      f.area->set_text("");
      f.area->set_on_submit({});
    });
    f.root.dispatch_key(char_key('x'));
    f.root.dispatch_key(key_down(kKeyEnter));
    CHECK(seen == "x");
    CHECK(calls == 1);
    CHECK(f.area->text().empty());
  }
  {
    TextAreaFixture f;
    TextArea* area = f.area;
    area->set_key_hook([&](const KeyEvent&) {
      f.root.remove_child(area);
      return false;
    });
    f.root.dispatch_key(char_key('x'));
    CHECK(f.root.children().empty());
  }
  {
    TextAreaFixture f;
    TextArea* area = f.area;
    area->set_key_hook([&](const KeyEvent&) {
      f.root.remove_child(area);
      return true;
    });
    f.root.dispatch_key(char_key('x'));
    CHECK(f.root.children().empty());
  }
  {
    TextAreaFixture f;
    int calls = 0;
    f.area->set_key_hook([&](const KeyEvent& e) {
      if (e.kind == KeyKind::Down) {
        ++calls;
        f.area->set_key_hook({});
      }
      return false;
    });
    f.root.dispatch_key(key_down(kKeyLeft));
    CHECK(calls == 1);
    f.root.dispatch_key(key_down(kKeyLeft));
    CHECK(calls == 1);
  }
  {
    TextAreaFixture f;
    f.area->set_text("ab");
    f.area->set_key_hook([&](const KeyEvent& e) {
      if (e.kind == KeyKind::Char) f.area->set_text("hooked");
      return false;
    });
    f.root.dispatch_key(char_key('x'));
    CHECK(f.area->text() == "hookedx");
  }
  {
    RootView root;
    root.set_size({200, 100});
    auto* field = root.add_child(std::make_unique<TextField>());
    field->set_bounds({0, 0, 100, 30});
    root.set_focus(field);
    std::string seen;
    field->set_on_changed([&](const std::string& t) {
      seen = t;
      if (!t.empty()) field->set_text("");
    });
    root.dispatch_key(char_key('x'));
    CHECK(seen == "x");
    CHECK(field->text().empty());
  }
  {
    RootView root;
    root.set_size({200, 100});
    auto* field = root.add_child(std::make_unique<TextField>());
    field->set_bounds({0, 0, 100, 30});
    root.set_focus(field);
    bool called = false;
    field->set_on_changed([&](const std::string&) {
      called = true;
      root.remove_child(field);
    });
    root.dispatch_key(char_key('x'));
    CHECK(called);
    CHECK(root.children().empty());
  }
  {
    RootView root;
    root.set_size({200, 100});
    auto* field = root.add_child(std::make_unique<TextField>());
    field->set_bounds({0, 0, 100, 30});
    root.set_focus(field);
    std::string seen;
    field->set_on_submit([&](const std::string& t) {
      seen = t;
      field->set_text("");
      field->set_on_submit({});
    });
    root.dispatch_key(char_key('x'));
    root.dispatch_key(key_down(kKeyEnter));
    CHECK(seen == "x");
    CHECK(field->text().empty());
  }
  {
    RootView root;
    root.set_size({200, 100});
    auto* field = root.add_child(std::make_unique<TextField>());
    field->set_bounds({0, 0, 100, 30});
    root.set_focus(field);
    std::string seen;
    field->set_on_submit([&](const std::string& t) {
      seen = t;
      root.remove_child(field);
    });
    root.dispatch_key(char_key('x'));
    root.dispatch_key(key_down(kKeyEnter));
    CHECK(seen == "x");
    CHECK(root.children().empty());
  }
}

void test_text_area_paint_culling() {
  RootView root;
  root.set_size({320, 120});
  auto* area = root.add_child(std::make_unique<TextArea>());
  area->set_bounds({0, 0, 300, 120});
  root.set_focus(area);
  area->set_max_lines(1000);

  std::string lines;
  for (int i = 0; i < 3000; ++i) lines += "line\n";
  area->set_text(lines);
  area->select_all();
  NullCanvas c;
  root.dispatch_paint(c);
  CHECK(!c.texts.empty());
  CHECK(c.texts.size() < 100);
  CHECK(c.fills < 100);

  std::string paragraph;
  for (int i = 0; i < 3000; ++i) paragraph += "word ";
  area->set_text(paragraph);
  area->select_all();
  NullCanvas c2;
  root.dispatch_paint(c2);
  CHECK(!c2.texts.empty());
  CHECK(c2.texts.size() < 100);
  CHECK(c2.fills < 100);
}

struct TextAreaFuzzFixture {
  RootView root;
  FakeClipboard clip;
  TextArea* area = nullptr;

  TextAreaFuzzFixture() {
    root.set_size({400, 300});
    area = root.add_child(std::make_unique<TextArea>());
    area->set_bounds({0, 0, 140, 90});
    area->set_clipboard(&clip);
    root.set_focus(area);
    area->set_max_lines(1000);
  }

  void press(uint32_t vk, bool ctrl = false, bool shift = false) {
    root.dispatch_key({KeyKind::Down, 0, vk, ctrl, false, shift, ctrl});
  }
};

void test_text_area_random_matches_fresh() {
  std::mt19937 rng(0xC0FFEEu);
  const std::vector<std::string> bits = {
      "a", "word ", "\n", "\r", "\r\n", "\xc3\xa9", "e\xcc\x81", "\xcc\x81",
      "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9", "\xe2\x80\x8d", "\xff",
      "\xe4\xb8\xad\xe6\x96\x87", "\xf0\x9f\x87\xba\xf0\x9f\x87\xb8", "\t",
      "a long run of words that wraps "};
  TextAreaFuzzFixture main;
  for (int step = 0; step < 300; ++step) {
    const unsigned op = rng() % 14;
    const bool shift = rng() % 3 == 0;
    switch (op) {
      case 0:
      case 1:
      case 2:
      case 3:
        main.area->ime_composition_commit(bits[rng() % bits.size()]);
        break;
      case 4: main.press(kKeyBackspace); break;
      case 5: main.press(kKeyDelete); break;
      case 6: main.press(kKeyLeft, rng() % 2, shift); break;
      case 7: main.press(kKeyRight, rng() % 2, shift); break;
      case 8: main.press(kKeyUp, false, shift); break;
      case 9: main.press(kKeyDown, false, shift); break;
      case 10:
        main.root.dispatch_key(
            {KeyKind::Down, 0, 'Z', false, false, shift, true});
        break;
      case 11: main.press(kKeyEnter); break;
      case 12:
        main.root.dispatch_mouse(
            {MouseKind::Down,
             {static_cast<float>(rng() % 140),
              static_cast<float>(rng() % 90)},
             MouseButton::Left, 0});
        main.root.dispatch_mouse(
            {MouseKind::Up, {1, 1}, MouseButton::Left, 0});
        break;
      case 13:
        main.press(rng() % 2 ? kKeyPageUp : kKeyPageDown, false, shift);
        break;
    }
    if (main.area->text().size() > 3000) main.area->set_text("");
    CHECK(main.area->text().find('\r') == std::string::npos);

    TextAreaFuzzFixture fresh;
    fresh.area->set_text(main.area->text());
    const float ha = main.area->preferred_height_for_width(140);
    const float hb = fresh.area->preferred_height_for_width(140);
    CHECK(std::fabs(ha - hb) < 0.01f);

    main.root.dispatch_key(
        {KeyKind::Down, 0, kKeyHome, false, false, false, true});
    fresh.root.dispatch_key(
        {KeyKind::Down, 0, kKeyHome, false, false, false, true});
    NullCanvas ca;
    NullCanvas cb;
    main.root.dispatch_paint(ca);
    fresh.root.dispatch_paint(cb);
    CHECK(ca.texts.size() == cb.texts.size());
    if (ca.texts.size() == cb.texts.size()) {
      for (size_t i = 0; i < ca.texts.size(); ++i) {
        CHECK(ca.texts[i] == cb.texts[i]);
        CHECK(std::fabs(ca.text_positions[i].x - cb.text_positions[i].x) <
              0.01f);
        CHECK(std::fabs(ca.text_positions[i].y - cb.text_positions[i].y) <
              0.01f);
      }
    }

    main.root.dispatch_key(
        {KeyKind::Down, 0, kKeyEnd, false, false, false, true});
    fresh.root.dispatch_key(
        {KeyKind::Down, 0, kKeyEnd, false, false, false, true});
    const Rect ra = main.area->ime_caret_rect();
    const Rect rb = fresh.area->ime_caret_rect();
    CHECK(std::fabs(ra.x - rb.x) < 0.01f);
    CHECK(std::fabs(ra.y - rb.y) < 0.01f);
    CHECK(std::fabs(ra.w - rb.w) < 0.01f);
    CHECK(std::fabs(ra.h - rb.h) < 0.01f);
  }
}

void test_view_removal_clears_focus() {
  RootView root;
  root.set_size({200, 100});
  auto* tf = root.add_child(std::make_unique<TextField>());
  tf->set_bounds({0, 0, 100, 30});
  root.set_focus(tf);
  CHECK(root.focused() == tf);
  root.remove_child(tf);  // destroys
  CHECK(root.focused() == nullptr);
}

bool same_colors(const ThemeColors& a, const ThemeColors& b) {
  return a.chrome.r == b.chrome.r && a.chrome.g == b.chrome.g &&
         a.chrome.b == b.chrome.b && a.accent.r == b.accent.r &&
         a.accent.g == b.accent.g && a.accent.b == b.accent.b &&
         a.field_bg.r == b.field_bg.r && a.button.r == b.button.r;
}

void test_theme_override() {
  // Native palette is stable across calls.
  const ThemeColors& native = Theme::colors();
  CHECK(&Theme::colors() == &native);

  // Every role must be a real color on every platform (no zero channels
  // across the board, selection wash must be translucent).
  CHECK(!(native.text.r == 0 && native.text.g == 0 && native.text.b == 0 &&
          native.accent.r == 0 && native.accent.g == 0 &&
          native.accent.b == 0));
  CHECK(native.selection.a < 255);

  ThemeColors custom = native;
  custom.chrome = Color::rgb(1, 2, 3);
  custom.accent = Color::rgb(9, 8, 7);
  Theme::set_override(custom);
  CHECK(Theme::colors().chrome.r == 1 && Theme::colors().chrome.g == 2);
  CHECK(Theme::colors().accent.b == 7);

  Theme::clear_override();
  CHECK(same_colors(Theme::colors(), native));
}

void test_a11y_snapshot() {
  RootView root;
  root.set_size({300, 200});
  auto* group = root.add_child(std::make_unique<View>());
  group->set_bounds({10, 10, 200, 180});
  auto* btn = group->add_child(std::make_unique<Button>("Save"));
  btn->set_bounds({20, 20, 80, 28});
  auto* tf = group->add_child(std::make_unique<TextField>());
  tf->set_bounds({20, 60, 160, 30});
  tf->set_placeholder("Name");
  tf->set_text("Ada");
  auto* hidden = group->add_child(std::make_unique<Button>("Ghost"));
  hidden->set_bounds({20, 100, 80, 28});
  hidden->set_visible(false);

  a11y::Node tree = a11y::snapshot(root);
  CHECK(tree.role == a11y::Role::Group);
  CHECK(tree.bounds.w == 300 && tree.bounds.h == 200);
  // Hidden button skipped: group is unexposed, so only btn + tf appear.
  CHECK(tree.children.size() == 2);

  const a11y::Node& b = tree.children[0];
  CHECK(b.role == a11y::Role::Button);
  CHECK(b.name == "Save");
  CHECK(b.enabled && !b.focused);
  // Bounds accumulated through the unexposed group: (10+20, 10+20).
  CHECK(b.bounds.x == 30 && b.bounds.y == 30);
  CHECK(b.bounds.w == 80 && b.bounds.h == 28);

  const a11y::Node& f = tree.children[1];
  CHECK(f.role == a11y::Role::TextField);
  CHECK(f.name == "Name");
  CHECK(f.value == "Ada");

  root.set_focus(tf);
  tree = a11y::snapshot(root);
  CHECK(tree.children[1].focused);
  CHECK(!tree.children[0].focused);

  btn->set_enabled(false);
  tree = a11y::snapshot(root);
  CHECK(!tree.children[0].enabled);
}

void test_a11y_actions() {
  RootView root;
  root.set_size({420, 320});

  int clicks = 0;
  auto* button = root.add_child(std::make_unique<Button>("Save"));
  button->set_bounds({10, 10, 80, 28});
  button->set_default(true);
  button->set_on_click([&] { ++clicks; });

  bool check_value = true;
  auto* check = root.add_child(std::make_unique<CheckBox>("Wrap", true));
  check->set_bounds({10, 44, 120, 24});
  check->set_on_toggled([&](bool on) { check_value = on; });

  int radio_count = 0;
  auto* radio = root.add_child(std::make_unique<RadioButton>("Alpha", false));
  radio->set_bounds({10, 74, 120, 24});
  radio->set_on_selected([&] { ++radio_count; });

  bool switch_value = false;
  auto* sw = root.add_child(std::make_unique<Switch>("Sync", false));
  sw->set_bounds({10, 104, 120, 24});
  sw->set_on_toggled([&](bool on) { switch_value = on; });

  bool field_changed = false;
  auto* field = root.add_child(std::make_unique<TextField>());
  field->set_bounds({10, 134, 170, 28});
  field->set_placeholder("Name");
  field->set_text("Ada");
  field->set_on_changed([&](const std::string&) { field_changed = true; });

  double slider_value = -1.0;
  auto* slider = root.add_child(std::make_unique<Slider>());
  slider->set_bounds({10, 172, 180, 24});
  slider->set_range(0.0, 10.0);
  slider->set_step(2.0);
  slider->set_value(4.0);
  slider->set_on_changed([&](double v) { slider_value = v; });

  auto* progress = root.add_child(std::make_unique<ProgressBar>(0.25f));
  progress->set_bounds({10, 204, 180, 16});

  int combo_changed = -1;
  auto* combo = root.add_child(std::make_unique<ComboBox>());
  combo->set_bounds({10, 230, 160, 26});
  combo->set_items({"Alpha", "Beta", "Gamma"});
  combo->set_selected(0);
  combo->set_on_changed(
      [&](int index, const std::string&) { combo_changed = index; });

  int tab_changed = -1;
  auto* tabs = root.add_child(std::make_unique<Tabs>());
  tabs->set_bounds({220, 10, 180, 180});
  tabs->add_tab("One", std::make_unique<View>());
  tabs->add_tab("Two", std::make_unique<View>());
  tabs->set_on_changed([&](int index) { tab_changed = index; });

  CHECK(button->a11y_id() != check->a11y_id());

  auto load = [&](a11y::Role role) -> std::optional<a11y::Node> {
    const a11y::Node tree = a11y::snapshot(root);
    for (const a11y::Node& node : tree.children)
      if (node.role == role) return node;
    return std::nullopt;
  };

  std::optional<a11y::Node> b = load(a11y::Role::Button);
  std::optional<a11y::Node> cb = load(a11y::Role::CheckBox);
  std::optional<a11y::Node> rb = load(a11y::Role::RadioButton);
  std::optional<a11y::Node> sw_node = load(a11y::Role::Switch);
  std::optional<a11y::Node> tf = load(a11y::Role::TextField);
  std::optional<a11y::Node> sl = load(a11y::Role::Slider);
  std::optional<a11y::Node> pb = load(a11y::Role::ProgressBar);
  std::optional<a11y::Node> combo_node = load(a11y::Role::ComboBox);
  std::optional<a11y::Node> tab_node = load(a11y::Role::TabGroup);
  CHECK(b && cb && rb && sw_node && tf && sl && pb && combo_node && tab_node);

  if (b) {
    CHECK(a11y::has_action(b->actions, a11y::Action::Press));
    CHECK(a11y::has_action(b->actions, a11y::Action::Focus));
    CHECK(b->default_action);
    CHECK(a11y::perform(root, b->id, a11y::Action::Press));
    CHECK(clicks == 1);
  }
  if (cb) {
    CHECK(cb->checkable && cb->checked && !cb->mixed);
    CHECK(a11y::has_action(cb->actions, a11y::Action::Toggle));
    CHECK(a11y::perform(root, cb->id, a11y::Action::Toggle));
    CHECK(!check_value && check->checked() == false);
    check->set_indeterminate(true);
    cb = load(a11y::Role::CheckBox);
    CHECK(cb && cb->mixed && !cb->checked);
    CHECK(a11y::perform(root, cb->id, a11y::Action::Toggle));
    CHECK(check->checked() && !check->indeterminate());
    CHECK(check_value);
    check->set_enabled(false);
    CHECK(!a11y::perform(root, cb->id, a11y::Action::Toggle));
    check->set_enabled(true);
  }
  if (rb) {
    CHECK(rb->checkable && !rb->checked && !rb->selected);
    CHECK(a11y::has_action(rb->actions, a11y::Action::Select));
    CHECK(a11y::has_action(rb->actions, a11y::Action::Press));
    CHECK(a11y::perform(root, rb->id, a11y::Action::Select));
    CHECK(radio->selected() && radio_count == 1);
    rb = load(a11y::Role::RadioButton);
    CHECK(rb && rb->selected && rb->checked);
  }
  if (sw_node) {
    CHECK(sw_node->checkable && !sw_node->checked);
    CHECK(a11y::perform(root, sw_node->id, a11y::Action::Toggle));
    CHECK(sw->on() && switch_value);
    sw_node = load(a11y::Role::Switch);
    CHECK(sw_node && sw_node->checked);
  }
  if (tf) {
    CHECK(tf->editable && !tf->read_only);
    CHECK(a11y::has_action(tf->actions, a11y::Action::SetValue));
    CHECK(tf->has_text_selection && tf->selection_start == tf->selection_end);
    CHECK(a11y::perform(root, tf->id, a11y::Action::Focus));
    CHECK(root.focused() == field);
    CHECK(a11y::perform(root, tf->id, a11y::Action::SetValue, "Grace"));
    CHECK(field->text() == "Grace" && field_changed);
    field->select_all();
    tf = load(a11y::Role::TextField);
    CHECK(tf && tf->focused && tf->value == "Grace");
    CHECK(tf && tf->has_text_selection && tf->selection_start == 0 &&
          tf->selection_end == 5);
    field->set_password(true);
    tf = load(a11y::Role::TextField);
    CHECK(tf && tf->value.empty());
    field->set_password(false);
  }
  if (sl) {
    CHECK(sl->has_range && sl->min_value == 0 && sl->max_value == 10 &&
          sl->step == 2 && sl->range_value == 4);
    CHECK(a11y::has_action(sl->actions, a11y::Action::Increment));
    CHECK(a11y::perform(root, sl->id, a11y::Action::Increment));
    CHECK(slider->value() == 6 && slider_value == 6);
    CHECK(a11y::perform(root, sl->id, a11y::Action::Decrement));
    CHECK(slider->value() == 4 && slider_value == 4);
    CHECK(a11y::perform(root, sl->id, a11y::Action::SetValue, {}, 100));
    CHECK(slider->value() == 10 && slider_value == 10);
    sl = load(a11y::Role::Slider);
    CHECK(sl && sl->range_value == 10);
  }
  if (pb) {
    CHECK(pb->has_range && pb->min_value == 0 && pb->max_value == 1);
    CHECK(pb->range_value == 0.25f);
    CHECK(pb->read_only);
    CHECK(!a11y::has_action(pb->actions, a11y::Action::SetValue));
    CHECK(!a11y::perform(root, pb->id, a11y::Action::SetValue, {}, 0.5));
  }
  if (combo_node) {
    CHECK(combo_node->expandable && !combo_node->expanded);
    CHECK(a11y::has_action(combo_node->actions, a11y::Action::Expand));
    CHECK(a11y::has_action(combo_node->actions, a11y::Action::SetValue));
    CHECK(a11y::perform(root, combo_node->id, a11y::Action::SetValue,
                        "Gamma"));
    CHECK(combo->selected() == 2 && combo_changed == 2);
    CHECK(!a11y::perform(root, combo_node->id, a11y::Action::SetValue,
                         "Missing"));
  }
  if (tab_node) {
    CHECK(tab_node->value == "One");
    CHECK(a11y::has_action(tab_node->actions, a11y::Action::Increment));
    CHECK(a11y::perform(root, tab_node->id, a11y::Action::Increment));
    CHECK(tabs->selected() == 1 && tab_changed == 1);
    tab_node = load(a11y::Role::TabGroup);
    CHECK(tab_node && tab_node->value == "Two");
    CHECK(a11y::perform(root, tab_node->id, a11y::Action::Decrement));
    CHECK(tabs->selected() == 0);
  }
  CHECK(!a11y::perform(root, 999999, a11y::Action::Press));

  check->set_visible(false);
  CHECK(!a11y::perform(root, check->a11y_id(), a11y::Action::Toggle));
  check->set_visible(true);
}

class ChangeListModel final : public ListView::Model {
 public:
  size_t count = 2;
  size_t row_count() const override { return count; }
  float row_height(size_t, float) const override { return 20.0f; }
  void bind_row(View&, size_t) override {}
};

void test_a11y_change_notifications() {
  class MockSink final : public a11y::ChangeSink {
   public:
    std::vector<std::vector<a11y::ChangeEvent>> batches;
    void on_changes(const std::vector<a11y::ChangeEvent>& events) override {
      batches.push_back(events);
    }
  };

  RootView root;
  root.set_size({400, 300});
  auto* tf = root.add_child(std::make_unique<TextField>());
  tf->set_bounds({10, 10, 160, 30});
  tf->set_placeholder("Name");
  tf->set_text("Ada");
  auto* cb = root.add_child(std::make_unique<CheckBox>("Wrap", false));
  cb->set_bounds({10, 46, 140, 24});
  auto* tabs = root.add_child(std::make_unique<Tabs>());
  tabs->set_bounds({220, 10, 160, 140});
  tabs->add_tab("One", std::make_unique<View>());
  tabs->add_tab("Two", std::make_unique<View>());
  auto* sv = root.add_child(std::make_unique<ScrollView>());
  sv->set_bounds({10, 80, 180, 60});
  auto* lv = static_cast<ListView*>(
      sv->set_contents(std::make_unique<ListView>()));
  ChangeListModel model;
  lv->set_model(&model);
  lv->set_row_factory([] { return std::make_unique<View>(); });
  sv->layout();
  root.set_focus(nullptr);

  MockSink sink;
  a11y::set_change_sink(&sink);
  auto pump = [] {
    detail::pump_loop_for_test(std::chrono::steady_clock::now());
  };

  // Focus changes notify both the old and new node.
  root.set_focus(tf);
  CHECK(sink.batches.empty());
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    const a11y::ChangeEvent& e = sink.batches[0][0];
    CHECK(e.node_id == tf->a11y_id());
    CHECK(e.changes == a11y::Change::Focused);
  }
  sink.batches.clear();

  // Multiple text mutations in one UI step coalesce per node and property.
  tf->set_text("A");
  tf->set_text("Al");
  tf->select_all();
  CHECK(sink.batches.empty());
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    const a11y::ChangeEvent& e = sink.batches[0][0];
    CHECK(e.node_id == tf->a11y_id());
    CHECK(e.changes ==
          (a11y::Change::Value | a11y::Change::Text));
  }
  sink.batches.clear();

  // Toggling a checkbox several times in the same step yields one event.
  cb->set_checked(true);
  cb->set_checked(false);
  cb->set_checked(true);
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    const a11y::ChangeEvent& e = sink.batches[0][0];
    CHECK(e.node_id == cb->a11y_id());
    CHECK(e.changes == (a11y::Change::Checked | a11y::Change::Value));
  }
  sink.batches.clear();

  // Selection changes coalesce on the tab group.
  tabs->set_selected(1);
  tabs->set_selected(0);
  tabs->set_selected(1);
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    const a11y::ChangeEvent& e = sink.batches[0][0];
    CHECK(e.node_id == tabs->a11y_id());
    CHECK(e.changes == (a11y::Change::Selection | a11y::Change::Value |
                        a11y::Change::Structure));
  }
  sink.batches.clear();

  // Appending and removing rows notify the list structure once per step.
  model.count = 3;
  lv->row_appended();
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    const a11y::ChangeEvent& e = sink.batches[0][0];
    CHECK(e.node_id == lv->a11y_id());
    CHECK(e.changes == a11y::Change::Structure);
  }
  sink.batches.clear();
  model.count = 2;
  lv->rows_removed(2, 1);
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    const a11y::ChangeEvent& e = sink.batches[0][0];
    CHECK(e.node_id == lv->a11y_id());
    CHECK(e.changes == a11y::Change::Structure);
  }
  sink.batches.clear();

  // Independent nodes coalesce into one batch with one entry each.
  tf->set_text("Grace");
  tf->set_text("Grace Hopper");
  cb->set_checked(false);
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 2);
  if (!sink.batches.empty() && sink.batches[0].size() == 2) {
    const a11y::ChangeEvent& a = sink.batches[0][0];
    const a11y::ChangeEvent& b = sink.batches[0][1];
    CHECK(a.node_id == tf->a11y_id() && b.node_id == cb->a11y_id());
    CHECK(a.changes == (a11y::Change::Value | a11y::Change::Text));
    CHECK(b.changes == (a11y::Change::Checked | a11y::Change::Value));
  }
  sink.batches.clear();

  // Showing or hiding a view changes its parent's accessibility children.
  class ExposedBox final : public View {
   public:
    bool a11y_exposed() const override { return true; }
  };
  auto* box = root.add_child(std::make_unique<ExposedBox>());
  auto* optional = box->add_child(std::make_unique<Label>("Optional"));
  pump();
  sink.batches.clear();
  optional->set_visible(false);
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    const a11y::ChangeEvent& e = sink.batches[0][0];
    CHECK(e.node_id == box->a11y_id());
    CHECK(e.changes == a11y::Change::Structure);
  }
  sink.batches.clear();
  optional->set_visible(true);
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    const a11y::ChangeEvent& e = sink.batches[0][0];
    CHECK(e.node_id == box->a11y_id());
    CHECK(e.changes == a11y::Change::Structure);
  }
  sink.batches.clear();

  // Setting the same text or placeholder again is not a change.
  auto* label = root.add_child(std::make_unique<Label>("Status"));
  auto* area = root.add_child(std::make_unique<TextArea>());
  area->set_placeholder("Notes");
  area->set_text("Body");
  pump();
  sink.batches.clear();
  label->set_text("Status");
  tf->set_text(tf->text());
  tf->set_placeholder("Name");
  area->set_text("Body");
  area->set_placeholder("Notes");
  pump();
  CHECK(sink.batches.empty());

  label->set_text("Ready");
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    const a11y::ChangeEvent& e = sink.batches[0][0];
    CHECK(e.node_id == label->a11y_id());
    CHECK(e.changes == a11y::Change::Name);
  }
  sink.batches.clear();
  tf->set_text("Ada Lovelace");
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    const a11y::ChangeEvent& e = sink.batches[0][0];
    CHECK(e.node_id == tf->a11y_id());
    CHECK(e.changes == (a11y::Change::Value | a11y::Change::Text));
  }
  sink.batches.clear();
  tf->set_placeholder("Full name");
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    const a11y::ChangeEvent& e = sink.batches[0][0];
    CHECK(e.node_id == tf->a11y_id());
    CHECK(e.changes == a11y::Change::Name);
  }
  sink.batches.clear();
  area->set_text("Body\nMore");
  area->set_placeholder("Notes here");
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    const a11y::ChangeEvent& e = sink.batches[0][0];
    CHECK(e.node_id == area->a11y_id());
    CHECK(e.changes ==
          (a11y::Change::Name | a11y::Change::Value | a11y::Change::Text));
  }
  sink.batches.clear();

  // With no sink registered, mutations schedule no notification work.
  a11y::set_change_sink(nullptr);
  tf->set_text("No listener");
  cb->set_checked(false);
  pump();
  CHECK(sink.batches.empty());
}

void test_a11y_dialogs() {
  class MockSink final : public a11y::ChangeSink {
   public:
    std::vector<std::vector<a11y::ChangeEvent>> batches;
    void on_changes(const std::vector<a11y::ChangeEvent>& events) override {
      batches.push_back(events);
    }
  };
  auto pump = [] {
    detail::pump_loop_for_test(std::chrono::steady_clock::now());
  };
  auto find_dialog = [](const a11y::Node& tree) -> const a11y::Node* {
    for (const auto& child : tree.children)
      if (child.role == a11y::Role::Dialog) return &child;
    return nullptr;
  };
  auto has_named_node = [](const a11y::Node& node, a11y::Role role,
                           const std::string& name) {
    std::vector<const a11y::Node*> stack{&node};
    while (!stack.empty()) {
      const a11y::Node* current = stack.back();
      stack.pop_back();
      if (current->role == role && current->name == name) return true;
      for (const auto& child : current->children) stack.push_back(&child);
    }
    return false;
  };

  RootView root;
  root.set_size({400, 300});
  DialogLayer* confirm = show_confirm(
      root, "Confirm delete", "Delete the key?",
      {.ok_label = "Delete", .cancel_label = "Cancel"});
  CHECK(confirm != nullptr);
  a11y::Node tree = a11y::snapshot(root);
  const a11y::Node* dialog = find_dialog(tree);
  CHECK(dialog != nullptr);
  if (dialog) {
    CHECK(dialog->role == a11y::Role::Dialog);
    CHECK(dialog->modal);
    CHECK(dialog->name == "Confirm delete");
    CHECK(dialog->description == "Delete the key?");
    CHECK(has_named_node(*dialog, a11y::Role::StaticText, "Confirm delete"));
    CHECK(has_named_node(*dialog, a11y::Role::StaticText, "Delete the key?"));
    CHECK(has_named_node(*dialog, a11y::Role::Button, "Delete"));
    CHECK(has_named_node(*dialog, a11y::Role::Button, "Cancel"));
  }
  confirm->close();

  DialogLayer::Options opts;
  opts.panel_size = {220, 100};
  opts.name = "Custom title";
  opts.description = "Custom description";
  auto panel = std::make_unique<View>();
  auto* ok = panel->add_child(std::make_unique<Button>("Panel OK"));
  ok->set_bounds({10, 10, 80, 24});
  DialogLayer* outer = DialogLayer::show(root, std::move(panel), opts);
  CHECK(outer != nullptr);
  tree = a11y::snapshot(root);
  dialog = find_dialog(tree);
  CHECK(dialog != nullptr);
  if (dialog) {
    CHECK(dialog->modal);
    CHECK(dialog->name == "Custom title");
    CHECK(dialog->description == "Custom description");
    CHECK(dialog->focused == false);
  }

  MockSink sink;
  a11y::set_change_sink(&sink);
  pump();
  sink.batches.clear();
  outer->set_accessible_name("Renamed title");
  outer->set_accessible_name("Renamed title");
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (sink.batches.size() == 1 && sink.batches[0].size() == 1) {
    CHECK(sink.batches[0][0].node_id == outer->a11y_id());
    CHECK(sink.batches[0][0].changes == a11y::Change::Name);
  }
  sink.batches.clear();
  outer->set_accessible_description("Renamed description");
  outer->set_accessible_description("Renamed description");
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (sink.batches.size() == 1 && sink.batches[0].size() == 1) {
    CHECK(sink.batches[0][0].node_id == outer->a11y_id());
    CHECK(sink.batches[0][0].changes == a11y::Change::Description);
  }
  a11y::set_change_sink(nullptr);

  DialogLayer::Options inner_opts;
  inner_opts.panel_size = {180, 80};
  inner_opts.name = "Inner title";
  inner_opts.description = "Inner description";
  DialogLayer* inner = DialogLayer::show(
      root, std::make_unique<View>(), inner_opts);
  CHECK(inner != nullptr);
  tree = a11y::snapshot(root);
  const a11y::Node* outer_node = nullptr;
  const a11y::Node* inner_node = nullptr;
  for (const auto& child : tree.children) {
    if (child.role != a11y::Role::Dialog) continue;
    if (child.id == outer->a11y_id()) outer_node = &child;
    if (child.id == inner->a11y_id()) inner_node = &child;
  }
  CHECK(outer_node != nullptr);
  CHECK(inner_node != nullptr);
  if (outer_node) {
    CHECK(outer_node->modal);
    CHECK(outer_node->name == "Renamed title");
    CHECK(outer_node->description == "Renamed description");
  }
  if (inner_node) {
    CHECK(inner_node->modal);
    CHECK(inner_node->name == "Inner title");
    CHECK(inner_node->description == "Inner description");
    CHECK(inner_node->focused);
  }
  inner->close();
  outer->close();

  DialogLayer* unnamed = DialogLayer::show(root, std::make_unique<View>(), {});
  CHECK(unnamed != nullptr);
  tree = a11y::snapshot(root);
  dialog = find_dialog(tree);
  CHECK(dialog != nullptr);
  if (dialog) {
    CHECK(dialog->role == a11y::Role::Dialog);
    CHECK(dialog->modal);
    CHECK(dialog->name.empty());
    CHECK(dialog->description.empty());
    CHECK(dialog->focused);
  }
  unnamed->close();
}

void test_a11y_password_and_names() {
  class MockSink final : public a11y::ChangeSink {
   public:
    std::vector<std::vector<a11y::ChangeEvent>> batches;
    void on_changes(const std::vector<a11y::ChangeEvent>& events) override {
      batches.push_back(events);
    }
  };
  auto pump = [] {
    detail::pump_loop_for_test(std::chrono::steady_clock::now());
  };
  auto find_node = [](const a11y::Node& tree, uint64_t id) {
    std::vector<const a11y::Node*> stack{&tree};
    while (!stack.empty()) {
      const a11y::Node* node = stack.back();
      stack.pop_back();
      if (node->id == id) return node;
      for (const auto& child : node->children) stack.push_back(&child);
    }
    return static_cast<const a11y::Node*>(nullptr);
  };
  auto walk_tree = [](const a11y::Node& tree, auto&& fn) {
    std::vector<const a11y::Node*> stack{&tree};
    while (!stack.empty()) {
      const a11y::Node* node = stack.back();
      stack.pop_back();
      fn(*node);
      for (const auto& child : node->children) stack.push_back(&child);
    }
  };

  RootView root;
  root.set_size({400, 300});
  auto* secret = root.add_child(std::make_unique<TextField>());
  secret->set_placeholder("Password");
  const std::string password = "sëcret-密码-7";
  secret->set_text(password);
  secret->select_all();
  secret->set_password(true);
  auto* area = root.add_child(std::make_unique<TextArea>());
  area->set_placeholder("Notes");
  area->set_text("Body");
  root.set_focus(secret);

  a11y::Node tree = a11y::snapshot(root);
  const a11y::Node* field_node = find_node(tree, secret->a11y_id());
  CHECK(field_node != nullptr);
  if (field_node) {
    CHECK(field_node->password);
    CHECK(field_node->value.empty());
    CHECK(!field_node->has_text_selection);
    CHECK(field_node->selection_start == 0 && field_node->selection_end == 0);
  }
  size_t password_codepoints = 0;
  for (unsigned char c : password)
    if ((c & 0xC0) != 0x80) ++password_codepoints;
  walk_tree(tree, [&](const a11y::Node& node) {
    CHECK(node.value.find(password) == std::string::npos);
    CHECK(node.name.find(password) == std::string::npos);
    CHECK(node.description.find(password) == std::string::npos);
    CHECK(node.selection_start != password.size());
    CHECK(node.selection_end != password.size());
    CHECK(node.selection_start != password_codepoints);
    CHECK(node.selection_end != password_codepoints);
  });
  const a11y::Node* area_node = find_node(tree, area->a11y_id());
  CHECK(area_node && !area_node->password);
  CHECK(a11y::perform(root, secret->a11y_id(), a11y::Action::SetValue,
                      "new-secret", 0));
  CHECK(secret->text() == "new-secret");
  tree = a11y::snapshot(root);
  field_node = find_node(tree, secret->a11y_id());
  CHECK(field_node && field_node->password && field_node->value.empty() &&
        !field_node->has_text_selection);
  secret->set_password(false);
  tree = a11y::snapshot(root);
  field_node = find_node(tree, secret->a11y_id());
  CHECK(field_node && !field_node->password &&
        field_node->value == "new-secret");

  MockSink sink;
  a11y::set_change_sink(&sink);
  pump();
  sink.batches.clear();
  secret->set_password(true);
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (sink.batches.size() == 1 && sink.batches[0].size() == 1) {
    CHECK(sink.batches[0][0].node_id == secret->a11y_id());
    CHECK(a11y::has_change(sink.batches[0][0].changes,
                           a11y::Change::Password));
  }
  sink.batches.clear();
  secret->set_password(true);
  pump();
  CHECK(sink.batches.empty());
  sink.batches.clear();
  secret->set_password(false);
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (sink.batches.size() == 1 && sink.batches[0].size() == 1) {
    CHECK(a11y::has_change(sink.batches[0][0].changes,
                           a11y::Change::Password));
  }
  a11y::set_change_sink(nullptr);

  auto* name_field = root.add_child(std::make_unique<TextField>());
  auto* text_area = root.add_child(std::make_unique<TextArea>());
  CHECK(name_field->a11y_name().empty());
  CHECK(text_area->a11y_name().empty());

  a11y::set_change_sink(&sink);
  pump();
  sink.batches.clear();
  name_field->set_accessible_name("Full name");
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (sink.batches.size() == 1 && sink.batches[0].size() == 1)
    CHECK(sink.batches[0][0].changes == a11y::Change::Name);
  CHECK(name_field->a11y_name() == "Full name");
  sink.batches.clear();
  name_field->set_accessible_name("Full name");
  name_field->set_placeholder("Name placeholder");
  pump();
  CHECK(sink.batches.empty());
  CHECK(name_field->a11y_name() == "Full name");
  name_field->set_accessible_name("");
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  CHECK(name_field->a11y_name() == "Name placeholder");
  sink.batches.clear();
  name_field->set_placeholder("Name placeholder");
  pump();
  CHECK(sink.batches.empty());
  name_field->set_placeholder("Other placeholder");
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  CHECK(name_field->a11y_name() == "Other placeholder");
  sink.batches.clear();
  name_field->set_accessible_name("Other placeholder");
  pump();
  CHECK(sink.batches.empty());
  CHECK(name_field->a11y_name() == "Other placeholder");

  text_area->set_placeholder("Notes placeholder");
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  CHECK(text_area->a11y_name() == "Notes placeholder");
  sink.batches.clear();
  text_area->set_accessible_name("Notes");
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  CHECK(text_area->a11y_name() == "Notes");
  sink.batches.clear();
  text_area->set_placeholder("Other notes");
  pump();
  CHECK(sink.batches.empty());
  CHECK(text_area->a11y_name() == "Notes");
  text_area->set_accessible_name("");
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  CHECK(text_area->a11y_name() == "Other notes");
  sink.batches.clear();
  text_area->set_accessible_name("Other notes");
  pump();
  CHECK(sink.batches.empty());
  a11y::set_change_sink(nullptr);
}

void test_ime_composition() {
  RootView root;
  root.set_size({300, 200});
  auto* tf = root.add_child(std::make_unique<TextField>());
  tf->set_bounds({10, 10, 160, 30});
  tf->set_text("ab");
  tf->set_on_changed([](const std::string&) {});
  root.set_focus(tf);
  CHECK(root.focused()->as_ime_target() == static_cast<IMETarget*>(tf));

  IMETarget* ime = tf;
  CHECK(!ime->ime_composing());
  ime->ime_composition_begin();
  CHECK(ime->ime_composing());

  IMEComposition comp;
  comp.text = "kumiko";
  comp.spans.push_back({0, 3, true});
  comp.spans.push_back({3, 6, false});
  comp.caret = 3;
  ime->ime_composition_update(comp);
  CHECK(tf->text() == "ab");  // preedit never touches the committed text
  CHECK(ime->ime_composing());

  // Caret rect tracks the composition caret (x past "ab" + "kum").
  const Rect r0 = ime->ime_caret_rect();
  comp.caret = 6;
  ime->ime_composition_update(comp);
  CHECK(ime->ime_caret_rect().x > r0.x);
  CHECK(ime->ime_rect_at(3).x == r0.x);
  CHECK(ime->ime_rect_at(0).x < r0.x);
  CHECK(ime->ime_rect_at(99).x == ime->ime_caret_rect().x);  // clamped

  // Commit inserts at the caret and ends the composition.
  tf->select_all();
  ime->ime_composition_commit("kumiko");
  CHECK(!ime->ime_composing());
  CHECK(tf->text() == "kumiko");

  ime->ime_composition_begin();
  ime->ime_composition_update(comp);
  ime->ime_composition_cancel();
  CHECK(!ime->ime_composing());
  CHECK(tf->text() == "kumiko");

  // A left click in the field moves the caret; composition cancellation on
  // click is the platform backend's responsibility, not the shared widget's.
  ime->ime_composition_begin();
  ime->ime_composition_update(comp);
  MouseEvent click{};
  click.kind = MouseKind::Down;
  click.button = MouseButton::Left;
  click.pos = {8.0f, 12.0f};
  CHECK(tf->on_mouse(click));
  CHECK(ime->ime_composing());
  click.kind = MouseKind::Up;
  CHECK(tf->on_mouse(click));
  ime->ime_composition_cancel();

  // Blur cancels any active composition.
  ime->ime_composition_begin();
  ime->ime_composition_update(comp);
  root.set_focus(nullptr);
  CHECK(!ime->ime_composing());
}

// --- M8.1: LoopCore timers, posted tasks, hooks ----------------------------

void test_loop_core_one_shot_ordering() {
  using namespace std::chrono_literals;
  core::LoopCore core;
  auto t0 = core::LoopCore::Clock::now();
  std::vector<int> fired;
  core.set_timer(100ms, [&] { fired.push_back(1); }, false);
  core.set_timer(50ms, [&] { fired.push_back(2); }, false);
  core.set_timer(75ms, [&] { fired.push_back(3); }, true);

  CHECK(core.run_due_timers(t0 + 40ms) == 0);
  CHECK(core.run_due_timers(t0 + 55ms) == 1);  // only #2
  CHECK((fired == std::vector<int>{2}));
  // #3 (75ms) and #1 (100ms) are both due by t0+200ms, in deadline order.
  CHECK(core.run_due_timers(t0 + 200ms) == 2);
  CHECK((fired == std::vector<int>{2, 3, 1}));
  // #3 repeats and does not burst missed beats.
  CHECK(core.run_due_timers(t0 + 2000ms) == 1);
  CHECK((fired == std::vector<int>{2, 3, 1, 3}));
}

void test_loop_core_cancel() {
  using namespace std::chrono_literals;
  core::LoopCore core;
  auto t0 = core::LoopCore::Clock::now();
  int fired = 0;
  auto doomed = core.set_timer(50ms, [&] { ++fired; }, false);
  auto repeating = core.set_timer(50ms, [&] { fired += 10; }, true);
  core.cancel_timer(doomed);
  core.cancel_timer(doomed);    // double cancel is a no-op
  core.cancel_timer(999999);    // unknown id is a no-op
  CHECK(core.run_due_timers(t0 + 100ms) == 1);
  CHECK(fired == 10);
  // A one-shot may cancel a different timer from its own callback. Its
  // 50ms deadline lands before the repeating timer's 100ms second beat, so
  // the cancellation wins and the beat never fires.
  core.set_timer(
      50ms,
      [&] {
        fired += 100;
        core.cancel_timer(repeating);
      },
      false);
  CHECK(core.run_due_timers(t0 + 200ms) == 1);
  CHECK(fired == 110);
  // The cancelled repeating timer stays dead.
  CHECK(core.run_due_timers(t0 + 500ms) == 0);
  CHECK(fired == 110);
}

void test_loop_core_self_cancelling_repeat() {
  using namespace std::chrono_literals;
  core::LoopCore core;
  auto t0 = core::LoopCore::Clock::now();
  int fired = 0;
  uint64_t id = core.set_timer(
      50ms,
      [&] {
        ++fired;
        core.cancel_timer(id);
      },
      true);
  CHECK(core.run_due_timers(t0 + 100ms) == 1);
  CHECK(core.run_due_timers(t0 + 500ms) == 0);
  CHECK(fired == 1);
  CHECK(!core.next_timer_delay(t0 + 500ms).has_value());
}

void test_loop_core_posts_fifo_and_threads() {
  core::LoopCore core;
  std::vector<int> ran;
  core.post([&] { ran.push_back(0); });
  std::thread worker([&] {
    for (int i = 1; i <= 10; ++i) core.post([&ran, i] { ran.push_back(i); });
  });
  worker.join();
  CHECK(core.run_pending() == 11);
  CHECK(core.run_pending() == 0);  // queue drained
  CHECK(ran.size() == 11);
  CHECK(ran.front() == 0);  // posted before the worker started
  for (int i = 1; i <= 10; ++i) CHECK(ran[i] == i);  // per-thread FIFO
}

void test_loop_core_hooks() {
  using namespace std::chrono_literals;
  core::LoopCore core;
  int arms = 0, disarms = 0, wakes = 0;
  std::optional<core::LoopCore::Milliseconds> last_arm;
  core.set_hooks({
      .arm_timer =
          [&](std::optional<core::LoopCore::Milliseconds> delay) {
            if (delay) {
              ++arms;
              last_arm = delay;
            } else {
              ++disarms;
            }
          },
      .wake = [&] { ++wakes; },
  });
  const int install_disarms = disarms;  // install arms with "no timers"
  auto id = core.set_timer(100ms, [] {}, false);
  CHECK(arms == 1 && last_arm && *last_arm <= 100ms);
  core.post([] {});  // post wakes the loop
  CHECK(wakes == 1);
  core.run_pending();
  core.cancel_timer(id);  // last timer gone: platform timer disarmed
  CHECK(disarms == install_disarms + 1);
}

void test_loop_core_post_wake_exception() {
  core::LoopCore core;
  int ran = 0;
  core.set_hooks({
      .arm_timer = [](std::optional<core::LoopCore::Milliseconds>) {},
      .wake = [] { throw std::bad_alloc(); },
  });
  // A wake failure after queueing must not throw (task stays queued).
  core.post([&] { ++ran; });
  CHECK(ran == 0 && core.run_pending() == 1 && ran == 1);
}

void test_loop_core_nested_one_shot() {
  using namespace std::chrono_literals;
  core::LoopCore core;
  auto t0 = core::LoopCore::Clock::now();
  int fired = 0;
  size_t nested = 99;
  bool first = true;
  uint64_t id = 0;
  id = core.set_timer(
      10ms,
      [&] {
        if (!first) return;
        first = false;
        ++fired;
        nested = core.run_due_timers(t0 + 50ms);
        core.cancel_timer(id);  // a running one-shot is already gone
      },
      false);
  CHECK(core.run_due_timers(t0 + 50ms) == 1);
  CHECK(fired == 1);
  CHECK(nested == 0);
  CHECK(core.run_due_timers(t0 + 500ms) == 0);
  CHECK(fired == 1);
  CHECK(!core.next_timer_delay(t0 + 500ms).has_value());
}

void test_loop_core_nested_repeating() {
  using namespace std::chrono_literals;
  core::LoopCore core;
  auto t0 = core::LoopCore::Clock::now();
  int calls = 0;
  std::vector<size_t> nested;
  bool delay_inside = true;
  core.set_timer(
      100ms,
      [&] {
        ++calls;
        if (calls == 1) {
          nested.push_back(core.run_due_timers(t0 + 250ms));
          nested.push_back(core.run_due_timers(t0 + 650ms));
          delay_inside =
              core.next_timer_delay(t0 + 1000ms).has_value();
        }
      },
      true);
  CHECK(core.run_due_timers(t0 + 150ms) == 1);
  CHECK(calls == 1);
  CHECK((nested == std::vector<size_t>{0, 0}));
  CHECK(!delay_inside);
  // The next beat still runs after the callback returns.
  CHECK(core.run_due_timers(t0 + 250ms) == 1);
  CHECK(calls == 2);
}

void test_loop_core_repeating_second_timer() {
  using namespace std::chrono_literals;
  for (const bool repeat_b : {false, true}) {
    core::LoopCore core;
    auto t0 = core::LoopCore::Clock::now();
    int a = 0, b = 0;
    size_t nested_ab = 99, nested_b = 99;
    core.set_timer(
        10ms,
        [&] {
          ++a;
          if (a == 1) nested_ab = core.run_due_timers(t0 + 500ms);
        },
        true);
    core.set_timer(
        20ms,
        [&] {
          ++b;
          nested_b = core.run_due_timers(t0 + 1000ms);
        },
        repeat_b);
    CHECK(core.run_due_timers(t0 + 50ms) == 1);
    CHECK(a == 1 && b == 1);
    CHECK(nested_ab == 1);
    CHECK(nested_b == 0);
  }
}

void test_loop_core_repeating_cancel_and_throw() {
  using namespace std::chrono_literals;

  // A repeating timer cancels itself after its nested call.
  {
    core::LoopCore core;
    auto t0 = core::LoopCore::Clock::now();
    uint64_t id = 0;
    int calls = 0;
    size_t nested = 99;
    bool delay_inside = true;
    id = core.set_timer(
        100ms,
        [&] {
          ++calls;
          if (calls == 1) {
            nested = core.run_due_timers(t0 + 500ms);
            delay_inside =
                core.next_timer_delay(t0 + 500ms).has_value();
            core.cancel_timer(id);
          }
        },
        true);
    CHECK(core.run_due_timers(t0 + 150ms) == 1);
    CHECK(calls == 1 && nested == 0 && !delay_inside);
    CHECK(!core.next_timer_delay(t0 + 1000ms).has_value());
    CHECK(core.run_due_timers(t0 + 1000ms) == 0);
    CHECK(calls == 1);
  }

  // A nested timer cancels the repeating timer whose callback is running.
  {
    core::LoopCore core;
    auto t0 = core::LoopCore::Clock::now();
    uint64_t a_id = 0;
    int a = 0, b = 0;
    size_t nested = 99;
    a_id = core.set_timer(
        10ms,
        [&] {
          ++a;
          if (a == 1) nested = core.run_due_timers(t0 + 500ms);
        },
        true);
    core.set_timer(
        20ms,
        [&] {
          ++b;
          core.cancel_timer(a_id);
        },
        false);
    CHECK(core.run_due_timers(t0 + 50ms) == 1);
    CHECK(a == 1 && b == 1 && nested == 1);
    CHECK(core.run_due_timers(t0 + 1000ms) == 0);
    CHECK(a == 1);
  }

  // A throwing repeating timer runs again at its next beat.
  {
    core::LoopCore core;
    auto t0 = core::LoopCore::Clock::now();
    int calls = 0;
    bool threw = false;
    bool delay_inside = true;
    core.set_timer(
        100ms,
        [&] {
          ++calls;
          if (calls == 1) {
            delay_inside =
                core.next_timer_delay(t0 + 150ms).has_value();
            throw 1;
          }
        },
        true);
    try {
      (void)core.run_due_timers(t0 + 150ms);
    } catch (...) {
      threw = true;
    }
    CHECK(threw && calls == 1 && !delay_inside);
    CHECK(core.next_timer_delay(t0 + 150ms).has_value());
    CHECK(core.run_due_timers(t0 + 250ms) == 1);
    CHECK(calls == 2);
  }
}

void test_loop_core_running_timer_rearm() {
  using namespace std::chrono_literals;
  core::LoopCore core;
  auto t0 = core::LoopCore::Clock::now();
  std::vector<std::optional<core::LoopCore::Milliseconds>> arms;
  core.set_hooks({
      .arm_timer =
          [&](std::optional<core::LoopCore::Milliseconds> delay) {
            arms.push_back(delay);
          },
      .wake = [] {},
  });
  bool delay_inside = true;
  bool rearm_excluded = false;
  uint64_t other = 0;
  core.set_timer(
      10ms,
      [&] {
        core.cancel_timer(other);
        delay_inside = core.next_timer_delay(t0 + 50ms).has_value();
        rearm_excluded = !arms.empty() && !arms.back().has_value();
      },
      true);
  other = core.set_timer(20ms, [] {}, true);
  arms.clear();
  CHECK(core.run_due_timers(t0 + 50ms) == 1);
  CHECK(!delay_inside);
  CHECK(rearm_excluded);
}

void test_loop_core_nested_batch() {
  using namespace std::chrono_literals;

  // A and B are due together; A's nested call runs B once.
  for (const bool repeat_b : {false, true}) {
    core::LoopCore core;
    auto t0 = core::LoopCore::Clock::now();
    int a = 0, b = 0;
    size_t nested = 0;
    bool first = true;
    core.set_timer(
        10ms,
        [&] {
          if (!first) return;
          first = false;
          ++a;
          nested = core.run_due_timers(t0 + 50ms);
        },
        false);
    core.set_timer(20ms, [&] { ++b; }, repeat_b);
    CHECK(core.run_due_timers(t0 + 50ms) == 1);
    CHECK(a == 1 && b == 1);
    CHECK(nested == 1);
    CHECK(core.run_due_timers(t0 + 50ms) == 0);
    CHECK(a == 1 && b == 1);
  }
}

void test_loop_core_nested_cancel() {
  using namespace std::chrono_literals;

  // Another timer of the batch cancels a repeating timer before it runs.
  {
    core::LoopCore core;
    auto t0 = core::LoopCore::Clock::now();
    int a = 0, b = 0;
    uint64_t b_id = 0;
    core.set_timer(
        10ms,
        [&] {
          ++a;
          core.cancel_timer(b_id);
        },
        false);
    b_id = core.set_timer(20ms, [&] { ++b; }, true);
    CHECK(core.run_due_timers(t0 + 50ms) == 1);
    CHECK(a == 1 && b == 0);
    CHECK(!core.next_timer_delay(t0 + 500ms).has_value());
  }

  // A timer in the nested call cancels the outer batch's last timer.
  {
    core::LoopCore core;
    auto t0 = core::LoopCore::Clock::now();
    int a = 0, b = 0, c = 0;
    uint64_t c_id = 0;
    size_t nested = 0;
    bool first = true;
    core.set_timer(
        10ms,
        [&] {
          if (!first) return;
          first = false;
          ++a;
          nested = core.run_due_timers(t0 + 50ms);
        },
        false);
    core.set_timer(
        20ms,
        [&] {
          ++b;
          core.cancel_timer(c_id);
        },
        false);
    c_id = core.set_timer(30ms, [&] { ++c; }, false);
    CHECK(core.run_due_timers(t0 + 50ms) == 1);
    CHECK(a == 1 && b == 1 && c == 0);
    CHECK(nested == 1);
    CHECK(core.run_due_timers(t0 + 100ms) == 0);
  }
}

void test_loop_core_timer_add_and_throw() {
  using namespace std::chrono_literals;

  // A callback can add a future timer.
  {
    core::LoopCore core;
    auto t0 = core::LoopCore::Clock::now();
    int added = 0;
    core.set_timer(
        10ms,
        [&] {
          core.set_timer(100ms, [&] { ++added; }, false);
        },
        false);
    CHECK(core.run_due_timers(t0 + 50ms) == 1);
    CHECK(added == 0);
    CHECK(core.run_due_timers(t0 + 300ms) == 1);
    CHECK(added == 1);
  }

  // A callback can add a timer that its nested call runs.
  {
    core::LoopCore core;
    auto t0 = core::LoopCore::Clock::now();
    int added = 0;
    size_t nested = 0;
    bool first = true;
    core.set_timer(
        10ms,
        [&] {
          if (!first) return;
          first = false;
          core.set_timer(0ms, [&] { ++added; }, false);
          nested = core.run_due_timers(t0 + 50ms);
        },
        false);
    CHECK(core.run_due_timers(t0 + 50ms) == 1);
    CHECK(nested == 1);
    CHECK(added == 1);
    CHECK(core.run_due_timers(t0 + 200ms) == 0);
    CHECK(added == 1);
  }

  // A throwing one-shot is already removed when its callback runs.
  {
    core::LoopCore core;
    auto t0 = core::LoopCore::Clock::now();
    int fired = 0;
    bool threw = false;
    core.set_timer(
        10ms,
        [&] {
          ++fired;
          throw 1;
        },
        false);
    try {
      (void)core.run_due_timers(t0 + 50ms);
    } catch (...) {
      threw = true;
    }
    bool again_threw = false;
    size_t again = 99;
    try {
      again = core.run_due_timers(t0 + 200ms);
    } catch (...) {
      again_threw = true;
    }
    CHECK(threw && fired == 1);
    CHECK(!again_threw && again == 0);
    CHECK(fired == 1);
    CHECK(!core.next_timer_delay(t0 + 200ms).has_value());
  }
}

// --- M8.1: caret blink driven by the global loop ----------------------------

int caret_strokes(TextField& field) {
  NullCanvas canvas;
  field.on_paint(canvas);
  return canvas.vertical_strokes;
}

void test_caret_blink() {
  using namespace std::chrono_literals;
  RootView root;
  root.set_size({200, 100});
  auto* tf = root.add_child(std::make_unique<TextField>());
  tf->set_bounds({0, 0, 100, 30});
  tf->set_text("hi");

  root.set_focus(tf);
  CHECK(caret_strokes(*tf) == 1);  // visible phase on focus

  auto t0 = std::chrono::steady_clock::now();
  kumiko::detail::pump_loop_for_test(t0 + 600ms);
  CHECK(caret_strokes(*tf) == 0);  // first toggle hides the caret
  kumiko::detail::pump_loop_for_test(t0 + 1200ms);
  CHECK(caret_strokes(*tf) == 1);  // second toggle shows it again

  // Typing resets the phase to visible.
  kumiko::detail::pump_loop_for_test(t0 + 1800ms);
  CHECK(caret_strokes(*tf) == 0);
  tf->on_key(char_key('x'));
  CHECK(caret_strokes(*tf) == 1);

  // Blur stops the blink; the caret is not drawn unfocused.
  root.set_focus(nullptr);
  CHECK(caret_strokes(*tf) == 0);
  kumiko::detail::pump_loop_for_test(t0 + 5000ms);  // timer was cancelled
  CHECK(caret_strokes(*tf) == 0);
}

#ifdef _WIN32
// --- D0: embedded loop services (message-only HWND seam) --------------------

void test_embed_surface_win32() {
  using namespace std::chrono_literals;
  kumiko::EmbedSurface surface = kumiko::embed_init();
  CHECK(surface.wait_fds.empty());
  CHECK(surface.pump == nullptr);

  bool posted = false;
  bool timed = false;
  kumiko::post_to_ui([&] { posted = true; });
  kumiko::set_timer(20ms, [&] { timed = true; }, false);

  // A host-style pump (PeekMessage + DispatchMessage), no kumiko::run():
  // the loop HWND must receive both deliveries.
  const auto deadline = std::chrono::steady_clock::now() + 2s;
  MSG msg;
  while (!(posted && timed) && std::chrono::steady_clock::now() < deadline) {
    if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  CHECK(posted);
  CHECK(timed);

  // Later tests pump LoopCore directly; detach the win32 hooks.
  kumiko::detail::install_loop_hooks({});
}

void test_win32_hmenu_builder() {
  // The embedding surface consumes the same model as the in-window bar.
  Menu popup_model;
  MenuItem open;
  open.id = 1;
  open.label = "Open";
  open.shortcut = "Ctrl+O";
  MenuItem disabled;
  disabled.id = 2;
  disabled.label = "Nope";
  disabled.enabled = false;
  MenuItem recent;
  recent.label = "Recent";
  MenuItem alpha;
  alpha.id = 10;
  alpha.label = "Alpha";
  MenuItem beta;
  beta.id = 11;
  beta.label = "Beta";
  recent.submenu = {alpha, beta};
  MenuItem quit;
  quit.id = 3;
  quit.label = "Quit";
  popup_model.add(open)
      .add(disabled)
      .add(MenuItem::make_separator())
      .add(recent)
      .add(quit);

  HMENU popup = static_cast<HMENU>(
      kumiko::platform::win32::create_popup_menu(popup_model));
  CHECK(popup != nullptr);
  CHECK(GetMenuItemCount(popup) == 5);
  CHECK(GetMenuItemID(popup, 0) == 1);  // Open
  CHECK(GetMenuItemID(popup, 4) == 3);  // Quit

  wchar_t text[64];
  CHECK(GetMenuStringW(popup, 0, text, 64, MF_BYPOSITION) > 0);
  CHECK(wcsstr(text, L"Open") && wcsstr(text, L"Ctrl+O"));
  CHECK(GetMenuState(popup, 1, MF_BYPOSITION) & MF_GRAYED);  // Nope
  CHECK(GetMenuState(popup, 2, MF_BYPOSITION) & MF_SEPARATOR);
  HMENU recentSub = GetSubMenu(popup, 3);
  CHECK(recentSub != nullptr);
  CHECK(GetMenuItemCount(recentSub) == 2);
  CHECK(GetMenuItemID(recentSub, 0) == 10);  // Alpha

  Menu edit;
  edit.title = "Edit";
  MenuItem cut;
  cut.id = 20;
  cut.label = "Cut";
  edit.add(cut);
  std::vector<Menu> menus = {popup_model, edit};
  HMENU bar = static_cast<HMENU>(
      kumiko::platform::win32::create_menu_bar(menus));
  CHECK(bar != nullptr);
  CHECK(GetMenuItemCount(bar) == 2);
  CHECK(GetSubMenu(bar, 0) != nullptr && GetSubMenu(bar, 1) != nullptr);

  kumiko::platform::win32::destroy_menu_bar(bar);
  kumiko::platform::win32::destroy_menu_bar(popup);
}

void test_win32_embed_view() {
  // Host window: plain win32, no Kumiko ownership — the embedding shape.
  WNDCLASSEXW wc{sizeof(wc)};
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"KumikoTestEmbedHost";
  RegisterClassExW(&wc);
  HWND host = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
                              0, 0, 400, 300, nullptr, nullptr,
                              wc.hInstance, nullptr);
  CHECK(host != nullptr);
  // IsWindowVisible walks the parent chain and hidden windows never get
  // WM_PAINT, so the host must be shown for the checks below.
  ShowWindow(host, SW_SHOWNOACTIVATE);

  struct Delegate final : kumiko::WindowDelegate {
    void on_paint(kumiko::Canvas&) override { ++paints; }
    void on_resize(kumiko::Size) override { ++resizes; }
    void on_mouse(const kumiko::MouseEvent& e) override {
      if (e.kind == kumiko::MouseKind::Down) ++clicks;
    }
    int paints = 0;
    int resizes = 0;
    int clicks = 0;
  } delegate;

  auto view = kumiko::platform::win32::create_embed_view(host, delegate);
  CHECK(view != nullptr);
  HWND child = static_cast<HWND>(view->native_handle());
  CHECK(child != nullptr);
  CHECK(GetParent(child) == host);
  CHECK(IsWindowVisible(child));

  // Host-owned geometry in parent-client physical pixels.
  view->set_bounds(10, 20, 250, 40);
  RECT rc;
  GetWindowRect(child, &rc);
  POINT origin{rc.left, rc.top};
  ScreenToClient(host, &origin);
  CHECK(origin.x == 10 && origin.y == 20);
  CHECK(rc.right - rc.left == 250 && rc.bottom - rc.top == 40);
  CHECK(view->scale_factor() > 0.0f);
  CHECK(view->client_size().w > 0.0f);

  // Paint, resize and input all reach the delegate.
  view->invalidate();
  UpdateWindow(child);
  SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 5));
  SendMessageW(child, WM_LBUTTONUP, 0, MAKELPARAM(5, 5));
  CHECK(delegate.paints > 0);
  CHECK(delegate.resizes > 0);
  CHECK(delegate.clicks == 1);

  // Embed views are outside app lifetime: destroying one must not post
  // a quit to the host loop.
  view.reset();
  CHECK(!IsWindow(child));
  MSG msg;
  CHECK(PeekMessageW(&msg, nullptr, WM_QUIT, WM_QUIT, PM_NOREMOVE) == FALSE);

  DestroyWindow(host);
}
#endif

}  // namespace

#define RUN(fn)                 \
  do {                          \
    fprintf(stderr, "[run] " #fn "\n"); \
    fn();                       \
  } while (0)

// --- M8.2: ScrollView -----------------------------------------------------

class TallView final : public View {
 public:
  explicit TallView(float height) : height_(height) {}
  float preferred_height_for_width(float) const override { return height_; }

 private:
  float height_;
};

void test_scroll_view() {
  RootView root;
  root.set_size({200, 100});
  auto* sv = root.add_child(std::make_unique<ScrollView>());
  sv->set_bounds({0, 0, 200, 100});
  sv->set_contents(std::make_unique<TallView>(500));

  CHECK(sv->contents()->size().h == 500);
  CHECK(sv->contents()->size().w == 186);  // scrollbar strip reserved
  CHECK(sv->max_scroll() == 400);
  CHECK(sv->scroll_offset() == 0);

  // Wheel scrolls 24px per line and clamps at both ends.
  root.dispatch_mouse({MouseKind::Wheel, {10, 10}, MouseButton::None, -3});
  CHECK(sv->scroll_offset() == 72);
  root.dispatch_mouse({MouseKind::Wheel, {10, 10}, MouseButton::None, 99});
  CHECK(sv->scroll_offset() == 0);
  root.dispatch_mouse({MouseKind::Wheel, {10, 10}, MouseButton::None, -99});
  CHECK(sv->scroll_offset() == 400);

  // Scrollbar geometry: track at the right edge, thumb sized by ratio.
  Rect track = sv->scrollbar_track_rect();
  CHECK(track.x == 186 && track.w == 14 && track.h == 100);
  Rect thumb = sv->scrollbar_thumb_rect();
  CHECK(thumb.h == 24);  // 100 * 100/500, clamped to minimum 24
  CHECK(thumb.y == track.y + (100 - 24) * 1.0f);  // at max_scroll

  // Thumb drag maps pixel travel to scroll travel.
  sv->set_scroll_offset(0);
  thumb = sv->scrollbar_thumb_rect();
  root.dispatch_mouse(
      mouse(MouseKind::Down, thumb.x + 5, thumb.y + 5, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Move, thumb.x + 5, thumb.y + 5 + 38));
  root.dispatch_mouse(
      mouse(MouseKind::Up, thumb.x + 5, thumb.y + 5 + 38, MouseButton::Left));
  CHECK(sv->scroll_offset() == 200);  // 38/76 of 400

  // Track click pages by the viewport height.
  root.dispatch_mouse(
      mouse(MouseKind::Down, 195, 95, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 195, 95, MouseButton::Left));
  CHECK(sv->scroll_offset() == 300);
}

void test_scroll_view_bubbling() {
  // Nested scroll views: the inner one consumes the wheel until it hits
  // its end, then the event bubbles to the outer one.
  RootView root;
  root.set_size({200, 100});
  auto* outer = root.add_child(std::make_unique<ScrollView>());
  outer->set_bounds({0, 0, 200, 100});
  auto* outer_content = outer->set_contents(std::make_unique<TallView>(600));
  auto* inner = outer_content->add_child(std::make_unique<ScrollView>());
  inner->set_bounds({0, 0, 180, 100});
  inner->set_contents(std::make_unique<TallView>(500));

  root.dispatch_mouse({MouseKind::Wheel, {10, 10}, MouseButton::None, -1});
  CHECK(inner->scroll_offset() == 24);
  CHECK(outer->scroll_offset() == 0);

  // Push the inner view to its end; further wheel-down bubbles out.
  inner->set_scroll_offset(inner->max_scroll());
  const float inner_max = inner->scroll_offset();
  root.dispatch_mouse({MouseKind::Wheel, {10, 10}, MouseButton::None, -1});
  CHECK(inner->scroll_offset() == inner_max);
  CHECK(outer->scroll_offset() == 24);
}

void test_scroll_view_not_scrollable_bubbles() {
  // A ScrollView whose content fits consumes nothing.
  RootView root;
  root.set_size({200, 100});
  auto* outer = root.add_child(std::make_unique<ScrollView>());
  outer->set_bounds({0, 0, 200, 100});
  auto* outer_content = outer->set_contents(std::make_unique<TallView>(600));
  auto* inner = outer_content->add_child(std::make_unique<ScrollView>());
  inner->set_bounds({0, 0, 180, 100});
  inner->set_contents(std::make_unique<TallView>(50));  // fits

  root.dispatch_mouse({MouseKind::Wheel, {10, 10}, MouseButton::None, -1});
  CHECK(inner->scroll_offset() == 0);
  CHECK(outer->scroll_offset() == 24);
}

// --- M8.2: ListView -------------------------------------------------------

class ListProbe final : public ListView::Model {
 public:
  size_t count = 10000;
  std::vector<std::pair<size_t, View*>> binds;

  size_t row_count() const override { return count; }
  float row_height(size_t i, float) const override {
    return i % 3 == 0 ? 40 : 20;
  }
  void bind_row(View& row, size_t i) override { binds.push_back({i, &row}); }
};

class A11yListModel final : public ListView::Model {
 public:
  size_t count = 1000;
  std::vector<size_t> select_calls;

  size_t row_count() const override { return count; }
  float row_height(size_t, float) const override { return 20.0f; }
  float estimated_row_height(size_t, float) const override { return 20.0f; }
  void bind_row(View& row, size_t index) override {
    auto* simple = static_cast<SimpleListRow*>(&row);
    simple->set_label("Row " + std::to_string(index));
    simple->set_on_select([this, index] { select_calls.push_back(index); });
  }
  uint64_t item_id(size_t index) const override {
    return index < count ? 5000 + index * 2 : 0;
  }
  size_t index_of(uint64_t id) const override {
    if (id < 5000 || (id - 5000) % 2 != 0) return kNoIndex;
    const size_t index = static_cast<size_t>((id - 5000) / 2);
    return index < count ? index : kNoIndex;
  }
};

class StableListModel final : public ListView::Model {
 public:
  std::vector<std::string> names;
  std::vector<uint64_t> ids;
  size_t row_count() const override { return names.size(); }
  float row_height(size_t, float) const override { return 20.0f; }
  float estimated_row_height(size_t, float) const override { return 20.0f; }
  void bind_row(View& row, size_t index) override {
    static_cast<SimpleListRow&>(row).set_label(names[index]);
  }
  uint64_t item_id(size_t index) const override { return ids[index]; }
  size_t index_of(uint64_t id) const override {
    for (size_t i = 0; i < ids.size(); ++i)
      if (ids[i] == id) return i;
    return kNoIndex;
  }
};

int own_selects = 0;

class OwnRow final : public View {
 public:
  size_t index = 0;
  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::ListItem; }
  std::string a11y_name() const override {
    return "own " + std::to_string(index);
  }
  a11y::Action a11y_actions() const override { return a11y::Action::Select; }
  bool a11y_perform(a11y::Action action, std::string_view,
                    double) override {
    if (action != a11y::Action::Select) return false;
    ++own_selects;
    return true;
  }
};

class OwnRowModel final : public ListView::Model {
 public:
  size_t count = 5;
  size_t row_count() const override { return count; }
  float row_height(size_t, float) const override { return 20.0f; }
  void bind_row(View& row, size_t index) override {
    static_cast<OwnRow&>(row).index = index;
  }
};

void test_list_a11y() {
  // Node collection fields default to unset on ordinary widgets.
  {
    RootView root;
    root.set_size({200, 100});
    auto* button = root.add_child(std::make_unique<Button>("Plain"));
    button->set_bounds({0, 0, 80, 24});
    const a11y::Node snap = a11y::snapshot(root);
    const a11y::Node* node = &snap;
    for (const a11y::Node& child : snap.children)
      if (child.name == "Plain") node = &child;
    CHECK(node->role == a11y::Role::Button);
    CHECK(node->item_count == 0);
    CHECK(node->index_in_set == 0);
    CHECK(node->item_id == 0);
  }

  RootView root;
  root.set_size({200, 100});
  auto* sv = root.add_child(std::make_unique<ScrollView>());
  sv->set_bounds({0, 0, 200, 100});
  auto* lv = static_cast<ListView*>(
      sv->set_contents(std::make_unique<ListView>()));
  A11yListModel model;
  lv->set_model(&model);
  lv->set_row_factory([] { return std::make_unique<SimpleListRow>(); });
  std::vector<std::optional<size_t>> selection_events;
  lv->set_on_selection_changed(
      [&](std::optional<size_t> row) { selection_events.push_back(row); });
  sv->layout();

  auto find_role = [](const auto& self, const a11y::Node& node,
                      a11y::Role role) -> const a11y::Node* {
    if (node.role == role) return &node;
    for (const a11y::Node& child : node.children)
      if (const a11y::Node* found = self(self, child, role)) return found;
    return nullptr;
  };
  auto find_name = [](const auto& self, const a11y::Node& node,
                      std::string_view name) -> const a11y::Node* {
    if (node.name == name) return &node;
    for (const a11y::Node& child : node.children)
      if (const a11y::Node* found = self(self, child, name)) return found;
    return nullptr;
  };
  auto find_id = [](const auto& self, const a11y::Node& node,
                    uint64_t id) -> const a11y::Node* {
    if (node.id == id) return &node;
    for (const a11y::Node& child : node.children)
      if (const a11y::Node* found = self(self, child, id)) return found;
    return nullptr;
  };

  a11y::Node snap = a11y::snapshot(root);
  const a11y::Node* list = find_role(find_role, snap, a11y::Role::List);
  CHECK(list != nullptr);
  if (!list) return;
  CHECK(list->item_count == 1000);
  CHECK(!list->selected);
  CHECK(list->value.empty());
  CHECK(a11y::has_action(list->actions, a11y::Action::Select));
  CHECK(list->children.size() < 1000);
  CHECK(!list->children.empty());
  for (const a11y::Node& row : list->children) {
    CHECK(row.role == a11y::Role::ListItem);
    CHECK(row.item_count == 1000);
    CHECK(row.index_in_set < 1000);
    CHECK(row.item_id == 5000 + row.index_in_set * 2);
    CHECK(row.name == "Row " + std::to_string(row.index_in_set));
    CHECK(a11y::has_action(row.actions, a11y::Action::Select));
    const size_t index = row.index_in_set;
    CHECK(model.index_of(row.item_id) == index);
  }

  // Model hook default and explicit reverse lookup.
  CHECK(model.index_of(5003) == ListView::Model::kNoIndex);
  CHECK(model.index_of(5000 + 999 * 2) == 999);
  CHECK(lv->a11y_item_count() == 1000);

  // Selecting a realized row through its Select action updates both the row
  // and the List container, and fires the model callback and list callback.
  const a11y::Node* row2 = find_name(find_name, snap, "Row 2");
  CHECK(row2 != nullptr);
  if (row2) {
    CHECK(a11y::perform(root, row2->id, a11y::Action::Select));
    CHECK(lv->selected_row() == std::optional<size_t>(2));
    CHECK(model.select_calls.size() == 1 && model.select_calls[0] == 2);
    CHECK(selection_events.size() >= 1 &&
          selection_events.back() == std::optional<size_t>(2));
    a11y::Node selected = a11y::snapshot(root);
    list = find_role(find_role, selected, a11y::Role::List);
    row2 = find_name(find_name, selected, "Row 2");
    CHECK(list && !list->selected && list->value == "Row 2");
    CHECK(row2 && row2->selected);
  }

  // A request with no row given must be refused.
  snap = a11y::snapshot(root);
  list = find_role(find_role, snap, a11y::Role::List);
  CHECK(list && !a11y::perform(root, list->id, a11y::Action::Select));
  CHECK(lv->selected_row() == std::optional<size_t>(2));

  // Container Select accepts a row index as value or as number.
  snap = a11y::snapshot(root);
  list = find_role(find_role, snap, a11y::Role::List);
  CHECK(list && a11y::perform(root, list->id, a11y::Action::Select, "4"));
  CHECK(lv->selected_row() == std::optional<size_t>(4));
  snap = a11y::snapshot(root);
  list = find_role(find_role, snap, a11y::Role::List);
  CHECK(list && list->value == "Row 4");
  CHECK(list &&
        a11y::perform(root, list->id, a11y::Action::Select, {}, 1.0));
  CHECK(lv->selected_row() == std::optional<size_t>(1));
  snap = a11y::snapshot(root);
  list = find_role(find_role, snap, a11y::Role::List);
  CHECK(list && list->value == "Row 1");

  // Selecting an off-screen row still reports its index.
  lv->set_selected_row(7);
  snap = a11y::snapshot(root);
  list = find_role(find_role, snap, a11y::Role::List);
  CHECK(list && !list->selected && list->value == "7");

  // Scrolling recycles realized views; collection metadata follows the new
  // model rows and stable item IDs instead of the old bindings.
  snap = a11y::snapshot(root);
  list = find_role(find_role, snap, a11y::Role::List);
  uint64_t recycled_id = 0;
  size_t old_index = 0;
  if (list && !list->children.empty()) {
    recycled_id = list->children.front().id;
    old_index = list->children.front().index_in_set;
    CHECK(list->children.front().item_id == 5000 + old_index * 2);
  }
  sv->set_scroll_offset(2000.0f);
  sv->layout();
  snap = a11y::snapshot(root);
  list = find_role(find_role, snap, a11y::Role::List);
  CHECK(list != nullptr);
  if (!list) return;
  CHECK(!list->children.empty());
  for (const a11y::Node& row : list->children) {
    CHECK(row.role == a11y::Role::ListItem);
    CHECK(row.item_count == 1000);
    CHECK(row.index_in_set >= 100);
    CHECK(row.item_id == 5000 + row.index_in_set * 2);
    CHECK(row.name == "Row " + std::to_string(row.index_in_set));
    CHECK(model.index_of(row.item_id) == row.index_in_set);
  }
  const a11y::Node* moved = find_id(find_id, *list, recycled_id);
  CHECK(moved != nullptr);
  if (moved) {
    CHECK(moved->index_in_set != old_index);
    CHECK(moved->item_id == 5000 + moved->index_in_set * 2);
    const size_t new_index = moved->index_in_set;
    CHECK(a11y::perform(root, moved->id, a11y::Action::Select));
    CHECK(lv->selected_row() == std::optional<size_t>(new_index));
    a11y::Node after = a11y::snapshot(root);
    const a11y::Node* selected_list =
        find_role(find_role, after, a11y::Role::List);
    CHECK(selected_list &&
          selected_list->value == "Row " + std::to_string(new_index));
  }

  // Plain rows remain unexposed unless the list opts into SimpleListRow or
  // the app exposes its row views itself.
  RootView plain_root;
  plain_root.set_size({200, 100});
  auto* plain_sv = plain_root.add_child(std::make_unique<ScrollView>());
  plain_sv->set_bounds({0, 0, 200, 100});
  auto* plain_lv = static_cast<ListView*>(
      plain_sv->set_contents(std::make_unique<ListView>()));
  ListProbe plain_model;
  plain_lv->set_model(&plain_model);
  plain_lv->set_row_factory([] { return std::make_unique<ProbeView>(); });
  plain_sv->layout();
  a11y::Node plain_snap = a11y::snapshot(plain_root);
  const a11y::Node* plain_list =
      find_role(find_role, plain_snap, a11y::Role::List);
  CHECK(plain_list != nullptr);
  if (plain_list) {
    CHECK(plain_list->item_count == 10000);
    CHECK(plain_list->children.empty());
    CHECK(!plain_list->selected);
    CHECK(plain_list->value.empty());
    CHECK(!a11y::has_action(plain_list->actions, a11y::Action::Select));
  }

  // Existing lists with their own row Select actions keep their previous
  // list actions and the app's row actions win.
  {
    RootView own_root;
    own_root.set_size({200, 100});
    auto* own_sv = own_root.add_child(std::make_unique<ScrollView>());
    own_sv->set_bounds({0, 0, 200, 100});
    auto* own_lv = static_cast<ListView*>(
        own_sv->set_contents(std::make_unique<ListView>()));
    OwnRowModel own_model;
    own_lv->set_model(&own_model);
    own_lv->set_row_factory([] { return std::make_unique<OwnRow>(); });
    own_sv->layout();
    a11y::Node own_snap = a11y::snapshot(own_root);
    const a11y::Node* own_list =
        find_role(find_role, own_snap, a11y::Role::List);
    CHECK(own_list != nullptr);
    if (own_list) {
      CHECK(!own_list->selected);
      CHECK(own_list->value.empty());
      CHECK(!a11y::has_action(own_list->actions, a11y::Action::Select));
      const a11y::Node* own_row =
          find_name(find_name, own_snap, "own 1");
      CHECK(own_row && own_row->selected == false);
      const int before = own_selects;
      CHECK(own_row &&
            a11y::perform(own_root, own_row->id, a11y::Action::Select));
      CHECK(own_selects == before + 1);
      CHECK(!own_lv->selected_row());
      CHECK(!a11y::perform(own_root, own_list->id, a11y::Action::Select));
      CHECK(!own_lv->selected_row());
      CHECK(own_selects == before + 1);
    }
  }

  // Selection stays on its row across incremental updates and reloads.
  {
    RootView follow_root;
    follow_root.set_size({200, 100});
    auto* follow_sv = follow_root.add_child(std::make_unique<ScrollView>());
    follow_sv->set_bounds({0, 0, 200, 100});
    auto* follow_lv = static_cast<ListView*>(
        follow_sv->set_contents(std::make_unique<ListView>()));
    StableListModel stable;
    stable.names = {"a", "b", "c", "d", "e"};
    stable.ids = {10, 20, 30, 40, 50};
    follow_lv->set_model(&stable);
    follow_lv->set_row_factory([] { return std::make_unique<SimpleListRow>(); });
    std::vector<std::optional<size_t>> events;
    follow_lv->set_on_selection_changed(
        [&](std::optional<size_t> row) { events.push_back(row); });
    follow_sv->layout();
    follow_lv->set_selected_row(3);
    CHECK(follow_lv->selected_row() == std::optional<size_t>(3));
    CHECK(follow_lv->a11y_value() == "d");
    events.clear();
    stable.names.insert(stable.names.begin(), "new");
    stable.ids.insert(stable.ids.begin(), 5);
    follow_lv->rows_inserted(0, 1);
    CHECK(follow_lv->selected_row() == std::optional<size_t>(4));
    CHECK(follow_lv->a11y_value() == "d");
    CHECK(!events.empty() && events.back() == std::optional<size_t>(4));

    follow_lv->set_selected_row(stable.names.size() - 1);
    CHECK(follow_lv->selected_row() == std::optional<size_t>(5));
    events.clear();
    stable.names.pop_back();
    stable.ids.pop_back();
    follow_lv->rows_removed(5, 1);
    CHECK(!follow_lv->selected_row());
    CHECK(!events.empty() && events.back() == std::nullopt);

    follow_lv->set_selected_row(2);
    CHECK(follow_lv->a11y_value() == "b");
    events.clear();
    stable.names.erase(stable.names.begin() + 2);
    stable.ids.erase(stable.ids.begin() + 2);
    stable.names.push_back("b");
    stable.ids.push_back(20);
    follow_lv->reload();
    CHECK(follow_lv->selected_row() == std::optional<size_t>(4));
    CHECK(follow_lv->a11y_value() == "b");
    CHECK(!events.empty() && events.back() == std::optional<size_t>(4));

    StableListModel smaller;
    smaller.names = {"x"};
    smaller.ids = {99};
    events.clear();
    follow_lv->set_model(&smaller);
    CHECK(!follow_lv->selected_row());
    CHECK(!events.empty() && events.back() == std::nullopt);
  }
}

void test_list_view_virtualization() {
  RootView root;
  root.set_size({200, 100});
  auto* sv = root.add_child(std::make_unique<ScrollView>());
  sv->set_bounds({0, 0, 200, 100});
  auto* lv = static_cast<ListView*>(
      sv->set_contents(std::make_unique<ListView>()));
  ListProbe model;
  lv->set_model(&model);
  lv->set_row_factory([] { return std::make_unique<ProbeView>(); });
  sv->layout();

  // 10000 rows measured, only the visible window realized.
  CHECK(lv->model() == &model);
  CHECK(lv->row_count() == 10000);
  CHECK(lv->total_height() == 3333 * 80 + 40);  // 3333 periods + row 9999
  auto [first, last] = lv->realized_range();
  CHECK(first == 0);
  CHECK(last == 3);  // offsets 0,40,60,80 (row 4 starts at 120 > 100)
  CHECK(lv->children().size() == 4);

  // Rows sit at their prefix-sum offsets.
  CHECK(lv->children()[0]->bounds().y == 0);
  CHECK(lv->children()[1]->bounds().y == 40);
  CHECK(lv->children()[2]->bounds().y == 60);
  CHECK(lv->children()[3]->bounds().y == 80);

  // Every realized row was bound exactly once, in order.
  CHECK(model.binds.size() == 4);
  for (size_t i = 0; i < 4; ++i) CHECK(model.binds[i].first == i);
}

void test_list_view_append_is_incremental() {
  RootView root;
  root.set_size({200, 100});
  auto* sv = root.add_child(std::make_unique<ScrollView>());
  sv->set_bounds({0, 0, 200, 100});
  auto* lv = static_cast<ListView*>(
      sv->set_contents(std::make_unique<ListView>()));
  ListProbe model;
  model.count = 1000;
  lv->set_model(&model);
  lv->set_row_factory([] { return std::make_unique<ProbeView>(); });
  sv->layout();
  CHECK(lv->measured_rows() == 1000);

  // One appended row must measure one row, not all 1000.
  lv->reset_height_evals();
  model.count = 1001;
  lv->row_appended();
  CHECK(lv->height_evals() == 1);
  CHECK(lv->row_count() == 1001);

  // A batch of appends measures exactly the new rows.
  lv->reset_height_evals();
  model.count = 1101;
  lv->rows_appended(100);
  CHECK(lv->height_evals() == 100);
  CHECK(lv->row_count() == 1101);

  // Offsets stay consistent with the full prefix sum.
  float sum = 0;
  for (size_t i = 0; i < model.count; ++i) sum += model.row_height(i, 0);
  CHECK(lv->total_height() == sum);

  // reload() is still a full re-measure.
  lv->reset_height_evals();
  lv->reload();
  CHECK(lv->height_evals() == static_cast<size_t>(model.count));
}

void test_list_view_insert_keeps_prefix() {
  RootView root;
  root.set_size({200, 100});
  auto* sv = root.add_child(std::make_unique<ScrollView>());
  sv->set_bounds({0, 0, 200, 100});
  auto* lv = static_cast<ListView*>(
      sv->set_contents(std::make_unique<ListView>()));
  ListProbe model;
  model.count = 500;
  lv->set_model(&model);
  lv->set_row_factory([] { return std::make_unique<ProbeView>(); });
  sv->layout();
  CHECK(lv->measured_rows() == 500);

  // Inserting at row 400 measures only the 10 new rows; the shifted suffix
  // keeps its cached heights and rows before 400 are untouched.
  lv->reset_height_evals();
  model.count = 510;
  lv->rows_inserted(400, 10);
  CHECK(lv->measured_rows() == 510);
  CHECK(lv->height_evals() == 10);  // new rows 400..409 only

  // Width change invalidates every cached height.
  lv->reset_height_evals();
  sv->set_bounds({0, 0, 300, 100});
  sv->layout();
  CHECK(lv->height_evals() == 510);
}

void test_list_view_factory_change_remeasures() {
  RootView root;
  root.set_size({200, 100});
  auto* sv = root.add_child(std::make_unique<ScrollView>());
  sv->set_bounds({0, 0, 200, 100});
  auto* lv = static_cast<ListView*>(
      sv->set_contents(std::make_unique<ListView>()));
  ListProbe model;
  model.count = 20;
  lv->set_model(&model);
  lv->set_row_factory([] { return std::make_unique<ProbeView>(); });
  sv->layout();

  lv->reset_height_evals();
  model.binds.clear();
  lv->set_row_factory([] { return std::make_unique<ProbeView>(); });
  sv->layout();
  CHECK(lv->height_evals() == model.count);
  CHECK(!model.binds.empty());
}

void test_list_view_inconsistent_increment_reloads() {
  RootView root;
  root.set_size({200, 100});
  auto* sv = root.add_child(std::make_unique<ScrollView>());
  sv->set_bounds({0, 0, 200, 100});
  auto* lv = static_cast<ListView*>(
      sv->set_contents(std::make_unique<ListView>()));
  ListProbe model;
  model.count = 20;
  lv->set_model(&model);
  lv->set_row_factory([] { return std::make_unique<ProbeView>(); });
  sv->layout();

  // A count mismatch means this was not the reported append. Do not keep
  // stale heights merely because the new model happens to be longer.
  lv->reset_height_evals();
  model.count = 21;
  lv->rows_appended(2);
  CHECK(lv->height_evals() == model.count);
  CHECK(lv->row_count() == model.count);

  lv->reset_height_evals();
  model.count = 22;
  lv->rows_inserted(30, 1);  // outside the old row range
  CHECK(lv->height_evals() == model.count);
  CHECK(lv->row_count() == model.count);
}

// Row heights that depend on row content AND width, mirroring wrapped chat
// text. The incremental paths must agree with a full reload row for row: a
// divergence here is silent visual corruption (rows shifting under the
// cursor), which the call-count tests above cannot detect.
class WrappedProbe final : public ListView::Model {
 public:
  std::vector<size_t> chars;

  size_t row_count() const override { return chars.size(); }
  float row_height(size_t i, float width) const override {
    // Width-sensitive per-row content, like wrapped message text.
    const float c = static_cast<float>(chars[i]);
    const float per_line = std::max(1.0f, width / 7.0f);
    const float lines = std::ceil(c / per_line);
    return 14.0f * std::max(1.0f, lines) + 6.0f;
  }
  void bind_row(View&, size_t) override {}
};

void test_list_view_incremental_matches_reload() {
  RootView root;
  root.set_size({200, 400});
  auto* sv = root.add_child(std::make_unique<ScrollView>());
  sv->set_bounds({0, 0, 200, 400});
  auto* lv = static_cast<ListView*>(
      sv->set_contents(std::make_unique<ListView>()));
  WrappedProbe model;
  for (size_t i = 0; i < 120; ++i) model.chars.push_back((i * 37) % 200 + 1);
  lv->set_model(&model);
  lv->set_row_factory([] { return std::make_unique<ProbeView>(); });
  sv->layout();

  auto snapshot = [&] {
    std::vector<float> out;
    for (size_t i = 0; i < lv->row_count(); ++i) out.push_back(lv->row_offset(i));
    out.push_back(lv->total_height());
    return out;
  };

  // Build the same content through the append path, then through a full
  // reload, and compare every offset.
  for (size_t i = 120; i < 150; ++i) model.chars.push_back((i * 37) % 200 + 1);
  lv->rows_appended(30);
  const auto incremental = snapshot();
  lv->reload();
  const auto full = snapshot();
  CHECK(incremental.size() == full.size());
  for (size_t i = 0; i < full.size(); ++i) {
    CHECK(std::abs(incremental[i] - full[i]) < 0.01f);
  }

  // Same for a mid-list splice: insert 5 rows at 40; shifted rows keep
  // their content and height.
  model.chars.insert(model.chars.begin() + 40, 5, 91);
  lv->rows_inserted(40, 5);
  const auto spliced = snapshot();
  lv->reload();
  const auto spliced_full = snapshot();
  CHECK(spliced.size() == spliced_full.size());
  for (size_t i = 0; i < spliced_full.size(); ++i) {
    CHECK(std::abs(spliced[i] - spliced_full[i]) < 0.01f);
  }

  // A width change must invalidate the whole cache, not just the tail.
  for (size_t i = 155; i < 160; ++i)
    model.chars.push_back((i * 37) % 200 + 1);
  lv->rows_appended(5);
  lv->reset_height_evals();
  sv->set_bounds({0, 0, 320, 400});
  sv->layout();
  CHECK(lv->height_evals() == 160);
}

void test_list_view_recycling() {
  RootView root;
  root.set_size({200, 100});
  auto* sv = root.add_child(std::make_unique<ScrollView>());
  sv->set_bounds({0, 0, 200, 100});
  auto* lv = static_cast<ListView*>(
      sv->set_contents(std::make_unique<ListView>()));
  ListProbe model;
  lv->set_model(&model);
  lv->set_row_factory([] { return std::make_unique<ProbeView>(); });
  sv->layout();

  std::vector<View*> first_rows;
  for (const auto& child : lv->children()) first_rows.push_back(child.get());

  // Scroll far down: old rows recycle into the pool, new rows reuse them.
  sv->set_scroll_offset(8000);
  auto [first, last] = lv->realized_range();
  CHECK(first == 300);  // row 300 starts exactly at offset 8000
  CHECK(lv->children().size() <= 6);
  CHECK(lv->pool_size() == 0);  // all recycled rows got reused

  int reused = 0;
  for (const auto& child : lv->children())
    for (View* old : first_rows)
      if (child.get() == old) ++reused;
  CHECK(reused >= 3);  // pool reuse in action (4-row window overlap)

  // Bound indices match the realized window, in order.
  const size_t binds_before = model.binds.size();
  sv->set_scroll_offset(0);
  auto [top, bottom] = lv->realized_range();
  CHECK(top == 0 && bottom == 3);
  CHECK(model.binds.size() > binds_before);
}

void test_list_view_reload() {
  RootView root;
  root.set_size({200, 100});
  auto* sv = root.add_child(std::make_unique<ScrollView>());
  sv->set_bounds({0, 0, 200, 100});
  auto* lv = static_cast<ListView*>(
      sv->set_contents(std::make_unique<ListView>()));
  ListProbe model;
  model.count = 5;
  lv->set_model(&model);
  lv->set_row_factory([] { return std::make_unique<ProbeView>(); });
  sv->layout();
  CHECK(lv->total_height() == 40 + 20 + 20 + 40 + 20);

  // Data change: reload re-measures; heights follow the new model.
  model.count = 2;
  lv->reload();
  CHECK(lv->row_count() == 2);
  CHECK(lv->total_height() == 60);
  CHECK(sv->max_scroll() == 0);  // content fits now, scroll collapses

  // Growing the model re-measures too.
  model.count = 10000;
  lv->reload();
  CHECK(lv->total_height() == 3333 * 80 + 40);
}

void test_list_view_row_lookup() {
  RootView root;
  root.set_size({200, 100});
  auto* sv = root.add_child(std::make_unique<ScrollView>());
  sv->set_bounds({0, 0, 200, 100});
  auto* lv = static_cast<ListView*>(
      sv->set_contents(std::make_unique<ListView>()));
  struct Uniform final : ListView::Model {
    size_t row_count() const override { return 100; }
    float row_height(size_t, float) const override { return 20; }
    void bind_row(View&, size_t) override {}
  } model;
  lv->set_model(&model);
  lv->set_row_factory([] { return std::make_unique<ProbeView>(); });
  sv->layout();

  // Offset -> row: boundaries land on the following row.
  CHECK(lv->row_at_offset(0) == 0);
  CHECK(lv->row_at_offset(19.9f) == 0);
  CHECK(lv->row_at_offset(20) == 1);
  CHECK(lv->row_at_offset(1e9f) == 99);  // clamps to the last row
  CHECK(lv->row_offset(3) == 60);
  CHECK(lv->row_offset(999) == 1980);    // clamps to the last row start

  // Viewport top tracks the scroll offset (chat near-top paging hook).
  CHECK(lv->first_visible_row() == 0);
  sv->set_scroll_offset(25);
  CHECK(lv->first_visible_row() == 1);  // row 1 spans [20,40)
  sv->set_scroll_offset(40);
  CHECK(lv->first_visible_row() == 2);
  sv->scroll_to_bottom();  // max_scroll = 2000 - 100 = 1900
  CHECK(lv->first_visible_row() == 95);
  sv->scroll_to_top();
  CHECK(lv->first_visible_row() == 0);
}

class EditableListModel final : public ListView::Model {
 public:
  std::vector<float> heights;
  std::vector<size_t> bound;

  size_t row_count() const override { return heights.size(); }
  float row_height(size_t i, float) const override { return heights[i]; }
  void bind_row(View&, size_t i) override { bound.push_back(i); }
};

struct ScrollListRig {
  RootView root;
  ScrollView* sv = nullptr;
  ListView* lv = nullptr;
  EditableListModel model;

  ScrollListRig(size_t rows, float height, Size viewport) {
    root.set_size(viewport);
    sv = root.add_child(std::make_unique<ScrollView>());
    sv->set_bounds({0, 0, viewport.w, viewport.h});
    lv = static_cast<ListView*>(
        sv->set_contents(std::make_unique<ListView>()));
    model.heights.assign(rows, height);
    lv->set_model(&model);
    lv->set_row_factory([] { return std::make_unique<ProbeView>(); });
    sv->layout();
  }
};

void test_list_view_rows_changed() {
  ScrollListRig rig(4000, 20.0f, {300, 200});
  CHECK(rig.lv->measured_rows() == 4000);

  // Changing the last row measures one height and is not linear work.
  rig.lv->reset_height_evals();
  rig.model.heights[3999] = 50.0f;
  rig.lv->rows_changed(3999, 1);
  CHECK(rig.lv->height_evals() == 1);
  CHECK(rig.lv->total_height() == 3999 * 20.0f + 50.0f);

  // A change in the middle measures and rebinds only the changed rows.
  rig.sv->set_scroll_offset(2000);
  rig.model.bound.clear();
  rig.lv->reset_height_evals();
  rig.model.heights[100] = 30.0f;
  rig.model.heights[101] = 30.0f;
  rig.lv->rows_changed(100, 2);
  CHECK(rig.lv->height_evals() == 2);
  CHECK(rig.model.bound.size() == 2);
  if (rig.model.bound.size() == 2) {
    CHECK(rig.model.bound[0] == 100 && rig.model.bound[1] == 101);
  }
  CHECK(rig.lv->total_height() == 3997 * 20.0f + 2 * 30.0f + 50.0f);

  // A content change at the same height still rebinds the row.
  rig.model.bound.clear();
  rig.lv->reset_height_evals();
  rig.lv->rows_changed(102, 1);
  CHECK(rig.lv->height_evals() == 1);
  CHECK(rig.model.bound.size() == 1);
  if (rig.model.bound.size() == 1) CHECK(rig.model.bound[0] == 102);

  // Offsets match a full reload row for row.
  auto offsets = [&] {
    std::vector<float> out;
    for (size_t i = 0; i < rig.lv->row_count(); ++i)
      out.push_back(rig.lv->row_offset(i));
    out.push_back(rig.lv->total_height());
    return out;
  };
  const auto incremental = offsets();
  rig.lv->reload();
  const auto full = offsets();
  CHECK(incremental.size() == full.size());
  for (size_t i = 0; i < full.size(); ++i)
    CHECK(std::abs(incremental[i] - full[i]) < 0.01f);
}

void test_list_view_rows_removed() {
  ScrollListRig rig(4000, 20.0f, {300, 200});
  rig.lv->reset_height_evals();
  rig.model.heights.pop_back();
  rig.lv->rows_removed(3999, 1);
  CHECK(rig.lv->height_evals() == 0);
  CHECK(rig.lv->row_count() == 3999);
  CHECK(rig.lv->total_height() == 3999 * 20.0f);

  // Removing visible rows rebinds only the shifted suffix, not rows
  // before the removal point.
  rig.sv->set_scroll_offset(2000);
  rig.model.bound.clear();
  rig.lv->reset_height_evals();
  rig.model.heights.erase(rig.model.heights.begin() + 105,
                          rig.model.heights.begin() + 107);
  rig.lv->rows_removed(105, 2);
  CHECK(rig.lv->height_evals() == 0);
  CHECK(rig.lv->row_count() == 3997);
  CHECK(rig.lv->total_height() == 3997 * 20.0f);
  CHECK(!rig.model.bound.empty());
  for (size_t index : rig.model.bound) CHECK(index >= 105);

  auto offsets = [&] {
    std::vector<float> out;
    for (size_t i = 0; i < rig.lv->row_count(); ++i)
      out.push_back(rig.lv->row_offset(i));
    out.push_back(rig.lv->total_height());
    return out;
  };
  const auto incremental = offsets();
  rig.lv->reload();
  const auto full = offsets();
  CHECK(incremental.size() == full.size());
  for (size_t i = 0; i < full.size(); ++i)
    CHECK(std::abs(incremental[i] - full[i]) < 0.01f);
}

void test_list_view_invalid_row_updates_reload() {
  ScrollListRig rig(20, 20.0f, {300, 200});
  const auto expect_reload = [&](size_t evals) {
    CHECK(rig.lv->height_evals() == evals);
    CHECK(rig.lv->row_count() == rig.model.heights.size());
  };

  // Model length changed without a matching rows_changed call.
  rig.model.heights.push_back(20.0f);
  rig.lv->reset_height_evals();
  rig.lv->rows_changed(0, 1);
  expect_reload(21);

  // Out-of-range change index and count past the end.
  rig.lv->reset_height_evals();
  rig.lv->rows_changed(21, 1);
  expect_reload(21);
  rig.lv->reset_height_evals();
  rig.lv->rows_changed(20, 2);
  expect_reload(21);

  // Removal count disagrees with the model.
  rig.lv->reset_height_evals();
  rig.lv->rows_removed(0, 1);
  expect_reload(21);

  // Removal index is past the remaining rows.
  rig.model.heights.pop_back();
  rig.lv->reset_height_evals();
  rig.lv->rows_removed(21, 1);
  expect_reload(20);
  rig.lv->reset_height_evals();
  rig.lv->rows_removed(0, 21);
  expect_reload(20);
}

void test_list_view_scripted_matches_reload() {
  ScrollListRig rig(4000, 20.0f, {320, 220});
  uint32_t seed = 0x5EED1234u;
  auto rnd = [&](uint32_t bound) {
    seed = seed * 1664525u + 1013904223u;
    return bound ? seed % bound : 0u;
  };
  auto next_height = [&] { return 8.0f + static_cast<float>(rnd(50)); };
  for (int step = 0; step < 400; ++step) {
    rig.model.bound.clear();
    const uint32_t op = rnd(10);
    if (op < 4 && !rig.model.heights.empty()) {
      const size_t index = rnd(static_cast<uint32_t>(rig.model.heights.size()));
      const size_t count =
          std::min<size_t>(1 + rnd(3), rig.model.heights.size() - index);
      for (size_t i = index; i < index + count; ++i)
        rig.model.heights[i] = next_height();
      rig.lv->rows_changed(index, count);
    } else if (op < 6) {
      const size_t count = 1 + rnd(3);
      for (size_t i = 0; i < count; ++i)
        rig.model.heights.push_back(next_height());
      rig.lv->rows_appended(count);
    } else if (op < 8) {
      const size_t count = 1 + rnd(2);
      const size_t index =
          rnd(static_cast<uint32_t>(rig.model.heights.size() + 1));
      rig.model.heights.insert(rig.model.heights.begin() + index, count,
                               next_height());
      rig.lv->rows_inserted(index, count);
    } else if (rig.model.heights.size() > 10) {
      const size_t index = rnd(static_cast<uint32_t>(rig.model.heights.size()));
      const size_t count =
          std::min<size_t>(1 + rnd(3), rig.model.heights.size() - index);
      rig.model.heights.erase(rig.model.heights.begin() + index,
                              rig.model.heights.begin() + index + count);
      rig.lv->rows_removed(index, count);
    }
    rig.sv->set_scroll_offset(
        static_cast<float>(rnd(static_cast<uint32_t>(
            std::max(1.0f, rig.lv->total_height())))));
  }

  auto offsets = [&] {
    std::vector<float> out;
    for (size_t i = 0; i < rig.lv->row_count(); ++i)
      out.push_back(rig.lv->row_offset(i));
    out.push_back(rig.lv->total_height());
    return out;
  };
  const auto incremental = offsets();
  rig.lv->reload();
  const auto full = offsets();
  CHECK(incremental.size() == full.size());
  for (size_t i = 0; i < full.size(); ++i)
    CHECK(std::abs(incremental[i] - full[i]) < 0.01f);
}

void test_list_view_scroll_anchoring() {
  // Default: the first visible row stays at its viewport position when
  // rows above it change height.
  {
    ScrollListRig rig(100, 20.0f, {200, 100});
    rig.sv->set_scroll_offset(500);
    CHECK(rig.lv->first_visible_row() == 25);
    rig.lv->reset_height_evals();
    rig.model.heights[10] = 40.0f;
    rig.lv->rows_changed(10, 1);
    CHECK(rig.lv->height_evals() == 1);
    CHECK(rig.sv->scroll_offset() == 520);
    CHECK(rig.lv->first_visible_row() == 25);

    // Partially scrolled top row keeps its exact offset too.
    rig.sv->set_scroll_offset(510);
    CHECK(rig.lv->first_visible_row() == 24);
    rig.model.heights[5] = 40.0f;
    rig.lv->rows_changed(5, 1);
    CHECK(rig.sv->scroll_offset() == 530);
    CHECK(rig.lv->first_visible_row() == 24);
  }

  // Inserting or removing rows above the anchor keeps the same content row
  // at the viewport top.
  {
    ScrollListRig rig(100, 20.0f, {200, 100});
    rig.sv->set_scroll_offset(500);
    CHECK(rig.lv->first_visible_row() == 25);
    rig.model.heights.insert(rig.model.heights.begin(), 2, 30.0f);
    rig.lv->rows_inserted(0, 2);
    CHECK(rig.sv->scroll_offset() == 560);
    CHECK(rig.lv->first_visible_row() == 27);

    rig.model.heights.erase(rig.model.heights.begin(),
                            rig.model.heights.begin() + 2);
    rig.lv->rows_removed(0, 2);
    CHECK(rig.sv->scroll_offset() == 500);
    CHECK(rig.lv->first_visible_row() == 25);
  }

  // Opt-in bottom pinning.
  {
    ScrollListRig rig(100, 20.0f, {200, 100});
    rig.sv->scroll_to_bottom();
    CHECK(rig.sv->scroll_offset() == 1900);
    CHECK(rig.lv->first_visible_row() == 95);

    // Default off: growing the last row leaves the first visible row put.
    rig.model.heights[99] = 60.0f;
    rig.lv->rows_changed(99, 1);
    CHECK(rig.sv->max_scroll() == 1940);
    CHECK(rig.sv->scroll_offset() == 1900);
    CHECK(rig.lv->first_visible_row() == 95);

    // Stick to bottom while at the bottom.
    rig.lv->set_stick_to_bottom(true);
    rig.sv->scroll_to_bottom();
    CHECK(rig.sv->scroll_offset() == 1940);
    rig.lv->reset_height_evals();
    rig.model.heights[99] = 100.0f;
    rig.lv->rows_changed(99, 1);
    CHECK(rig.lv->height_evals() == 1);
    CHECK(rig.sv->max_scroll() == 1980);
    CHECK(rig.sv->scroll_offset() == 1980);

    // Away from the bottom the first visible row still stays put.
    rig.sv->set_scroll_offset(400);
    CHECK(rig.lv->first_visible_row() == 20);
    rig.model.heights[99] = 150.0f;
    rig.lv->rows_changed(99, 1);
    CHECK(rig.sv->scroll_offset() == 400);
    CHECK(rig.lv->first_visible_row() == 20);
  }
}

class RowHookView final : public View {
 public:
  std::function<void(const MouseEvent&)> on_event;
  bool on_mouse(const MouseEvent& e) override {
    const auto cb = on_event;
    if (cb) cb(e);
    return true;
  }
};

class RowEventModel final : public ListView::Model {
 public:
  std::vector<float> heights;
  ListView* list = nullptr;
  bool remove_on_click = false;
  int handled = 0;

  size_t row_count() const override { return heights.size(); }
  float row_height(size_t i, float) const override { return heights[i]; }
  void bind_row(View& row, size_t i) override {
    auto* hook = static_cast<RowHookView*>(&row);
    hook->on_event = [this, i](const MouseEvent& e) {
      if (e.kind != MouseKind::Down) return;
      if (remove_on_click) {
        heights.erase(heights.begin() + static_cast<ptrdiff_t>(i));
        list->rows_removed(i, 1);
      } else {
        heights[i] += 10.0f;
        list->rows_changed(i, 1);
      }
      ++handled;
    };
  }
};

void test_list_view_rows_changed_from_row_handler() {
  RootView root;
  root.set_size({200, 120});
  auto* sv = root.add_child(std::make_unique<ScrollView>());
  sv->set_bounds({0, 0, 200, 120});
  auto* lv = static_cast<ListView*>(
      sv->set_contents(std::make_unique<ListView>()));
  RowEventModel model;
  model.heights.assign(20, 30.0f);
  model.list = lv;
  lv->set_model(&model);
  lv->set_row_factory([] { return std::make_unique<RowHookView>(); });
  sv->layout();

  // The row changes its own height from inside its mouse handler.
  lv->reset_height_evals();
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 75, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 20, 75, MouseButton::Left));
  CHECK(model.handled == 1);
  CHECK(lv->height_evals() == 1);
  CHECK(lv->row_count() == 20);
  CHECK(lv->row_offset(3) == 100);
  CHECK(lv->total_height() == 20 * 30.0f + 10.0f);

  // Removing the row from inside its own handler is safe too.
  model.remove_on_click = true;
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 45, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 20, 45, MouseButton::Left));
  CHECK(model.handled == 2);
  CHECK(model.heights.size() == 19);
  CHECK(lv->row_count() == 19);
  CHECK(lv->total_height() == 19 * 30.0f + 10.0f);
}

// --- M8.3: text layout engine ---------------------------------------------

class LazyProbe final : public ListView::Model {
 public:
  struct Row {
    float lines = 0;
    float extra = 0;
  };
  std::vector<Row> rows;
  bool estimates = true;
  bool bad_estimates = false;
  mutable std::vector<size_t> bound;

  float actual_height(size_t i, float width) const {
    const Row& r = rows[i];
    const float narrow = width < 260.0f ? 1.0f : 0.0f;
    return 18.0f + 10.0f * r.lines + narrow * 7.0f * r.extra;
  }
  size_t row_count() const override { return rows.size(); }
  float row_height(size_t i, float width) const override {
    return actual_height(i, width);
  }
  float estimated_row_height(size_t i, float width) const override {
    if (!estimates)
      return ListView::Model::estimated_row_height(i, width);
    if (bad_estimates) {
      switch ((i * 5 + 1) % 12) {
        case 0: return 0.0f;
        case 1: return -40.0f;
        case 2: return std::numeric_limits<float>::quiet_NaN();
        case 3: return std::numeric_limits<float>::infinity();
        case 4: return -std::numeric_limits<float>::infinity();
        case 5: return 5000.0f;
        case 6: return 1.0e-6f;
        case 7: return actual_height(i, width) * 80.0f;
        case 8: return actual_height(i, width) * 0.05f;
        case 9: return 1.0f;
        default: return actual_height(i, width) + 37.0f;
      }
    }
    const Row& r = rows[i];
    const float narrow = width < 260.0f ? 1.0f : 0.0f;
    return 16.0f + 6.0f * r.lines + narrow * 10.0f * r.extra +
           static_cast<float>(i % 3);
  }
  void bind_row(View&, size_t i) override { bound.push_back(i); }
};

struct LazyListRig {
  RootView root;
  ScrollView* sv = nullptr;
  ListView* lv = nullptr;
  LazyProbe model;

  LazyListRig(size_t count, Size viewport, bool use_estimates = true,
              bool bad = false) {
    root.set_size(viewport);
    sv = root.add_child(std::make_unique<ScrollView>());
    sv->set_bounds({0, 0, viewport.w, viewport.h});
    lv = static_cast<ListView*>(
        sv->set_contents(std::make_unique<ListView>()));
    model.estimates = use_estimates;
    model.bad_estimates = bad;
    model.rows.resize(count);
    for (size_t i = 0; i < count; ++i) {
      model.rows[i] = {static_cast<float>(i % 5),
                       static_cast<float>((i * 3) % 3)};
    }
    lv->set_row_factory([] { return std::make_unique<ProbeView>(); });
    lv->reset_height_evals();
    lv->set_model(&model);
    sv->layout();
  }
};

std::vector<View*> row_views_by_y(ListView* lv) {
  std::vector<View*> rows;
  for (const auto& child : lv->children()) rows.push_back(child.get());
  std::sort(rows.begin(), rows.end(), [](View* a, View* b) {
    return a->bounds().y < b->bounds().y;
  });
  return rows;
}

void test_list_view_lazy_heights_counters() {
  const Size viewport{300, 240};
  for (bool use_estimates : {true, false}) {
    LazyListRig rig(10000, viewport, use_estimates, false);
    auto check_evals = [&]() {
      if (use_estimates) {
        CHECK(rig.lv->height_evals() > 0);
        CHECK(rig.lv->height_evals() <= 64);
        CHECK(rig.lv->measured_rows() <= 64);
      } else {
        CHECK(rig.lv->height_evals() == 10000);
        CHECK(rig.lv->measured_rows() == 10000);
      }
    };
    auto check_visible = [&]() {
      const auto range = rig.lv->realized_range();
      const std::vector<View*> views = row_views_by_y(rig.lv);
      CHECK(!views.empty());
      if (views.empty()) return;
      CHECK(views.size() == range.second - range.first + 1);
      const float width = rig.lv->size().w;
      for (size_t k = 0; k < views.size(); ++k) {
        const size_t index = range.first + k;
        const float actual = rig.model.actual_height(index, width);
        CHECK(std::fabs(views[k]->bounds().h - actual) < 0.01f);
        CHECK(std::fabs(views[k]->bounds().y - rig.lv->row_offset(index)) <
              0.01f);
        if (k + 1 < views.size()) {
          CHECK(std::fabs(views[k]->bounds().y + views[k]->bounds().h -
                          views[k + 1]->bounds().y) < 0.01f);
        }
      }
    };

    check_evals();
    check_visible();

    rig.lv->reset_height_evals();
    rig.sv->set_bounds({0, 0, 250, viewport.h});
    rig.sv->layout();
    check_evals();
    check_visible();

    rig.sv->set_scroll_offset(rig.lv->row_offset(5000));
    rig.sv->layout();
    const size_t middle = rig.lv->first_visible_row();
    const float middle_screen =
        rig.lv->row_offset(middle) - rig.sv->scroll_offset();
    rig.lv->reset_height_evals();
    rig.sv->set_bounds({0, 0, 280, viewport.h});
    rig.sv->layout();
    check_evals();
    check_visible();
    if (use_estimates) {
      CHECK(std::fabs((rig.lv->row_offset(middle) - rig.sv->scroll_offset()) -
                      middle_screen) < 0.5f);
      CHECK(rig.lv->first_visible_row() == middle);
    }

    rig.lv->set_stick_to_bottom(true);
    rig.sv->scroll_to_bottom();
    rig.sv->layout();
    rig.lv->reset_height_evals();
    rig.sv->set_bounds({0, 0, 250, viewport.h});
    rig.sv->layout();
    check_evals();
    check_visible();
    if (use_estimates) {
      CHECK(std::fabs(rig.sv->scroll_offset() - rig.sv->max_scroll()) < 0.5f);
      const auto range = rig.lv->realized_range();
      CHECK(range.second == rig.lv->row_count() - 1);
      const std::vector<View*> views = row_views_by_y(rig.lv);
      if (!views.empty()) {
        const float bottom = rig.lv->bounds().y + views.back()->bounds().y +
                             views.back()->bounds().h;
        CHECK(std::fabs(bottom - rig.sv->size().h) < 0.5f);
      }
    }
  }
}

void test_list_view_lazy_random_against_reference() {
  const Size viewport{240, 180};
  uint32_t seed = 0x1A2B3C4Du;
  auto rnd = [&](uint32_t bound) {
    seed = seed * 1664525u + 1013904223u;
    return bound ? seed % bound : 0u;
  };
  auto next_row = [&]() {
    return LazyProbe::Row{static_cast<float>(rnd(5)),
                          static_cast<float>(rnd(3))};
  };
  for (bool stick : {false, true}) {
    LazyListRig rig(80, viewport, true, true);
    LazyListRig ref(80, viewport, false, false);
    rig.lv->set_stick_to_bottom(stick);
    const size_t counts_init = rig.lv->row_count();
    CHECK(ref.lv->row_count() == counts_init);
    for (int step = 0; step < 60; ++step) {
      struct Anchor {
        bool valid = false;
        bool at_bottom = false;
        size_t row = 0;
        float screen = 0;
        float height = 0;
        float width = 0;
      };
      Anchor anchor;
      if (rig.lv->row_count() > 0) {
        anchor.valid = true;
        anchor.at_bottom =
            stick && rig.sv->scroll_offset() >= rig.sv->max_scroll() - 0.01f;
        anchor.row = rig.lv->first_visible_row();
        anchor.screen = rig.lv->row_offset(anchor.row) - rig.sv->scroll_offset();
        anchor.height = rig.model.actual_height(anchor.row, rig.lv->size().w);
        anchor.width = rig.lv->size().w;
      }
      size_t mapped = anchor.row;
      bool mapped_valid = anchor.valid;
      const uint32_t op = rnd(7);
      size_t insert_at = 0, insert_count = 0;
      if (op == 0) {
        const size_t count = 1 + rnd(3);
        for (size_t i = 0; i < count; ++i) {
          const auto row = next_row();
          rig.model.rows.push_back(row);
          ref.model.rows.push_back(row);
        }
        rig.lv->rows_appended(count);
        ref.lv->rows_appended(count);
      } else if (op == 1) {
        insert_count = 1 + rnd(2);
        insert_at = rnd(static_cast<uint32_t>(rig.model.rows.size() + 1));
        const auto row = next_row();
        for (size_t i = 0; i < insert_count; ++i) {
          rig.model.rows.insert(rig.model.rows.begin() + insert_at, row);
          ref.model.rows.insert(ref.model.rows.begin() + insert_at, row);
        }
        rig.lv->rows_inserted(insert_at, insert_count);
        ref.lv->rows_inserted(insert_at, insert_count);
        if (anchor.row >= insert_at) mapped += insert_count;
      } else if (op == 2 && !rig.model.rows.empty()) {
        const size_t index =
            rnd(static_cast<uint32_t>(rig.model.rows.size()));
        const size_t count = std::min<size_t>(
            1 + rnd(2), rig.model.rows.size() - index);
        for (size_t i = index; i < index + count; ++i) {
          const auto row = next_row();
          rig.model.rows[i] = row;
          ref.model.rows[i] = row;
        }
        rig.lv->rows_changed(index, count);
        ref.lv->rows_changed(index, count);
      } else if (op == 3 && rig.model.rows.size() > 40) {
        const size_t count = std::min<size_t>(
            1 + rnd(3), rig.model.rows.size() - 30);
        const size_t index =
            rnd(static_cast<uint32_t>(rig.model.rows.size() - count + 1));
        rig.model.rows.erase(rig.model.rows.begin() + index,
                             rig.model.rows.begin() + index + count);
        ref.model.rows.erase(ref.model.rows.begin() + index,
                             ref.model.rows.begin() + index + count);
        rig.lv->rows_removed(index, count);
        ref.lv->rows_removed(index, count);
        if (anchor.row >= index + count)
          mapped -= count;
        else if (anchor.row >= index)
          mapped_valid = false;
      } else if (op == 4) {
        const float total = rig.lv->total_height();
        const uint32_t bound =
            static_cast<uint32_t>(std::max(1.0f, total));
        rig.sv->set_scroll_offset(static_cast<float>(rnd(bound)));
        rig.sv->layout();
        anchor.valid = false;
      } else if (op == 5) {
        const float width = 180.0f + static_cast<float>(rnd(160));
        rig.sv->set_bounds({0, 0, width, viewport.h});
        rig.sv->layout();
        ref.sv->set_bounds({0, 0, width, viewport.h});
        ref.sv->layout();
      } else {
        const size_t changes = 1 + rnd(2);
        for (size_t k = 0; k < changes && !rig.model.rows.empty(); ++k) {
          const size_t index =
              rnd(static_cast<uint32_t>(rig.model.rows.size()));
          const auto row = next_row();
          rig.model.rows[index] = row;
          ref.model.rows[index] = row;
        }
        rig.lv->reload();
        ref.lv->reload();
      }
      rig.sv->layout();
      ref.sv->layout();

      const auto range = rig.lv->realized_range();
      const std::vector<View*> views = row_views_by_y(rig.lv);
      CHECK(!views.empty());
      CHECK(rig.lv->row_count() == rig.model.rows.size());
      CHECK(ref.lv->row_count() == ref.model.rows.size());
      if (views.empty()) continue;
      CHECK(views.size() == range.second - range.first + 1);
      auto ref_offset = [&](size_t i) {
        if (i >= ref.lv->row_count()) return ref.lv->total_height();
        return ref.lv->row_offset(i);
      };
      for (size_t k = 0; k < views.size(); ++k) {
        const size_t index = range.first + k;
        const float actual = ref_offset(index + 1) - ref_offset(index);
        CHECK(std::fabs(views[k]->bounds().h - actual) < 0.05f);
        CHECK(std::fabs(views[k]->bounds().y - rig.lv->row_offset(index)) <
              0.05f);
        if (k + 1 < views.size()) {
          CHECK(std::fabs(views[k]->bounds().y + views[k]->bounds().h -
                          views[k + 1]->bounds().y) < 0.05f);
        }
      }
      if (op != 4) {
        if (anchor.at_bottom && stick) {
          CHECK(std::fabs(rig.sv->scroll_offset() - rig.sv->max_scroll()) <
                0.5f);
          CHECK(std::fabs(rig.sv->scroll_offset() + rig.sv->size().h -
                          rig.lv->total_height()) < 0.5f);
          CHECK(range.second == rig.lv->row_count() - 1);
        } else if (mapped_valid && mapped < rig.lv->row_count()) {
          const float new_height =
              ref_offset(mapped + 1) - ref_offset(mapped);
          float expected_screen = anchor.screen;
          if (anchor.screen < -0.01f && anchor.height > 0.0f &&
              anchor.width != rig.lv->size().w) {
            expected_screen = anchor.screen * (new_height / anchor.height);
          }
          const float desired = rig.lv->row_offset(mapped) - expected_screen;
          if (desired >= -0.5f && desired <= rig.sv->max_scroll() + 0.5f) {
            const float screen =
                rig.lv->row_offset(mapped) - rig.sv->scroll_offset();
            CHECK(std::fabs(screen - expected_screen) < 0.5f);
          }
        }
      }
    }
    (void)counts_init;
  }
}

void test_list_view_lazy_wheel_walk() {
  const Size viewport{240, 200};
  LazyListRig rig(120, viewport, true, false);
  rig.sv->scroll_to_bottom();
  rig.sv->layout();
  const size_t n = rig.lv->row_count();
  auto active_positions = [&]() {
    const auto range = rig.lv->realized_range();
    const std::vector<View*> views = row_views_by_y(rig.lv);
    std::vector<std::pair<size_t, float>> out;
    for (size_t k = 0; k < views.size(); ++k) {
      const size_t index = range.first + k;
      if (index >= n) continue;
      const float y = views[k]->point_to_root({0, 0}).y -
                      rig.sv->point_to_root({0, 0}).y;
      out.push_back({index, y});
    }
    return out;
  };
  std::vector<bool> seen(n, false);
  std::vector<size_t> order;
  auto record = [&](const std::vector<std::pair<size_t, float>>& visible) {
    std::vector<size_t> fresh;
    for (const auto& [row, y] : visible) {
      (void)y;
      if (!seen[row]) {
        seen[row] = true;
        fresh.push_back(row);
      }
    }
    std::sort(fresh.begin(), fresh.end(), std::greater<size_t>());
    for (size_t row : fresh) order.push_back(row);
  };
  record(active_positions());
  int steps = 0;
  while (rig.sv->scroll_offset() > 0.001f && steps < 5000) {
    const float old_offset = rig.sv->scroll_offset();
    const float hint = std::max(0.0f, old_offset - 24.0f);
    const float expected_shift = old_offset - hint;
    const auto before = active_positions();
    rig.root.dispatch_mouse(
        {MouseKind::Wheel, {40, 40}, MouseButton::None, 1});
    rig.sv->layout();
    const auto after = active_positions();
    for (const auto& [row, y_before] : before) {
      for (const auto& [row_after, y_after] : after) {
        if (row_after == row) {
          CHECK(std::fabs((y_after - y_before) - expected_shift) < 0.5f);
          break;
        }
      }
    }
    record(after);
    ++steps;
  }
  CHECK(rig.sv->scroll_offset() <= 0.001f);
  CHECK(order.size() == n);
  for (size_t k = 0; k < order.size(); ++k)
    CHECK(order[k] == n - 1 - k);
}

void test_list_view_lazy_thumb_ends() {
  const Size viewport{220, 180};
  LazyListRig rig(150, viewport, true, true);
  const size_t n = rig.lv->row_count();
  const Rect track = rig.sv->scrollbar_track_rect();
  CHECK(track.w > 0);
  const Rect first_thumb = rig.sv->scrollbar_thumb_rect();
  CHECK(first_thumb.h > 0);
  const float x = first_thumb.x + first_thumb.w * 0.5f;
  const float grab = first_thumb.h * 0.5f;

  rig.root.dispatch_mouse(mouse(MouseKind::Down, x, first_thumb.y + grab,
                                MouseButton::Left));
  rig.root.dispatch_mouse(mouse(MouseKind::Move, x,
                                track.y + track.h + 20.0f + grab,
                                MouseButton::Left));
  rig.root.dispatch_mouse(mouse(MouseKind::Up, x,
                                track.y + track.h + 20.0f + grab,
                                MouseButton::Left));
  rig.sv->layout();
  CHECK(rig.sv->scroll_offset() > 0);
  CHECK(std::fabs(rig.sv->scroll_offset() - rig.sv->max_scroll()) < 0.5f);
  {
    const auto range = rig.lv->realized_range();
    CHECK(range.second == n - 1);
    const std::vector<View*> views = row_views_by_y(rig.lv);
    CHECK(!views.empty());
    if (!views.empty()) {
      const float top =
          rig.lv->bounds().y + views.back()->bounds().y;
      const float bottom = top + views.back()->bounds().h;
      CHECK(top >= -0.5f);
      CHECK(bottom <= rig.sv->size().h + 0.5f);
    }
  }

  const Rect thumb_bottom = rig.sv->scrollbar_thumb_rect();
  const float grab_bottom = thumb_bottom.h * 0.5f;
  const float x_bottom = thumb_bottom.x + thumb_bottom.w * 0.5f;
  rig.root.dispatch_mouse(mouse(MouseKind::Down, x_bottom,
                                thumb_bottom.y + grab_bottom,
                                MouseButton::Left));
  rig.root.dispatch_mouse(mouse(MouseKind::Move, x_bottom, track.y - 20.0f,
                                MouseButton::Left));
  rig.root.dispatch_mouse(mouse(MouseKind::Up, x_bottom, track.y - 20.0f,
                                MouseButton::Left));
  rig.sv->layout();
  CHECK(rig.sv->scroll_offset() <= 0.001f);
  {
    const auto range = rig.lv->realized_range();
    CHECK(range.first == 0);
    const std::vector<View*> views = row_views_by_y(rig.lv);
    CHECK(!views.empty());
    if (!views.empty()) {
      const float top = rig.lv->bounds().y + views.front()->bounds().y;
      const float bottom = top + views.front()->bounds().h;
      CHECK(std::fabs(top) < 0.5f);
      CHECK(bottom <= rig.sv->size().h + 0.5f);
    }
  }
}

void test_list_view_lazy_scroll_to_row() {
  const Size viewport{260, 180};
  LazyListRig rig(300, viewport, true, false);
  for (size_t target : {size_t{0}, size_t{1}, size_t{37}, size_t{150},
                        size_t{220}}) {
    rig.sv->set_scroll_offset(rig.lv->row_offset(target));
    rig.sv->layout();
    CHECK(rig.lv->first_visible_row() == target);
    const auto range = rig.lv->realized_range();
    CHECK(range.first == target);
    const std::vector<View*> views = row_views_by_y(rig.lv);
    if (!views.empty()) {
      const float top = rig.lv->bounds().y + views.front()->bounds().y;
      CHECK(std::fabs(top) < 0.5f);
    }
  }
  rig.sv->scroll_to_bottom();
  rig.sv->layout();
  const auto range = rig.lv->realized_range();
  CHECK(range.second == rig.lv->row_count() - 1);
  const std::vector<View*> views = row_views_by_y(rig.lv);
  if (!views.empty()) {
    const float top = rig.lv->bounds().y + views.back()->bounds().y;
    CHECK(top >= -0.5f);
    CHECK(top + views.back()->bounds().h <= rig.sv->size().h + 0.5f);
  }
}

class HeightModel final : public ListView::Model {
 public:
  std::vector<float> real;
  float estimate = 20.0f;
  float factor = 0.0f;
  bool narrow_grows = false;

  size_t row_count() const override { return real.size(); }
  float row_height(size_t i, float w) const override {
    return narrow_grows ? real[i] * 300.0f / w : real[i];
  }
  float estimated_row_height(size_t i, float w) const override {
    return factor > 0.0f ? row_height(i, w) * factor : estimate;
  }
  void bind_row(View&, size_t) override {}
};

struct HeightRig {
  RootView root;
  HeightModel model;
  ScrollView* sv = nullptr;
  ListView* lv = nullptr;

  HeightRig(std::vector<float> heights, float estimate, float factor, float h,
            bool narrow_grows = false, float width = 300.0f) {
    model.real = std::move(heights);
    model.estimate = estimate;
    model.factor = factor;
    model.narrow_grows = narrow_grows;
    root.set_size({width, h});
    sv = root.add_child(std::make_unique<ScrollView>());
    sv->set_bounds({0, 0, width, h});
    lv = static_cast<ListView*>(
        sv->set_contents(std::make_unique<ListView>()));
    lv->set_row_factory([] { return std::make_unique<ProbeView>(); });
    lv->set_model(&model);
    sv->layout();
  }

  std::map<size_t, float> rows() const {
    std::vector<const View*> views;
    for (const auto& child : lv->children()) views.push_back(child.get());
    std::sort(views.begin(), views.end(), [](const View* a, const View* b) {
      return a->bounds().y < b->bounds().y;
    });
    std::map<size_t, float> out;
    size_t index = lv->realized_range().first;
    for (const View* row : views)
      out[index++] = row->bounds().y + lv->bounds().y;
    return out;
  }

  void wheel(float delta) {
    root.dispatch_mouse(
        {MouseKind::Wheel, {10, 10}, MouseButton::None, delta});
  }
};

void test_list_view_lazy_wheel_walk_both_ways() {
  std::mt19937 rng(4);
  auto make_heights = [&](size_t n, float lo, float hi) {
    std::uniform_real_distribution<float> d(lo, hi);
    std::vector<float> out(n);
    for (float& h : out) h = std::round(d(rng));
    return out;
  };
  struct Kind {
    const char* name;
    float lo, hi, estimate, factor;
  };
  const Kind kinds[] = {{"estimate too small", 100, 600, 20, 0},
                        {"estimate 60 percent", 20, 600, 0, 0.6f},
                        {"estimate 90 percent", 20, 600, 0, 0.9f},
                        {"estimate too large", 20, 60, 300, 0},
                        {"estimate 150 percent", 20, 600, 0, 1.5f}};
  for (const Kind& kind : kinds) {
    for (bool down : {true, false}) {
      int jumps = 0, unseen = 0, not_at_end = 0;
      for (int seed = 0; seed < 6; ++seed) {
        const size_t n = 5 + rng() % 25;
        HeightRig rig(make_heights(n, kind.lo, kind.hi), kind.estimate,
                      kind.factor, 400.0f);
        if (!down) {
          rig.sv->scroll_to_bottom();
          rig.sv->layout();
        }
        std::vector<float> seen_to(n, 0.0f);
        std::vector<float> seen_from = rig.model.real;
        auto note = [&] {
          for (const auto& [i, y] : rig.rows()) {
            seen_from[i] =
                std::min(seen_from[i], std::max(0.0f, -y));
            seen_to[i] =
                std::max(seen_to[i], std::min(rig.model.real[i], 400.0f - y));
          }
        };
        note();
        int idle = 0;
        for (int step = 0; step < 4000 && idle < 2; ++step) {
          const auto before = rig.rows();
          rig.wheel(down ? -1.0f : 1.0f);
          const auto after = rig.rows();
          note();
          bool shared = false;
          float moved = 0.0f;
          for (const auto& [i, y] : before) {
            const auto it = after.find(i);
            if (it == after.end()) continue;
            shared = true;
            moved = it->second - y;
            break;
          }
          if (!shared || std::fabs(moved) > 60.5f) ++jumps;
          if (shared && std::fabs(moved) > 0.02f)
            idle = 0;
          else
            ++idle;
        }
        for (size_t i = 0; i < n; ++i) {
          if (seen_from[i] > 0.5f || seen_to[i] < rig.model.real[i] - 0.5f)
            ++unseen;
        }
        const auto last = rig.rows();
        const bool at_end = down ? last.count(n - 1) != 0
                                 : last.count(0) != 0;
        if (!at_end) ++not_at_end;
      }
      (void)kind.name;
      CHECK(jumps == 0);
      CHECK(unseen == 0);
      CHECK(not_at_end == 0);
    }
  }
}

void test_list_view_lazy_tall_anchor_fraction() {
  std::vector<float> heights(60, 60.0f);
  heights[0] = 400.0f;
  {
    HeightRig rig(heights, 20.0f, 0.0f, 400.0f, true);
    rig.sv->set_scroll_offset(250.0f);
    rig.sv->layout();
    CHECK(rig.lv->first_visible_row() == 0);
    const float old_h = rig.model.row_height(0, rig.lv->size().w);
    const float old_screen = rig.lv->row_offset(0) - rig.sv->scroll_offset();
    CHECK(old_screen < -0.5f);
    rig.model.real[0] = 400.0f;
    rig.sv->set_bounds({0, 0, 900.0f, 400.0f});
    rig.sv->layout();
    const float new_h = rig.model.row_height(0, rig.lv->size().w);
    CHECK(new_h < old_h);
    CHECK(rig.lv->first_visible_row() == 0);
    const float screen = rig.lv->row_offset(0) - rig.sv->scroll_offset();
    CHECK(std::fabs(screen - old_screen * (new_h / old_h)) < 0.5f);
  }
  {
    HeightRig rig(heights, 20.0f, 0.0f, 400.0f, true);
    rig.sv->set_scroll_offset(250.0f);
    rig.sv->layout();
    const float old_offset = rig.sv->scroll_offset();
    const float old_screen = rig.lv->row_offset(0) - rig.sv->scroll_offset();
    rig.model.real[0] = 150.0f;
    rig.lv->rows_changed(0, 1);
    rig.sv->layout();
    CHECK(rig.lv->first_visible_row() > 0);
    const float screen = rig.lv->row_offset(0) - rig.sv->scroll_offset();
    CHECK(std::fabs(rig.sv->scroll_offset() - old_offset) < 0.5f);
    CHECK(std::fabs(screen - old_screen) < 0.5f);
  }
  {
    HeightRig rig(heights, 20.0f, 0.0f, 400.0f, true);
    rig.sv->set_scroll_offset(250.0f);
    rig.sv->layout();
    const float old_offset = rig.sv->scroll_offset();
    const float old_screen = rig.lv->row_offset(0) - rig.sv->scroll_offset();
    rig.model.real[0] = 150.0f;
    rig.lv->reload();
    rig.sv->layout();
    CHECK(rig.lv->first_visible_row() > 0);
    const float screen = rig.lv->row_offset(0) - rig.sv->scroll_offset();
    CHECK(std::fabs(rig.sv->scroll_offset() - old_offset) < 0.5f);
    CHECK(std::fabs(screen - old_screen) < 0.5f);
  }
}

class GrowRowModel final : public ListView::Model {
 public:
  std::vector<float> heights;
  std::vector<float> estimates;
  bool use_estimates = true;
  bool width_scales = false;
  float base_width = 300.0f;

  size_t row_count() const override { return heights.size(); }
  float scaled(float height, float width) const {
    return width_scales ? height * base_width / width : height;
  }
  float row_height(size_t i, float width) const override {
    return scaled(heights[i], width);
  }
  float estimated_row_height(size_t i, float width) const override {
    if (!use_estimates) return ListView::Model::kNoEstimate;
    const float estimate = estimates.empty() ? 20.0f : estimates[i];
    return scaled(estimate, width);
  }
  void bind_row(View&, size_t) override {}
};

struct GrowListRig {
  RootView root;
  ScrollView* sv = nullptr;
  ListView* lv = nullptr;
  GrowRowModel model;

  GrowListRig(std::vector<float> row_heights, bool estimates,
              Size viewport = {300.0f, 240.0f}, bool width_scales = false) {
    model.heights = std::move(row_heights);
    model.estimates = model.heights;
    model.use_estimates = estimates;
    model.width_scales = width_scales;
    root.set_size(viewport);
    sv = root.add_child(std::make_unique<ScrollView>());
    sv->set_bounds({0, 0, viewport.w, viewport.h});
    lv = static_cast<ListView*>(
        sv->set_contents(std::make_unique<ListView>()));
    lv->set_row_factory([] { return std::make_unique<ProbeView>(); });
    lv->set_model(&model);
    sv->layout();
  }

  float screen_y(size_t row) const {
    return lv->row_offset(row) - sv->scroll_offset();
  }
  void set_row_height(size_t index, float height, bool sync_estimate = true) {
    model.heights[index] = height;
    if (sync_estimate) model.estimates[index] = height;
  }
};

void test_list_view_growing_row_stays() {
  for (bool estimates : {false, true}) {
    for (bool stick : {false, true}) {
      GrowListRig rig({40.0f, 1200.0f, 40.0f, 40.0f, 40.0f, 40.0f, 40.0f,
                       40.0f},
                      estimates);
      rig.lv->set_stick_to_bottom(stick);
      rig.sv->set_scroll_offset(rig.lv->row_offset(1) + 120.0f);
      rig.sv->layout();
      CHECK(rig.lv->first_visible_row() == 1);
      const float offset = rig.sv->scroll_offset();
      CHECK(offset == 160.0f);
      CHECK(rig.screen_y(1) == -120.0f);
      for (int step = 0; step < 12; ++step) {
        rig.set_row_height(1, 1200.0f + 25.0f * static_cast<float>(step + 1));
        rig.lv->rows_changed(1, 1);
        CHECK(rig.sv->scroll_offset() == offset);
        CHECK(rig.screen_y(1) == -120.0f);
        if (step % 2 == 0) {
          rig.sv->layout();
          CHECK(rig.sv->scroll_offset() == offset);
          CHECK(rig.screen_y(1) == -120.0f);
        }
      }
    }
    if (estimates) {
      for (bool stick : {false, true}) {
        GrowListRig rig({40.0f, 1200.0f, 40.0f, 40.0f, 40.0f, 40.0f, 40.0f,
                         40.0f},
                        true);
        rig.lv->set_stick_to_bottom(stick);
        rig.sv->set_scroll_offset(rig.lv->row_offset(1) + 120.0f);
        rig.sv->layout();
        const float offset = rig.sv->scroll_offset();
        CHECK(offset == 160.0f);
        for (int step = 0; step < 12; ++step) {
          rig.set_row_height(1,
                             1200.0f + 27.0f * static_cast<float>(step + 1));
          rig.lv->reload();
          CHECK(rig.sv->scroll_offset() == offset);
          CHECK(rig.screen_y(1) == -120.0f);
          if (step % 2 == 0) {
            rig.sv->layout();
            CHECK(rig.sv->scroll_offset() == offset);
          }
        }
      }
    }
  }
}

void test_list_view_growing_row_context() {
  for (bool estimates : {false, true}) {
    for (bool stick : {false, true}) {
      // Middle row with rows after it.
      {
        GrowListRig rig({40.0f, 1200.0f, 50.0f, 60.0f, 70.0f, 80.0f},
                        estimates);
        rig.lv->set_stick_to_bottom(stick);
        rig.sv->set_scroll_offset(rig.lv->row_offset(1) + 120.0f);
        rig.sv->layout();
        CHECK(rig.lv->first_visible_row() == 1);
        const float offset = rig.sv->scroll_offset();
        const float tail_start = rig.lv->row_offset(2);
        CHECK(offset == 160.0f);
        float total_growth = 0.0f;
        for (int step = 0; step < 12; ++step) {
          total_growth += 20.0f;
          rig.set_row_height(
              1, 1200.0f + total_growth);
          rig.lv->rows_changed(1, 1);
          CHECK(rig.sv->scroll_offset() == offset);
          CHECK(rig.screen_y(1) == -120.0f);
          CHECK(std::fabs((rig.lv->row_offset(2) - tail_start) - total_growth) <
                0.01f);
        }
      }

      // The growing row is the last one.
      {
        GrowListRig rig({40.0f, 40.0f, 40.0f, 40.0f, 1200.0f}, estimates);
        rig.lv->set_stick_to_bottom(stick);
        rig.sv->set_scroll_offset(rig.lv->row_offset(4) + 120.0f);
        rig.sv->layout();
        CHECK(rig.lv->first_visible_row() == 4);
        const float offset = rig.sv->scroll_offset();
        CHECK(offset == 280.0f);
        for (int step = 0; step < 10; ++step) {
          rig.set_row_height(4,
                             1200.0f + 30.0f * static_cast<float>(step + 1));
          rig.lv->rows_changed(4, 1);
          CHECK(rig.sv->scroll_offset() == offset);
          CHECK(rig.screen_y(4) == -120.0f);
        }
      }

      // Together with rows_appended.
      {
        GrowListRig rig({40.0f, 1200.0f, 50.0f, 60.0f, 70.0f, 80.0f},
                        estimates);
        rig.lv->set_stick_to_bottom(stick);
        rig.sv->set_scroll_offset(rig.lv->row_offset(1) + 120.0f);
        rig.sv->layout();
        const float offset = rig.sv->scroll_offset();
        CHECK(offset == 160.0f);
        for (int step = 0; step < 6; ++step) {
          rig.set_row_height(1, 1200.0f + 15.0f * static_cast<float>(step + 1));
          rig.lv->rows_changed(1, 1);
          CHECK(rig.sv->scroll_offset() == offset);
          CHECK(rig.screen_y(1) == -120.0f);
          rig.model.heights.push_back(45.0f);
          rig.model.estimates.push_back(45.0f);
          rig.lv->rows_appended(1);
          CHECK(rig.sv->scroll_offset() == offset);
          CHECK(rig.screen_y(1) == -120.0f);
        }
      }

      // A row above changes height, alone and together with the growing row.
      {
        GrowListRig rig({40.0f, 1200.0f, 50.0f, 60.0f, 70.0f, 80.0f},
                        estimates);
        rig.lv->set_stick_to_bottom(stick);
        rig.sv->set_scroll_offset(rig.lv->row_offset(1) + 120.0f);
        rig.sv->layout();
        CHECK(rig.screen_y(1) == -120.0f);
        CHECK(rig.sv->scroll_offset() == 160.0f);

        rig.set_row_height(0, 90.0f);
        rig.lv->rows_changed(0, 1);
        CHECK(rig.screen_y(1) == -120.0f);
        CHECK(rig.sv->scroll_offset() == 210.0f);

        rig.set_row_height(0, 130.0f);
        rig.set_row_height(1, 1300.0f);
        rig.lv->rows_changed(0, 2);
        CHECK(rig.screen_y(1) == -120.0f);
        CHECK(rig.sv->scroll_offset() == 250.0f);

        rig.set_row_height(1, 1350.0f);
        rig.lv->rows_changed(1, 1);
        CHECK(rig.screen_y(1) == -120.0f);
        CHECK(rig.sv->scroll_offset() == 250.0f);
      }
    }
  }
}

void test_list_view_growing_row_bottom() {
  for (bool estimates : {false, true}) {
    GrowListRig rig({40.0f, 40.0f, 40.0f, 40.0f, 1200.0f}, estimates);
    rig.lv->set_stick_to_bottom(true);
    rig.sv->scroll_to_bottom();
    rig.sv->layout();
    CHECK(rig.sv->scroll_offset() == rig.sv->max_scroll());

    for (int step = 0; step < 8; ++step) {
      rig.set_row_height(4, 1200.0f + 35.0f * static_cast<float>(step + 1));
      rig.lv->rows_changed(4, 1);
      CHECK(rig.sv->scroll_offset() == rig.sv->max_scroll());
    }

    const float bottom = rig.sv->scroll_offset();
    rig.root.dispatch_mouse(
        {MouseKind::Wheel, {10, 10}, MouseButton::None, 1.0f});
    rig.sv->layout();
    CHECK(rig.sv->scroll_offset() == bottom - 24.0f);
    const float stopped = rig.sv->scroll_offset();
    rig.set_row_height(4, 1200.0f + 35.0f * 9.0f);
    rig.lv->rows_changed(4, 1);
    CHECK(rig.sv->scroll_offset() == stopped);
    CHECK(rig.sv->scroll_offset() < rig.sv->max_scroll());

    int guard = 0;
    while (rig.sv->scroll_offset() < rig.sv->max_scroll() - 0.5f &&
           guard++ < 100) {
      rig.root.dispatch_mouse(
          {MouseKind::Wheel, {10, 10}, MouseButton::None, -1.0f});
      rig.sv->layout();
    }
    CHECK(rig.sv->scroll_offset() == rig.sv->max_scroll());
    for (int step = 0; step < 4; ++step) {
      rig.set_row_height(4, 1200.0f + 35.0f * static_cast<float>(10 + step));
      rig.lv->rows_changed(4, 1);
      CHECK(rig.sv->scroll_offset() == rig.sv->max_scroll());
    }
  }
}

void test_list_view_growing_row_estimates() {
  for (bool stick : {false, true}) {
    GrowListRig rig({40.0f, 1200.0f, 40.0f, 40.0f, 40.0f, 40.0f, 40.0f,
                     40.0f, 40.0f, 40.0f},
                    true);
    rig.lv->set_stick_to_bottom(stick);
    rig.sv->set_scroll_offset(rig.lv->row_offset(1) + 120.0f);
    rig.sv->layout();
    const float offset = rig.sv->scroll_offset();
    CHECK(offset == 160.0f);
    CHECK(rig.screen_y(1) == -120.0f);
    for (int step = 0; step < 10; ++step) {
      rig.set_row_height(1, 1200.0f + 40.0f * static_cast<float>(step + 1),
                         false);
      rig.model.estimates[1] = (step % 2 == 0) ? 1.0f : 50000.0f;
      rig.lv->rows_changed(1, 1);
      CHECK(rig.sv->scroll_offset() == offset);
      CHECK(rig.screen_y(1) == -120.0f);
      if (step % 3 == 0) {
        rig.sv->layout();
        CHECK(rig.sv->scroll_offset() == offset);
        CHECK(rig.screen_y(1) == -120.0f);
      }
    }
  }

  // Reload builds estimates first and then measures the visible row.
  GrowListRig rig({40.0f, 1200.0f, 40.0f, 40.0f, 40.0f, 40.0f, 40.0f,
                   40.0f, 40.0f, 40.0f},
                  true);
  rig.sv->set_scroll_offset(rig.lv->row_offset(1) + 120.0f);
  rig.sv->layout();
  const float offset = rig.sv->scroll_offset();
  for (int step = 0; step < 8; ++step) {
    rig.set_row_height(1, 1200.0f + 30.0f * static_cast<float>(step + 1),
                       false);
    rig.model.estimates[1] = (step % 2 == 0) ? 1.0f : 50000.0f;
    rig.lv->reload();
    CHECK(rig.sv->scroll_offset() == offset);
    CHECK(rig.screen_y(1) == -120.0f);
  }
}

void test_list_view_growing_row_viewport_width() {
  // Viewport height changes during growth, away from the bottom.
  for (bool estimates : {false, true}) {
    for (bool stick : {false, true}) {
      GrowListRig rig({40.0f, 1200.0f, 50.0f, 60.0f, 70.0f, 80.0f},
                      estimates);
      rig.lv->set_stick_to_bottom(stick);
      rig.sv->set_scroll_offset(rig.lv->row_offset(1) + 120.0f);
      rig.sv->layout();
      const float offset = rig.sv->scroll_offset();
      CHECK(offset == 160.0f);
      CHECK(rig.screen_y(1) == -120.0f);
      for (float viewport_h : {320.0f, 160.0f, 280.0f, 180.0f, 360.0f,
                               200.0f}) {
        rig.sv->set_bounds({0, 0, 300.0f, viewport_h});
        rig.sv->layout();
        CHECK(rig.sv->scroll_offset() == offset);
        CHECK(rig.screen_y(1) == -120.0f);
        rig.set_row_height(1, rig.model.heights[1] + 25.0f);
        rig.lv->rows_changed(1, 1);
        CHECK(rig.sv->scroll_offset() == offset);
        CHECK(rig.screen_y(1) == -120.0f);
      }
    }
  }

  // Viewport height changes while pinned to the bottom.
  for (bool estimates : {false, true}) {
    GrowListRig rig({40.0f, 40.0f, 40.0f, 40.0f, 1200.0f}, estimates);
    rig.lv->set_stick_to_bottom(true);
    rig.sv->scroll_to_bottom();
    rig.sv->layout();
    for (float viewport_h : {180.0f, 300.0f, 160.0f, 260.0f}) {
      rig.sv->set_bounds({0, 0, 300.0f, viewport_h});
      rig.sv->layout();
      CHECK(rig.sv->scroll_offset() == rig.sv->max_scroll());
      rig.set_row_height(4, rig.model.heights[4] + 30.0f);
      rig.lv->rows_changed(4, 1);
      CHECK(rig.sv->scroll_offset() == rig.sv->max_scroll());
    }
  }

  // Width change between two growth steps scales once, then growth at the
  // new width keeps the offset again.
  for (bool estimates : {false, true}) {
    for (bool stick : {false, true}) {
      GrowListRig rig({40.0f, 1200.0f, 50.0f, 60.0f, 70.0f, 80.0f},
                      estimates, {300.0f, 240.0f}, true);
      rig.lv->set_stick_to_bottom(stick);
      rig.sv->set_scroll_offset(rig.lv->row_offset(1) + 120.0f);
      rig.sv->layout();
      CHECK(rig.lv->first_visible_row() == 1);
      CHECK(std::fabs(rig.screen_y(1) + 120.0f) < 0.01f);

      rig.set_row_height(1, rig.model.heights[1] + 80.0f);
      rig.lv->rows_changed(1, 1);
      const float offset = rig.sv->scroll_offset();
      const float old_width = rig.lv->size().w;
      const float old_height = rig.model.row_height(1, old_width);
      const float old_screen = rig.screen_y(1);

      rig.sv->set_bounds({0, 0, 200.0f, 240.0f});
      rig.sv->layout();
      const float new_width = rig.lv->size().w;
      CHECK(new_width != old_width);
      const float new_height = rig.model.row_height(1, new_width);
      const float expected_screen = old_screen * (new_height / old_height);
      const float expected_offset =
          rig.lv->row_offset(1) - expected_screen;
      CHECK(std::fabs(rig.screen_y(1) - expected_screen) < 0.05f);
      CHECK(std::fabs(rig.sv->scroll_offset() - expected_offset) < 0.05f);

      const float scaled_offset = rig.sv->scroll_offset();
      rig.sv->layout();
      CHECK(std::fabs(rig.sv->scroll_offset() - scaled_offset) < 0.01f);

      rig.set_row_height(1, rig.model.heights[1] + 80.0f);
      rig.lv->rows_changed(1, 1);
      CHECK(std::fabs(rig.sv->scroll_offset() - scaled_offset) < 0.05f);
      CHECK(std::fabs(rig.screen_y(1) - expected_screen) < 0.05f);
      (void)offset;
    }
  }
}

void test_list_view_shrinking_row_matches_eager() {
  auto check_same = [](GrowListRig& estimates, GrowListRig& plain) {
    CHECK(estimates.sv->scroll_offset() == plain.sv->scroll_offset());
    CHECK(estimates.lv->first_visible_row() == plain.lv->first_visible_row());
    const size_t row = plain.lv->first_visible_row();
    CHECK(std::fabs(estimates.screen_y(row) - plain.screen_y(row)) < 0.01f);
  };
  const std::vector<float> middle_heights{
      40.0f, 1200.0f, 60.0f, 60.0f, 60.0f, 60.0f, 60.0f, 60.0f, 60.0f,
      60.0f, 60.0f, 60.0f};

  for (bool stick : {false, true}) {
    // A row that gets shorter in several steps, then grows and shrinks in
    // turn, matches the list without estimates.
    {
      GrowListRig estimates(middle_heights, true);
      GrowListRig plain(middle_heights, false);
      estimates.lv->set_stick_to_bottom(stick);
      plain.lv->set_stick_to_bottom(stick);
      estimates.sv->set_scroll_offset(estimates.lv->row_offset(1) + 600.0f);
      plain.sv->set_scroll_offset(plain.lv->row_offset(1) + 600.0f);
      estimates.sv->layout();
      plain.sv->layout();
      CHECK(estimates.sv->scroll_offset() == 640.0f);
      CHECK(estimates.screen_y(1) == -600.0f);
      check_same(estimates, plain);

      auto set_row = [&](float height) {
        estimates.set_row_height(1, height);
        plain.set_row_height(1, height);
        estimates.lv->rows_changed(1, 1);
        plain.lv->rows_changed(1, 1);
      };
      for (float height :
           {1150.0f, 1100.0f, 1050.0f, 1000.0f, 950.0f, 900.0f}) {
        set_row(height);
        check_same(estimates, plain);
        CHECK(estimates.sv->scroll_offset() == 640.0f);
        CHECK(estimates.screen_y(1) == -600.0f);
        CHECK(estimates.lv->first_visible_row() == 1);
      }
      for (float height : {1050.0f, 1200.0f, 950.0f, 700.0f, 650.0f}) {
        set_row(height);
        check_same(estimates, plain);
        CHECK(estimates.sv->scroll_offset() == 640.0f);
        CHECK(estimates.screen_y(1) == -600.0f);
        CHECK(estimates.lv->first_visible_row() == 1);
      }
    }

    // The row becomes shorter than its scrolled part and ends above the
    // viewport; the offset still fits and rows after it are visible.
    {
      GrowListRig estimates(middle_heights, true);
      GrowListRig plain(middle_heights, false);
      estimates.lv->set_stick_to_bottom(stick);
      plain.lv->set_stick_to_bottom(stick);
      estimates.sv->set_scroll_offset(estimates.lv->row_offset(1) + 600.0f);
      plain.sv->set_scroll_offset(plain.lv->row_offset(1) + 600.0f);
      estimates.sv->layout();
      plain.sv->layout();
      estimates.set_row_height(1, 400.0f);
      plain.set_row_height(1, 400.0f);
      estimates.lv->rows_changed(1, 1);
      plain.lv->rows_changed(1, 1);
      check_same(estimates, plain);
      CHECK(estimates.sv->scroll_offset() == 640.0f);
      CHECK(plain.sv->scroll_offset() == 640.0f);
      CHECK(estimates.screen_y(1) == -600.0f);
      CHECK(plain.screen_y(1) == -600.0f);
      CHECK(estimates.lv->first_visible_row() > 1);
      CHECK(estimates.lv->realized_range() == plain.lv->realized_range());
    }

    // The list becomes shorter than the old offset: both clamp to the end.
    {
      GrowListRig estimates(middle_heights, true);
      GrowListRig plain(middle_heights, false);
      estimates.lv->set_stick_to_bottom(stick);
      plain.lv->set_stick_to_bottom(stick);
      estimates.sv->set_scroll_offset(estimates.lv->row_offset(1) + 600.0f);
      plain.sv->set_scroll_offset(plain.lv->row_offset(1) + 600.0f);
      estimates.sv->layout();
      plain.sv->layout();
      estimates.set_row_height(1, 100.0f);
      plain.set_row_height(1, 100.0f);
      estimates.lv->rows_changed(1, 1);
      plain.lv->rows_changed(1, 1);
      check_same(estimates, plain);
      CHECK(estimates.sv->scroll_offset() == estimates.sv->max_scroll());
      CHECK(plain.sv->scroll_offset() == plain.sv->max_scroll());
      CHECK(std::fabs(estimates.sv->max_scroll() -
                      plain.sv->max_scroll()) < 0.01f);
      CHECK(estimates.sv->scroll_offset() == 500.0f);
    }
  }

  // At the bottom, shrinking follows with stick on; with stick off both
  // match each other as the end clamps the offset.
  for (bool stick : {false, true}) {
    GrowListRig estimates({40.0f, 40.0f, 40.0f, 1200.0f}, true);
    GrowListRig plain({40.0f, 40.0f, 40.0f, 1200.0f}, false);
    estimates.lv->set_stick_to_bottom(stick);
    plain.lv->set_stick_to_bottom(stick);
    estimates.sv->scroll_to_bottom();
    plain.sv->scroll_to_bottom();
    estimates.sv->layout();
    plain.sv->layout();
    check_same(estimates, plain);
    for (float height : {1100.0f, 950.0f, 800.0f, 650.0f, 500.0f, 350.0f,
                         200.0f, 80.0f, 40.0f}) {
      estimates.set_row_height(3, height);
      plain.set_row_height(3, height);
      estimates.lv->rows_changed(3, 1);
      plain.lv->rows_changed(3, 1);
      if (stick) {
        CHECK(estimates.sv->scroll_offset() == estimates.sv->max_scroll());
        CHECK(plain.sv->scroll_offset() == plain.sv->max_scroll());
      }
      check_same(estimates, plain);
    }
  }
}

void test_list_view_lazy_offset_writes() {
  LazyListRig rig(10000, {300, 400}, true, false);
  rig.lv->set_stick_to_bottom(true);
  rig.sv->scroll_to_bottom();
  rig.sv->layout();

  rig.lv->reset_offset_writes();
  rig.sv->layout();
  CHECK(rig.lv->offset_writes() == 0);

  rig.lv->reset_offset_writes();
  rig.model.rows.back().lines += 0.5f;
  rig.lv->rows_changed(rig.lv->row_count() - 1, 1);
  CHECK(rig.lv->offset_writes() > 0);
  CHECK(rig.lv->offset_writes() <= 4);

  rig.lv->reset_offset_writes();
  rig.root.dispatch_mouse(
      {MouseKind::Wheel, {10, 10}, MouseButton::None, 1.0f});
  rig.sv->layout();
  CHECK(rig.lv->offset_writes() <= 64);
}

void test_list_view_lazy_scroll_callback_budget() {
  LazyListRig rig(500, {260, 180}, true, true);
  int scrolled = 0;
  rig.sv->set_on_scrolled([&](float) { ++scrolled; });

  scrolled = 0;
  rig.sv->set_bounds({0, 0, 240, 180});
  rig.sv->layout();
  CHECK(scrolled <= 1);

  rig.sv->set_scroll_offset(rig.lv->row_offset(250));
  rig.sv->layout();
  scrolled = 0;
  rig.sv->set_bounds({0, 0, 220, 180});
  rig.sv->layout();
  CHECK(scrolled <= 1);

  rig.lv->set_stick_to_bottom(true);
  rig.sv->scroll_to_bottom();
  rig.sv->layout();
  scrolled = 0;
  rig.model.rows.push_back({3.0f, 2.0f});
  rig.lv->rows_appended(1);
  CHECK(scrolled <= 1);
  CHECK(std::fabs(rig.sv->scroll_offset() + rig.sv->size().h -
                  rig.lv->total_height()) < 0.5f);
}

class WidthProbeModel final : public ListView::Model {
 public:
  bool estimates = false;
  float strip_height = 10.0f;
  float full_height = 20.0f;
  float threshold = 190.0f;
  size_t rows = 4;

  size_t row_count() const override { return rows; }
  float row_height(size_t, float width) const override {
    return width < threshold ? strip_height : full_height;
  }
  float estimated_row_height(size_t i, float width) const override {
    return estimates ? row_height(i, width) : ListView::Model::kNoEstimate;
  }
  void bind_row(View&, size_t) override {}
};

struct WidthListRig {
  RootView root;
  ScrollView* sv = nullptr;
  ListView* lv = nullptr;
  WidthProbeModel model;

  WidthListRig(bool estimates, float strip_h, float full_h, size_t rows,
               Size viewport) {
    model.estimates = estimates;
    model.strip_height = strip_h;
    model.full_height = full_h;
    model.rows = rows;
    root.set_size(viewport);
    sv = root.add_child(std::make_unique<ScrollView>());
    sv->set_bounds({0, 0, viewport.w, viewport.h});
    lv = static_cast<ListView*>(
        sv->set_contents(std::make_unique<ListView>()));
    lv->set_row_factory([] { return std::make_unique<ProbeView>(); });
    lv->set_model(&model);
    sv->layout();
  }
};

void test_scroll_view_content_width_settles() {
  for (bool estimates : {false, true}) {
    // Fits at both the probed strip width and the real full width.
    {
      WidthListRig rig(estimates, 10.0f, 20.0f, 4, {200.0f, 100.0f});
      rig.lv->reset_height_evals();
      rig.lv->reset_offset_writes();
      rig.sv->layout();
      CHECK(rig.lv->size().w == 200.0f);
      CHECK(rig.lv->total_height() == 80.0f);
      CHECK(rig.lv->row_offset(1) == 20.0f);
      const auto range = rig.lv->realized_range();
      for (const auto& child : rig.lv->children()) {
        CHECK(child->bounds().w == 200.0f);
        CHECK(child->bounds().h == 20.0f);
      }
      CHECK(range.second >= 3);

      rig.lv->reset_height_evals();
      rig.lv->reset_offset_writes();
      rig.sv->set_bounds({0, 0, 200.0f, 120.0f});
      rig.sv->layout();
      CHECK(rig.lv->height_evals() == 0);
      CHECK(rig.lv->offset_writes() == 0);
      CHECK(rig.lv->size().w == 200.0f);
      CHECK(rig.lv->total_height() == 80.0f);
      for (const auto& child : rig.lv->children()) {
        CHECK(child->bounds().w == 200.0f);
        CHECK(child->bounds().h == 20.0f);
      }
    }
    // Overflows at the strip width: stays there, laid out at the width it
    // really has, even though the full width would fit.
    {
      WidthListRig rig(estimates, 30.0f, 15.0f, 5, {200.0f, 100.0f});
      for (int pass = 0; pass < 2; ++pass) {
        rig.sv->layout();
        CHECK(rig.lv->size().w == 186.0f);
        CHECK(rig.lv->total_height() == 150.0f);
        for (const auto& child : rig.lv->children()) {
          CHECK(child->bounds().w == 186.0f);
          CHECK(child->bounds().h == 30.0f);
        }
      }
      rig.lv->reset_height_evals();
      rig.sv->layout();
      CHECK(rig.lv->height_evals() == 0);
    }
    // Fits only at the strip width; does not fit at the full width.
    {
      WidthListRig rig(estimates, 20.0f, 40.0f, 4, {200.0f, 100.0f});
      for (int pass = 0; pass < 2; ++pass) {
        rig.sv->layout();
        CHECK(rig.lv->size().w == 186.0f);
        CHECK(rig.lv->total_height() == 80.0f);
        for (const auto& child : rig.lv->children()) {
          CHECK(child->bounds().w == 186.0f);
          CHECK(child->bounds().h == 20.0f);
        }
      }
    }
  }
}

void test_listview_viewport_height_changes() {
  const Size initial{300.0f, 300.0f};
  for (bool estimates : {false, true}) {
    LazyListRig rig(1000, initial, estimates, false);
    rig.lv->set_stick_to_bottom(true);
    rig.sv->scroll_to_bottom();
    rig.sv->layout();
    CHECK(std::fabs(rig.sv->scroll_offset() - rig.sv->max_scroll()) < 0.5f);
    const size_t measured = rig.lv->measured_rows();

    rig.lv->reset_height_evals();
    rig.lv->reset_offset_writes();
    rig.sv->set_bounds({0, 0, initial.w, 200.0f});
    rig.sv->layout();
    CHECK(std::fabs(rig.sv->scroll_offset() - rig.sv->max_scroll()) < 0.5f);
    CHECK(rig.lv->height_evals() == 0);
    CHECK(rig.lv->offset_writes() == 0);
    CHECK(rig.lv->measured_rows() == measured);

    rig.lv->reset_height_evals();
    rig.lv->reset_offset_writes();
    rig.sv->set_bounds({0, 0, initial.w, initial.h});
    rig.sv->layout();
    CHECK(std::fabs(rig.sv->scroll_offset() - rig.sv->max_scroll()) < 0.5f);
    CHECK(rig.lv->height_evals() == 0);
    CHECK(rig.lv->offset_writes() == 0);
    CHECK(rig.lv->measured_rows() == measured);

    rig.lv->set_stick_to_bottom(false);
    rig.sv->set_scroll_offset(rig.lv->row_offset(500));
    rig.sv->layout();
    const size_t anchor = rig.lv->first_visible_row();
    const float screen =
        rig.lv->row_offset(anchor) - rig.sv->scroll_offset();
    rig.lv->reset_height_evals();
    rig.lv->reset_offset_writes();
    rig.sv->set_bounds({0, 0, initial.w, 200.0f});
    rig.sv->layout();
    CHECK(rig.lv->first_visible_row() == anchor);
    CHECK(std::fabs((rig.lv->row_offset(anchor) - rig.sv->scroll_offset()) -
                    screen) < 0.5f);
    CHECK(rig.lv->height_evals() == 0);
    CHECK(rig.lv->offset_writes() == 0);
  }
}

class ViewportResizeModel final : public ListView::Model {
 public:
  bool estimates = false;
  std::vector<float> base;

  size_t row_count() const override { return base.size(); }
  float row_height(size_t i, float width) const override {
    return base[i] * 300.0f / width;
  }
  float estimated_row_height(size_t i, float width) const override {
    return estimates ? row_height(i, width) : ListView::Model::kNoEstimate;
  }
  void bind_row(View&, size_t) override {}
};

struct ViewportResizeRig {
  RootView root;
  ScrollView* sv = nullptr;
  ListView* lv = nullptr;
  ViewportResizeModel model;

  ViewportResizeRig(bool use_estimates, Size viewport) {
    model.estimates = use_estimates;
    model.base.assign(16, 25.0f);
    root.set_size(viewport);
    sv = root.add_child(std::make_unique<ScrollView>());
    sv->set_bounds({0, 0, viewport.w, viewport.h});
    lv = static_cast<ListView*>(
        sv->set_contents(std::make_unique<ListView>()));
    lv->set_row_factory([] { return std::make_unique<ProbeView>(); });
    lv->set_model(&model);
    sv->layout();
  }
};

void test_list_view_combined_viewport_resize() {
  enum class State { Bottom, Middle, Top };
  struct Case {
    float w, h;
    bool wider, taller;
  };
  const Case cases[] = {
      {400.0f, 320.0f, true, true},
      {400.0f, 180.0f, true, false},
      {200.0f, 320.0f, false, true},
      {200.0f, 180.0f, false, false},
  };
  const State states[] = {State::Bottom, State::Middle, State::Top};
  const Size initial{300.0f, 240.0f};
  for (bool estimates : {false, true}) {
    for (const State state : states) {
      for (const Case& c : cases) {
        ViewportResizeRig rig(estimates, initial);
        rig.lv->set_stick_to_bottom(state == State::Bottom);
        if (state == State::Bottom) {
          rig.sv->scroll_to_bottom();
          rig.sv->layout();
        } else if (state == State::Middle) {
          rig.sv->set_scroll_offset(rig.lv->row_offset(4));
          rig.sv->layout();
          CHECK(rig.lv->first_visible_row() == 4);
        } else {
          rig.sv->set_scroll_offset(0.0f);
          rig.sv->layout();
        }

        rig.sv->set_bounds({0, 0, c.w, c.h});
        const float maximum = rig.sv->max_scroll();
        if (state == State::Bottom) {
          CHECK(std::fabs(rig.sv->scroll_offset() - maximum) < 0.5f);
          if (maximum > 0.5f) {
            const auto range = rig.lv->realized_range();
            CHECK(range.second == rig.lv->row_count() - 1);
          }
        } else if (state == State::Middle) {
          if (maximum <= 0.0f) {
            CHECK(rig.sv->scroll_offset() <= 0.001f);
          } else {
            CHECK(rig.lv->first_visible_row() == 4);
            const float screen =
                rig.lv->row_offset(4) - rig.sv->scroll_offset();
            CHECK(std::fabs(screen) < 0.5f);
          }
        } else {
          CHECK(rig.sv->scroll_offset() <= 0.001f);
          CHECK(rig.lv->first_visible_row() == 0);
        }

        const float offset = rig.sv->scroll_offset();
        const size_t row = rig.lv->first_visible_row();
        const float total = rig.lv->total_height();
        const auto range = rig.lv->realized_range();
        rig.lv->reset_height_evals();
        rig.lv->reset_offset_writes();
        rig.sv->layout();
        CHECK(std::fabs(rig.sv->scroll_offset() - offset) < 0.01f);
        CHECK(rig.lv->first_visible_row() == row);
        CHECK(std::fabs(rig.lv->total_height() - total) < 0.01f);
        CHECK(rig.lv->realized_range() == range);
        CHECK(rig.lv->height_evals() == 0);
        CHECK(rig.lv->offset_writes() == 0);
        (void)c.wider;
        (void)c.taller;
      }
    }
  }
}

void test_list_view_viewport_crosses_fit() {
  const Size fit{300.0f, 480.0f};
  const Size overflow{300.0f, 160.0f};
  for (bool estimates : {false, true}) {
    // Content fits, then stops fitting while pinned at the bottom.
    {
      ViewportResizeRig rig(estimates, fit);
      rig.lv->set_stick_to_bottom(true);
      rig.sv->scroll_to_bottom();
      rig.sv->layout();
      CHECK(rig.sv->max_scroll() <= 0.0f);
      CHECK(rig.sv->scroll_offset() <= 0.001f);

      rig.sv->set_bounds({0, 0, overflow.w, overflow.h});
      const float maximum = rig.sv->max_scroll();
      CHECK(maximum > 0.5f);
      CHECK(std::fabs(rig.sv->scroll_offset() - maximum) < 0.5f);
      const auto range = rig.lv->realized_range();
      CHECK(range.second == rig.lv->row_count() - 1);

      const float offset = rig.sv->scroll_offset();
      rig.lv->reset_height_evals();
      rig.lv->reset_offset_writes();
      rig.sv->layout();
      CHECK(std::fabs(rig.sv->scroll_offset() - offset) < 0.01f);
      CHECK(rig.lv->height_evals() == 0);
      CHECK(rig.lv->offset_writes() == 0);
    }
    // Content fits, then stops fitting while not pinned: stays at the top.
    {
      ViewportResizeRig rig(estimates, fit);
      rig.sv->set_scroll_offset(0.0f);
      rig.sv->layout();
      rig.sv->set_bounds({0, 0, overflow.w, overflow.h});
      CHECK(rig.sv->max_scroll() > 0.5f);
      CHECK(rig.sv->scroll_offset() <= 0.001f);
      CHECK(rig.lv->first_visible_row() == 0);
    }
    // Content overflows, then fits: every state settles at the top.
    for (bool stick : {false, true}) {
      ViewportResizeRig rig(estimates, overflow);
      rig.lv->set_stick_to_bottom(stick);
      rig.sv->scroll_to_bottom();
      rig.sv->layout();
      rig.sv->set_bounds({0, 0, 400.0f, 320.0f});
      CHECK(rig.sv->max_scroll() <= 0.0f);
      CHECK(rig.sv->scroll_offset() <= 0.001f);
      CHECK(rig.lv->first_visible_row() == 0);
    }
  }
}

void test_list_view_height_query_keeps_scroll_and_anchor() {
  const Size viewport{300.0f, 240.0f};
  for (bool estimates : {false, true}) {
    ViewportResizeRig rig(estimates, viewport);
    rig.lv->set_stick_to_bottom(true);
    rig.sv->scroll_to_bottom();
    rig.sv->layout();
    const float offset = rig.sv->scroll_offset();
    const size_t row = rig.lv->first_visible_row();

    rig.lv->reset_height_evals();
    rig.lv->reset_offset_writes();
    CHECK(rig.lv->preferred_height_for_width(rig.lv->size().w) > 0.0f);
    CHECK(std::fabs(rig.sv->scroll_offset() - offset) < 0.01f);
    CHECK(rig.lv->first_visible_row() == row);
    CHECK(rig.lv->height_evals() == 0);
    CHECK(rig.lv->offset_writes() == 0);

    rig.lv->reset_height_evals();
    rig.lv->reset_offset_writes();
    CHECK(rig.lv->preferred_height_for_width(236.0f) > 0.0f);
    CHECK(std::fabs(rig.sv->scroll_offset() - offset) < 0.01f);
    CHECK(rig.lv->first_visible_row() == row);
    if (estimates) {
      CHECK(rig.lv->height_evals() == 0);
      CHECK(rig.lv->offset_writes() == 0);
    }

    rig.sv->layout();
    CHECK(std::fabs(rig.sv->scroll_offset() - rig.sv->max_scroll()) < 0.5f);
  }
}

void test_text_layout_wrap() {
  text::Layout lay;
  const FontSpec mono{13, false, true};
  const float w0 = measure_ui_text("x", mono);  // uniform mono advance
  CHECK(w0 > 0);
  const std::string text(200, 'x');  // no spaces: one long word
  lay.set_runs({{text, {mono, colors::kBlack, false, {}}}});
  // +1px slack: per-cluster advance sums are float-accumulated, so an
  // exact w0*N width can tip either way on some platforms.
  lay.layout(w0 * 10 + 1);  // 10 chars per line -> hard break at clusters
  CHECK(lay.lines().size() == 20);
  for (const auto& line : lay.lines()) CHECK(line.glyph_count == 10);
  // Fragments never exceed the wrap width.
  for (const auto& f : lay.fragments())
    CHECK(f.bounds.x + f.bounds.w <= w0 * 10 + 0.5f);
  // Height is the sum of line heights.
  float h = 0;
  for (const auto& line : lay.lines()) h += line.height;
  CHECK(lay.height() == h);
}

void test_text_layout_word_wrap() {
  text::Layout lay;
  const FontSpec mono{13, false, true};
  const float w0 = measure_ui_text("x", mono);
  // "aaa bbb cc" at 9 chars: line 1 "aaa bbb " (trailing space), 2 "cc".
  lay.set_runs({{"aaa bbb cc", {mono, colors::kBlack, false, {}}}});
  lay.layout(w0 * 9 + 1);
  CHECK(lay.lines().size() == 2);
  CHECK(lay.text_range(lay.lines()[0].glyph_start,
                       lay.lines()[0].glyph_start +
                           lay.lines()[0].glyph_count) == "aaa bbb ");
  CHECK(lay.text_range(lay.lines()[1].glyph_start,
                       lay.lines()[1].glyph_start +
                           lay.lines()[1].glyph_count) == "cc");
  // Newlines force breaks too.
  lay.set_runs({{"one\ntwo", {mono, colors::kBlack, false, {}}}});
  lay.layout(10000);
  CHECK(lay.lines().size() == 2);
  CHECK(lay.glyph_count() == 7);  // '\n' is a caret position
  // The newline is never part of a drawn fragment (no tofu glyph).
  CHECK(lay.fragments().size() == 2);
  CHECK(lay.fragments()[0].text == "one");
  CHECK(lay.fragments()[1].text == "two");
  CHECK(lay.fragments()[0].bounds.w == measure_ui_text("one", mono));
}

void test_text_layout_styles() {
  text::Layout lay;
  const FontSpec reg{13}, bold{13, true}, mono{13, false, true};
  lay.set_runs({
      {"plain ", {reg, colors::kBlack, false, {}}},
      {"bold", {bold, Color::rgb(200, 0, 0), false, {}}},
      {" and ", {reg, colors::kBlack, false, {}}},
      {"link", {reg, Color::rgb(0, 0, 200), true, "https://x.test"}},
  });
  lay.layout(10000);
  CHECK(lay.lines().size() == 1);
  const auto& frags = lay.fragments();
  CHECK(frags.size() == 4);
  CHECK(!frags[0].font.bold && !frags[0].link);
  CHECK(frags[1].font.bold && frags[1].color == Color::rgb(200, 0, 0));
  CHECK(frags[3].link && frags[3].href == "https://x.test");
  // Adjacent same-style runs merge into one fragment.
  lay.set_runs({
      {"ab", {reg, colors::kBlack, false, {}}},
      {"cd", {reg, colors::kBlack, false, {}}},
  });
  lay.layout(10000);
  CHECK(lay.fragments().size() == 1);
  CHECK(lay.fragments()[0].text == "abcd");
  // Styled runs without whitespace break at run boundaries when they
  // overflow, instead of running off the content width.
  const float w0 = measure_ui_text("x", mono);
  lay.set_runs({
      {"aaaa", {mono, colors::kBlack, false, {}}},
      {"bbbb", {mono, Color::rgb(200, 0, 0), false, {}}},
      {"cccc", {mono, colors::kBlack, false, {}}},
  });
  lay.layout(w0 * 6.0f + 1.0f);
  CHECK(lay.lines().size() >= 2);
  CHECK(lay.glyph_count() == 12);
  CHECK(lay.text() == "aaaabbbbcccc");
}

void test_font_italic_styles() {
  const char* sample = "Kumiko italic 123";
  for (int mask = 0; mask < 8; ++mask) {
    const FontSpec font{13.0f, (mask & 1) != 0, (mask & 2) != 0,
                        (mask & 4) != 0};
    CHECK(measure_ui_text(sample, font) > 0.0f);
    CHECK(ui_line_height(font) > 0.0f);
    text::Layout lay;
    lay.set_base_style(font, colors::kBlack);
    lay.set_runs({{sample, {font, colors::kBlack, false, {}}}});
    lay.layout(10000);
    CHECK(lay.fragments().size() == 1);
    if (!lay.fragments().empty()) {
      const FontSpec& got = lay.fragments()[0].font;
      CHECK(got.bold == font.bold);
      CHECK(got.monospace == font.monospace);
      CHECK(got.italic == font.italic);
    }
  }

  // Runs that differ only in italic stay separate; equal italic runs merge.
  text::Layout lay;
  const FontSpec up{13}, italic{13, false, false, true};
  const FontSpec bold_up{13, true}, bold_italic{13, true, false, true};
  lay.set_runs({
      {"a", {up, colors::kBlack, false, {}}},
      {"b", {italic, colors::kBlack, false, {}}},
      {"c", {bold_up, colors::kBlack, false, {}}},
      {"d", {bold_italic, colors::kBlack, false, {}}},
  });
  lay.layout(10000);
  CHECK(lay.fragments().size() == 4);
  if (lay.fragments().size() == 4) {
    CHECK(!lay.fragments()[0].font.italic);
    CHECK(lay.fragments()[1].font.italic);
    CHECK(!lay.fragments()[2].font.italic &&
          lay.fragments()[2].font.bold);
    CHECK(lay.fragments()[3].font.italic &&
          lay.fragments()[3].font.bold);
  }
  const FontSpec mono_italic{13, false, true, true};
  lay.set_runs({
      {"ab", {italic, colors::kBlack, false, {}}},
      {"cd", {italic, colors::kBlack, false, {}}},
  });
  lay.layout(10000);
  CHECK(lay.fragments().size() == 1);
  lay.set_runs({
      {"ab", {italic, colors::kBlack, false, {}}},
      {"cd", {mono_italic, colors::kBlack, false, {}}},
  });
  lay.layout(10000);
  CHECK(lay.fragments().size() == 2);
}

void test_text_layout_caret() {
  text::Layout lay;
  const FontSpec mono{13, false, true};
  const float w0 = measure_ui_text("x", mono);
  const float lh = ui_line_height(mono);
  lay.set_runs({{"hello world", {mono, colors::kBlack, false, {}}}});
  lay.layout(10000);
  CHECK(lay.caret_pos_for({0, 1}) == 0);
  CHECK(lay.caret_pos_for({10000, 1}) == 11);
  CHECK(lay.caret_pos_for({w0 * 2.5f, 1}) == 3);  // midpoint rule
  CHECK(lay.caret_pos_for({w0 * 2.4f, 1}) == 2);
  // Past the last line and past the text: clamped to the text end.
  CHECK(lay.caret_pos_for({10000, 9999}) == 11);
  (void)lh;
}

void test_text_layout_line_breaks() {
  text::Layout lay;
  const FontSpec mono{13, false, true};
  struct Case {
    const char* text;
    std::vector<uint32_t> clusters;
  };
  const std::vector<Case> cases = {
      {"one\ntwo", {1, 1, 1, 1, 1, 1, 1}},
      {"one\r\ntwo", {1, 1, 1, 2, 1, 1, 1}},
      {"one\rtwo", {1, 1, 1, 1, 1, 1, 1}}};
  for (const Case& tc : cases) {
    CHECK((text::utf8::cluster_lengths(tc.text) == tc.clusters));
    lay.set_runs({{tc.text, {mono, colors::kBlack, false, {}}}});
    lay.layout(10000);
    CHECK(lay.lines().size() == 2);
    CHECK(lay.fragments().size() == 2);
    if (lay.fragments().size() == 2) {
      CHECK(lay.fragments()[0].text == "one");
      CHECK(lay.fragments()[1].text == "two");
    }
    CHECK(lay.text_range(0, lay.glyph_count()) == tc.text);
  }
}

void test_text_layout_byte_glyph_conversion() {
  text::Layout lay;
  const FontSpec mono{13, false, true};
  auto set = [&](const std::string& s) {
    lay.set_runs({{s, {mono, colors::kBlack, false, {}}}});
    lay.layout(10000);
  };

  set("abc");
  CHECK(lay.glyph_count() == 3);
  for (uint32_t g = 0; g <= 3; ++g) {
    CHECK(lay.byte_offset_for_glyph(g) == g);
    CHECK(lay.glyph_for_byte_offset(g) == g);
  }

  set("caf\xC3\xA9");  // "café"
  CHECK(lay.glyph_count() == 4);
  CHECK(lay.glyph_for_byte_offset(0) == 0);
  CHECK(lay.glyph_for_byte_offset(2) == 2);
  CHECK(lay.glyph_for_byte_offset(3) == 3);
  CHECK(lay.glyph_for_byte_offset(4) == 3);  // inside é: cluster start
  CHECK(lay.glyph_for_byte_offset(5) == 4);  // end of text
  CHECK(lay.glyph_for_byte_offset(99) == 4);
  CHECK(lay.byte_offset_for_glyph(3) == 3);
  CHECK(lay.byte_offset_for_glyph(4) == 5);

  const std::string family =
      "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D"
      "\xF0\x9F\x91\xA7";
  CHECK(family.size() == 18);
  const std::string emoji = "a" + family + "b";
  set(emoji);
  CHECK(lay.glyph_count() == 3);
  CHECK(lay.byte_offset_for_glyph(0) == 0);
  CHECK(lay.byte_offset_for_glyph(1) == 1);
  CHECK(lay.byte_offset_for_glyph(2) == 19);
  CHECK(lay.byte_offset_for_glyph(3) == 20);
  CHECK(lay.glyph_for_byte_offset(1) == 1);
  CHECK(lay.glyph_for_byte_offset(5) == 1);
  CHECK(lay.glyph_for_byte_offset(18) == 1);
  CHECK(lay.glyph_for_byte_offset(19) == 2);
  CHECK(lay.glyph_for_byte_offset(20) == 3);
  CHECK(lay.glyph_for_byte_offset(100) == 3);

  set("e\xCC\x81x");
  CHECK(lay.glyph_count() == 2);
  CHECK(lay.glyph_for_byte_offset(0) == 0);
  CHECK(lay.glyph_for_byte_offset(1) == 0);
  CHECK(lay.glyph_for_byte_offset(2) == 0);
  CHECK(lay.glyph_for_byte_offset(3) == 1);
  CHECK(lay.glyph_for_byte_offset(4) == 2);
  CHECK(lay.byte_offset_for_glyph(1) == 3);
  CHECK(lay.byte_offset_for_glyph(2) == 4);

  set("");
  CHECK(lay.glyph_for_byte_offset(0) == 0);
  CHECK(lay.byte_offset_for_glyph(0) == 0);
}

void test_text_layout_emoji_clusters() {
  text::Layout lay;
  // Family emoji (3 bases + 2 ZWJ), JP flag (2 RI) are single clusters.
  lay.set_runs({{"a\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80"
                 "\x8D\xF0\x9F\x91\xA7"
                 "b\xF0\x9F\x87\xAF\xF0\x9F\x87\xB5"
                 "c",
                 {{13}, colors::kBlack, false, {}}}});
  lay.layout(10000);
  CHECK(lay.glyph_count() == 5);
  CHECK(lay.text_range(0, 1) == "a");
  CHECK(lay.text_range(1, 2) ==
        "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F"
        "\x91\xA7");
  CHECK(lay.text_range(3, 4) == "\xF0\x9F\x87\xAF\xF0\x9F\x87\xB5");
  // Combining marks join their base.
  lay.set_runs({{"e\xCC\x81x", {{13}, colors::kBlack, false, {}}}});
  lay.layout(10000);
  CHECK(lay.glyph_count() == 2);
}

// --- M8.3: TextView --------------------------------------------------------

void test_text_view_selection() {
  RootView root;
  root.set_size({400, 200});
  auto* tv = root.add_child(std::make_unique<TextView>());
  tv->set_bounds({0, 0, 400, 200});
  const FontSpec mono{13, false, true};
  tv->set_base_style(mono, colors::kBlack);
  tv->set_plain_text("hello world");
  FakeClipboard clip;
  tv->set_clipboard(&clip);

  const float w0 = measure_ui_text("x", mono);
  // Drag from the gap before 'l' (index 2) to the gap before 'o' (5).
  root.dispatch_mouse(
      mouse(MouseKind::Down, w0 * 2 + 0.1f, 2, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Move, w0 * 5 + 0.1f, 2));
  root.dispatch_mouse(
      mouse(MouseKind::Up, w0 * 5 + 0.1f, 2, MouseButton::Left));
  const auto sel1 = tv->selection();
  CHECK(sel1.first == 2 && sel1.second == 5);
  CHECK(tv->selected_text() == "llo");

  // Backwards drag normalizes.
  root.dispatch_mouse(
      mouse(MouseKind::Down, w0 * 8 + 0.1f, 2, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Move, w0 * 3 + 0.1f, 2));
  root.dispatch_mouse(
      mouse(MouseKind::Up, w0 * 3 + 0.1f, 2, MouseButton::Left));
  const auto sel2 = tv->selection();
  CHECK(sel2.first == 3 && sel2.second == 8);

  // Ctrl+C copies the selection.
  root.dispatch_mouse(mouse(MouseKind::Down, 1, 1, MouseButton::Left));
  root.dispatch_key(key_down('C', true, false, true));
  CHECK(clip.data.empty());  // nothing selected after fresh click
  tv->select_all();
  root.dispatch_key(key_down('C', true, false, true));
  CHECK(clip.data == "hello world");

  // Click without drag clears the selection.
  root.dispatch_mouse(mouse(MouseKind::Down, 1, 1, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 1, 1, MouseButton::Left));
  const auto sel3 = tv->selection();
  CHECK(sel3.first == 0 && sel3.second == 0);
}

void test_text_view_links() {
  RootView root;
  root.set_size({400, 200});
  auto* tv = root.add_child(std::make_unique<TextView>());
  tv->set_bounds({0, 0, 400, 200});
  const FontSpec mono{13, false, true};
  const Color black = colors::kBlack;
  tv->set_runs({
      {"see ", {mono, black, false, {}}},
      {"docs", {mono, Color::rgb(0, 0, 220), true, "https://docs.test"}},
      {" now", {mono, black, false, {}}},
  });
  std::string clicked;
  tv->set_on_link_clicked(
      [&](std::string_view href) { clicked = href; });

  const float w0 = measure_ui_text("x", mono);
  // Click inside "docs" (starts at cluster 4).
  root.dispatch_mouse(
      mouse(MouseKind::Down, w0 * 5 + 0.1f, 2, MouseButton::Left));
  root.dispatch_mouse(
      mouse(MouseKind::Up, w0 * 5 + 0.1f, 2, MouseButton::Left));
  CHECK(clicked == "https://docs.test");

  // Click on plain text: no fire.
  clicked.clear();
  root.dispatch_mouse(mouse(MouseKind::Down, w0 * 10, 2, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, w0 * 10, 2, MouseButton::Left));
  CHECK(clicked.empty());

  // Drag off the link before release: no fire.
  root.dispatch_mouse(
      mouse(MouseKind::Down, w0 * 5 + 0.1f, 2, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Move, w0 * 30, 2));
  root.dispatch_mouse(mouse(MouseKind::Up, w0 * 30, 2, MouseButton::Left));
  CHECK(clicked.empty());
}

float prefix_width(const std::string& text, const FontSpec& font) {
  float x = 0;
  size_t i = 0;
  for (uint32_t len : text::utf8::cluster_lengths(text)) {
    x += measure_ui_text(std::string_view(text).substr(i, len), font);
    i += len;
  }
  return x;
}

void test_text_view_click_callback() {
  const FontSpec mono{13, false, true};
  const Color black = colors::kBlack;
  RootView root;
  root.set_size({400, 200});
  auto* tv = root.add_child(std::make_unique<TextView>());
  tv->set_bounds({0, 0, 400, 200});
  tv->set_base_style(mono, black);
  tv->set_plain_text("hello world");
  std::vector<size_t> clicked;
  tv->set_on_click([&](size_t offset) { clicked.push_back(offset); });
  const auto click = [&](float x, float y, int count = 0) {
    root.dispatch_mouse(mouse(MouseKind::Down, x, y, MouseButton::Left,
                              count));
    root.dispatch_mouse(mouse(MouseKind::Up, x, y, MouseButton::Left));
  };
  const float w0 = measure_ui_text("x", mono);

  // Press alone does not fire; release of a plain click reports the byte
  // offset.
  root.dispatch_mouse(mouse(MouseKind::Down, w0 * 2 + 0.1f, 2,
                            MouseButton::Left));
  CHECK(clicked.empty());
  root.dispatch_mouse(mouse(MouseKind::Up, w0 * 2 + 0.1f, 2,
                            MouseButton::Left));
  CHECK(clicked == std::vector<size_t>({2}));

  // A drag selection does not fire a plain click.
  clicked.clear();
  root.dispatch_mouse(mouse(MouseKind::Down, w0 * 2 + 0.1f, 2,
                            MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Move, w0 * 5 + 0.1f, 2));
  root.dispatch_mouse(mouse(MouseKind::Up, w0 * 5 + 0.1f, 2,
                            MouseButton::Left));
  CHECK(tv->selected_text() == "llo");
  CHECK(clicked.empty());

  // Non-Latin text reports UTF-8 byte offsets, not glyph indices.
  tv->set_plain_text("café 漢字");
  clicked.clear();
  float x = prefix_width("café ", mono) + 0.1f;
  click(x, 2);
  CHECK(clicked.size() == 1 && clicked.back() == std::string("café ").size());
  x = prefix_width("café 漢", mono) + 0.1f;
  click(x, 2);
  CHECK(clicked.size() == 2 && clicked.back() == std::string("café 漢").size());

  // Wrapped lines map to the offset of the glyph at the clicked line.
  const std::string wrapped = "alpha beta gamma";
  tv->set_plain_text(wrapped);
  tv->set_bounds({0, 0, prefix_width("alpha ", mono) + 1.0f, 200});
  tv->layout();
  clicked.clear();
  const auto& lines = tv->layout_data().lines();
  CHECK(lines.size() >= 2);
  if (lines.size() >= 2) {
    const float ly = lines[1].y + lines[1].height * 0.5f;
    click(1.0f, ly);
    CHECK(clicked.size() == 1);
    CHECK(clicked.back() == 6);
    CHECK(wrapped.compare(0, 6, "alpha ") == 0);
    CHECK(wrapped.compare(clicked.back(), 4, "beta") == 0);
  }

  // Below the last line clamps like the selection caret; empty text reports 0.
  tv->set_bounds({0, 0, 400, 200});
  tv->set_plain_text("hello");
  clicked.clear();
  click(prefix_width("he", mono) + 0.1f, 150.0f);
  CHECK(clicked == std::vector<size_t>({2}));
  tv->set_plain_text("");
  clicked.clear();
  click(1.0f, 1.0f);
  CHECK(clicked == std::vector<size_t>({0}));

  // Non-selectable views still report plain clicks.
  tv->set_selectable(false);
  tv->set_plain_text("hello");
  clicked.clear();
  click(prefix_width("he", mono) + 0.1f, 2.0f);
  CHECK(clicked == std::vector<size_t>({2}));
  CHECK(tv->selection().first == 0 && tv->selection().second == 0);

  // Link activation takes precedence over the plain click callback.
  tv->set_selectable(true);
  tv->set_runs({
      {"see ", {mono, black, false, {}}},
      {"docs", {mono, Color::rgb(0, 0, 220), true, "https://docs.test"}},
      {" now", {mono, black, false, {}}},
  });
  clicked.clear();
  std::string href;
  tv->set_on_link_clicked([&](std::string_view value) {
    href = std::string(value);
  });
  click(prefix_width("see d", mono) + 0.1f, 2.0f);
  CHECK(href == "https://docs.test");
  CHECK(clicked.empty());
  tv->set_on_link_clicked(nullptr);

  // Changing the text inside the callback is safe.
  tv->set_plain_text("hello");
  size_t seen = static_cast<size_t>(-1);
  tv->set_on_click([&](size_t offset) {
    seen = offset;
    tv->set_plain_text("changed");
  });
  click(prefix_width("he", mono) + 0.1f, 2.0f);
  CHECK(seen == 2);
  CHECK(tv->layout_data().text() == "changed");

  // Destroying the view inside the callback is safe too.
  RootView doomed_root;
  doomed_root.set_size({200, 100});
  auto* doomed = doomed_root.add_child(std::make_unique<TextView>());
  doomed->set_bounds({0, 0, 200, 100});
  doomed->set_base_style(mono, black);
  doomed->set_plain_text("hello");
  bool destroyed = false;
  doomed->set_on_click([&](size_t) {
    destroyed = true;
    doomed_root.remove_child(doomed);
  });
  doomed_root.dispatch_mouse(
      mouse(MouseKind::Down, 2, 2, MouseButton::Left));
  doomed_root.dispatch_mouse(mouse(MouseKind::Up, 2, 2, MouseButton::Left));
  CHECK(destroyed);
  CHECK(doomed_root.children().empty());
}

void test_text_view_empty_line_clicks() {
  const FontSpec mono{13, false, true};
  RootView root;
  root.set_size({400, 200});
  auto* tv = root.add_child(std::make_unique<TextView>());
  tv->set_bounds({0, 0, 400, 200});
  tv->set_base_style(mono, colors::kBlack);
  std::vector<size_t> clicked;
  tv->set_on_click([&](size_t offset) { clicked.push_back(offset); });
  const auto click = [&](float x, float y) {
    clicked.clear();
    root.dispatch_mouse(mouse(MouseKind::Down, x, y, MouseButton::Left));
    root.dispatch_mouse(mouse(MouseKind::Up, x, y, MouseButton::Left));
    return clicked.size() == 1 ? clicked.back()
                               : static_cast<size_t>(-1);
  };
  const auto check_lines = [&](const std::string& text,
                               const std::vector<size_t>& expected_right,
                               const std::vector<size_t>& expected_left) {
    tv->set_plain_text(text);
    tv->set_bounds({0, 0, 400, 200});
    tv->layout();
    const auto& lines = tv->layout_data().lines();
    CHECK(lines.size() == expected_right.size());
    if (lines.size() != expected_right.size()) return;
    std::vector<size_t> right, left;
    for (const text::Line& line : lines) {
      const float y = line.y + line.height * 0.5f;
      right.push_back(click(300.0f, y));
      left.push_back(click(1.0f, y));
    }
    CHECK(right == expected_right);
    CHECK(left == expected_left);
  };

  check_lines("ab\n\ncd", {2, 3, 6}, {0, 3, 4});
  check_lines("\n\nab", {0, 1, 4}, {0, 1, 2});
  check_lines("ab\n\n", {2, 3}, {0, 3});
  check_lines("\n", {0}, {0});
  check_lines("ab\r\n\r\ncd", {2, 4, 8}, {0, 4, 6});

  // A selection from an empty line to the end of the next line includes the
  // empty line's newline, and copies the same text.
  tv->set_plain_text("ab\n\ncd");
  tv->set_bounds({0, 0, 400, 200});
  tv->layout();
  const auto& lines = tv->layout_data().lines();
  CHECK(lines.size() == 3);
  if (lines.size() == 3) {
    FakeClipboard clip;
    tv->set_clipboard(&clip);
    const float empty_y = lines[1].y + lines[1].height * 0.5f;
    const float cd_y = lines[2].y + lines[2].height * 0.5f;
    root.dispatch_mouse(mouse(MouseKind::Down, 1.0f, empty_y,
                              MouseButton::Left));
    root.dispatch_mouse(mouse(MouseKind::Move, 300.0f, cd_y));
    root.dispatch_mouse(
        mouse(MouseKind::Up, 300.0f, cd_y, MouseButton::Left));
    CHECK(tv->selected_text() == "\ncd");
    root.dispatch_key(key_down('C', true, false, true));
    CHECK(clip.data == "\ncd");
  }
}

void test_text_view_set_selection() {
  const FontSpec mono{13, false, true};
  RootView root;
  root.set_size({400, 200});
  auto* tv = root.add_child(std::make_unique<TextView>());
  tv->set_bounds({0, 0, 400, 200});
  tv->set_base_style(mono, colors::kBlack);
  tv->set_plain_text("hello world");
  FakeClipboard clip;
  tv->set_clipboard(&clip);
  root.set_focus(tv);

  const auto is_selection = [&](uint32_t b, uint32_t e) {
    return tv->selection() == std::pair<uint32_t, uint32_t>{b, e};
  };

  tv->set_selection(2, 5);
  CHECK(is_selection(2, 5));
  CHECK(tv->selected_text() == "llo");
  root.dispatch_key(key_down('C', true, false, true));
  CHECK(clip.data == "llo");

  tv->set_selection(8, 3);
  CHECK(is_selection(3, 8));
  CHECK(tv->selected_text() == "lo wo");
  clip.data.clear();
  root.dispatch_key(key_down('C', true, false, true));
  CHECK(clip.data == "lo wo");

  tv->set_selection(999, 4);
  CHECK(is_selection(4, 11));
  CHECK(tv->selected_text() == "o world");
  tv->set_selection(999, 999);
  CHECK(is_selection(0, 0));
  CHECK(tv->selected_text().empty());

  tv->set_selection(5, 5);
  CHECK(is_selection(0, 0));
  CHECK(tv->selected_text().empty());
  clip.data.clear();
  root.dispatch_key(key_down('C', true, false, true));
  CHECK(clip.data.empty());

  // A programmatic selection during a mouse drag is ignored.
  const float w0 = measure_ui_text("x", mono);
  root.dispatch_mouse(mouse(MouseKind::Down, 0.1f, 2, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Move, w0 * 3 + 0.1f, 2));
  CHECK(is_selection(0, 3));
  tv->set_selection(5, 8);
  CHECK(is_selection(0, 3));
  root.dispatch_mouse(mouse(MouseKind::Move, w0 * 2 + 0.1f, 2));
  root.dispatch_mouse(
      mouse(MouseKind::Up, w0 * 2 + 0.1f, 2, MouseButton::Left));
  CHECK(is_selection(0, 2));
  tv->set_selection(5, 8);
  CHECK(is_selection(5, 8));
  CHECK(tv->selected_text() == " wo");

  // Selection is ignored when the view is not selectable.
  tv->set_selectable(false);
  CHECK(is_selection(0, 0));
  tv->set_selection(1, 3);
  CHECK(is_selection(0, 0));
  CHECK(tv->selected_text().empty());
  clip.data = "old";
  CHECK(tv->on_key(key_down('C', true, false, true)));
  CHECK(clip.data == "old");
  tv->set_selectable(true);
  tv->set_selection(1, 4);
  CHECK(tv->selected_text() == "ell");

  // Byte offsets from layout conversion select non-Latin text.
  tv->set_plain_text("caf\xC3\xA9 \xE6\xBC\xA2\xE5\xAD\x97");
  const std::string& text = tv->layout_data().text();
  const std::string match = "\xE6\xBC\xA2\xE5\xAD\x97";
  const size_t begin = text.find(match);
  CHECK(begin != std::string::npos);
  const uint32_t gb = tv->layout_data().glyph_for_byte_offset(begin);
  const uint32_t ge =
      tv->layout_data().glyph_for_byte_offset(begin + match.size());
  tv->set_selection(gb, ge);
  CHECK(tv->selected_text() == match);

  tv->set_plain_text("");
  tv->set_selection(0, 5);
  CHECK(is_selection(0, 0));
  CHECK(tv->selected_text().empty());
}

void test_text_view_highlights_draw() {
  const FontSpec mono{13, false, true};
  ThemeColors tc = classic_modern_theme();
  tc.text = colors::kBlack;
  tc.field_bg = colors::kWhite;
  tc.text_highlight = Color::rgba(10, 20, 30, 80);
  tc.text_highlight_current = Color::rgba(40, 50, 60, 112);
  tc.selection = Color::rgba(70, 80, 90, 60);
  Theme::Scope scope(tc);
  RootView root;
  root.set_size({400, 200});
  auto* tv = root.add_child(std::make_unique<TextView>());
  tv->set_bounds({0, 0, 400, 200});
  tv->set_base_style(mono, tc.text);
  tv->set_plain_text("alpha beta gamma");

  // Overlap and touching ranges merge; the current range wins and all
  // highlight fills are disjoint even with translucent colors.
  tv->set_highlights({{0, 5}, {3, 8}, {6, 10}}, 1);
  NullCanvas c;
  root.dispatch_paint(c);
  CHECK(fill_count(c, tc.text_highlight) == 2);
  CHECK(fill_count(c, tc.text_highlight_current) == 1);
  const auto normal = fill_rects(c, tc.text_highlight);
  const auto current = fill_rects(c, tc.text_highlight_current);
  auto all = normal;
  all.insert(all.end(), current.begin(), current.end());
  CHECK(!rects_have_overlap(all));
  if (normal.size() == 2 && current.size() == 1) {
    CHECK(std::fabs(normal[0].x - 0.0f) < 0.05f);
    CHECK(std::fabs(normal[0].w - measure_ui_text("alp", mono)) < 0.05f);
    CHECK(std::fabs(current[0].x - measure_ui_text("alp", mono)) < 0.05f);
    CHECK(std::fabs(current[0].w - measure_ui_text("ha be", mono)) < 0.05f);
    CHECK(std::fabs(normal[1].x - measure_ui_text("alpha be", mono)) <
          0.05f);
    CHECK(std::fabs(normal[1].w - measure_ui_text("ta", mono)) < 0.05f);
  }

  // Touching normal ranges become one fill.
  tv->set_plain_text("hello");
  tv->set_highlights({{0, 2}, {2, 4}, {1, 5}});
  NullCanvas touching;
  tv->paint_tree(touching);
  CHECK(fill_count(touching, tc.text_highlight) == 1);
  const auto touch_rects = fill_rects(touching, tc.text_highlight);
  CHECK(touch_rects.size() == 1);
  if (!touch_rects.empty()) {
    CHECK(std::fabs(touch_rects[0].w - measure_ui_text("hello", mono)) <
          0.05f);
  }

  // Empty, inverted and out-of-bounds ranges.
  tv->set_plain_text("hello");
  tv->set_highlights({{5, 5}, {7, 999}});
  NullCanvas empty_canvas;
  tv->paint_tree(empty_canvas);
  CHECK(fill_count(empty_canvas, tc.text_highlight) == 0);

  tv->set_highlights({{3, 1}});
  NullCanvas inverted;
  tv->paint_tree(inverted);
  const auto inv_rects = fill_rects(inverted, tc.text_highlight);
  CHECK(inv_rects.size() == 1);
  if (!inv_rects.empty()) {
    CHECK(std::fabs(inv_rects[0].x - measure_ui_text("h", mono)) < 0.05f);
    CHECK(std::fabs(inv_rects[0].w - measure_ui_text("el", mono)) < 0.05f);
  }

  tv->set_highlights({{999, 2}});
  NullCanvas clamped;
  tv->paint_tree(clamped);
  const auto clamp_rects = fill_rects(clamped, tc.text_highlight);
  CHECK(clamp_rects.size() == 1);
  if (!clamp_rects.empty()) {
    CHECK(std::fabs(clamp_rects[0].x - measure_ui_text("he", mono)) < 0.05f);
    CHECK(std::fabs(clamp_rects[0].w - measure_ui_text("llo", mono)) <
          0.05f);
  }

  // Highlights draw before selection and before text, without focus.
  tv->set_plain_text("hello");
  tv->set_highlights({{0, 5}});
  tv->set_selection(2, 5);
  root.set_focus(nullptr);
  SequenceCanvas seq;
  tv->paint_tree(seq);
  bool seen_highlight = false, seen_selection = false, seen_text = false;
  bool bad_order = false;
  for (const auto& entry : seq.entries) {
    if (entry.text) {
      seen_text = true;
      if (!seen_highlight || !seen_selection) bad_order = true;
    } else if (entry.color == tc.text_highlight) {
      if (seen_selection || seen_text) bad_order = true;
      seen_highlight = true;
    } else if (entry.color == tc.selection) {
      if (!seen_highlight || seen_text) bad_order = true;
      seen_selection = true;
    }
  }
  CHECK(seen_highlight && seen_selection && seen_text && !bad_order);

  // Non-selectable views still show highlights.
  tv->set_selectable(false);
  NullCanvas nonselectable;
  tv->paint_tree(nonselectable);
  CHECK(fill_count(nonselectable, tc.text_highlight) == 1);

  // Setting the same list and current again does not repaint.
  tv->set_plain_text("alpha beta");
  root.take_damage();
  tv->set_highlights({{0, 5}, {6, 10}}, 1);
  root.take_damage();
  const std::vector<TextView::Range> same{{0, 5}, {6, 10}};
  tv->set_highlights(same, 1);
  Damage d = root.take_damage();
  CHECK(!d.full && d.rects.empty());
  tv->set_highlights({{6, 10}, {0, 5}}, 0);
  d = root.take_damage();
  CHECK(!d.full && d.rects.empty());
  tv->set_highlights(same, 0);
  d = root.take_damage();
  CHECK(d.full || !d.rects.empty());
  tv->set_highlights(same, 0);
  root.take_damage();
  tv->clear_highlights();
  d = root.take_damage();
  CHECK(d.full || !d.rects.empty());
  tv->clear_highlights();
  d = root.take_damage();
  CHECK(!d.full && d.rects.empty());
}

void test_text_view_highlights_shape_and_style() {
  const FontSpec mono{13, false, true};
  ThemeColors tc = classic_modern_theme();
  tc.text = colors::kBlack;
  tc.field_bg = colors::kWhite;
  const Color shared = Color::rgba(5, 6, 7, 100);
  tc.text_highlight = shared;
  tc.selection = shared;
  tc.text_highlight_current = Color::rgba(20, 30, 40, 120);
  Theme::Scope scope(tc);
  RootView root;
  root.set_size({300, 300});
  auto* tv = root.add_child(std::make_unique<TextView>());
  tv->set_base_style(mono, tc.text);
  const float wrap_w = measure_ui_text("one two ", mono) + 1.0f;
  tv->set_bounds({0, 0, wrap_w, 300});
  tv->set_plain_text("one two three\n\nfour five six");
  tv->layout();
  const uint32_t glyphs = tv->layout_data().glyph_count();
  CHECK(tv->layout_data().lines().size() > 2);

  tv->set_highlights({{0, glyphs}});
  NullCanvas hc;
  tv->paint_tree(hc);
  const auto hr = fill_rects(hc, shared);
  CHECK(hr.size() > 1);
  tv->clear_highlights();
  tv->set_selection(0, glyphs);
  NullCanvas sc;
  tv->paint_tree(sc);
  const auto sr = fill_rects(sc, shared);
  CHECK(hr.size() == sr.size());
  if (hr.size() == sr.size()) {
    for (size_t i = 0; i < hr.size(); ++i) {
      CHECK(std::fabs(hr[i].x - sr[i].x) < 0.001f);
      CHECK(std::fabs(hr[i].y - sr[i].y) < 0.001f);
      CHECK(std::fabs(hr[i].w - sr[i].w) < 0.001f);
      CHECK(std::fabs(hr[i].h - sr[i].h) < 0.001f);
    }
  }

  // Base style, width and theme changes keep the highlights.
  tv->clear_selection();
  tv->set_highlights({{0, 3}});
  const FontSpec big{20, false, true};
  tv->set_base_style(big, Color::rgb(0x12, 0x23, 0x34));
  tv->set_bounds({0, 0, 300, 300});
  NullCanvas bc;
  tv->paint_tree(bc);
  const auto br = fill_rects(bc, shared);
  CHECK(br.size() == 1);
  if (!br.empty()) CHECK(br[0].w > 0.0f);

  ThemeColors tc2 = tc;
  tc2.text_highlight = Color::rgba(90, 80, 70, 120);
  Theme::Scope theme_scope(tc2);
  NullCanvas theme_canvas;
  tv->paint_tree(theme_canvas);
  CHECK(fill_count(theme_canvas, tc2.text_highlight) == 1);

  // Replacing or restyling the text clears the highlights.
  tv->set_plain_text("changed");
  NullCanvas changed;
  tv->paint_tree(changed);
  CHECK(fill_count(changed, tc2.text_highlight) == 0);
  tv->set_highlights({{0, 2}});
  tv->set_runs({{"other", {big, tc.text, false, {}}}});
  NullCanvas runs;
  tv->paint_tree(runs);
  CHECK(fill_count(runs, tc2.text_highlight) == 0);
}

void test_text_view_highlights_visible_cost() {
  const FontSpec mono{13, false, true};
  ThemeColors tc = classic_modern_theme();
  tc.text = colors::kBlack;
  tc.field_bg = colors::kWhite;
  tc.text_highlight = Color::rgb(11, 22, 33);
  tc.text_highlight_current = Color::rgb(44, 55, 66);
  Theme::Scope scope(tc);
  RootView root;
  root.set_size({400, 120});
  auto* sv = root.add_child(std::make_unique<ScrollView>());
  sv->set_bounds({0, 0, 400, 120});
  auto* tv = static_cast<TextView*>(
      sv->set_contents(std::make_unique<TextView>()));
  tv->set_base_style(mono, tc.text);
  std::string text;
  for (int i = 0; i < 120; ++i)
    text += "line " + std::to_string(i) + " alpha beta\n";
  tv->set_plain_text(text);
  root.layout();
  const auto& lines = tv->layout_data().lines();
  CHECK(lines.size() >= 81);
  if (lines.size() < 81) return;

  // An offscreen highlight does not draw until scrolled into view.
  tv->set_highlights(
      {{lines[80].glyph_start, lines[80].glyph_start + 4}});
  NullCanvas off;
  tv->paint_tree(off);
  CHECK(fill_count(off, tc.text_highlight) == 0);
  const float lh = ui_line_height(mono);
  sv->set_scroll_offset(80.0f * lh);
  NullCanvas on;
  tv->paint_tree(on);
  CHECK(fill_count(on, tc.text_highlight) == 1);

  // Many ranges in a long text draw only what is visible.
  tv->set_plain_text(text);
  root.layout();
  const auto& all_lines = tv->layout_data().lines();
  std::vector<TextView::Range> many;
  for (const auto& line : all_lines) {
    for (uint32_t k = 0; k < 5; ++k) {
      const uint32_t start = line.glyph_start + k * 2;
      if (start + 1 <= line.glyph_start + line.glyph_count)
        many.push_back({start, start + 1});
    }
  }
  tv->set_highlights(many);
  sv->set_scroll_offset(80.0f * lh);
  NullCanvas many_canvas;
  tv->paint_tree(many_canvas);
  const int visible_fills = fill_count(many_canvas, tc.text_highlight);
  CHECK(visible_fills > 0 && visible_fills < 60);

  // A range covering the whole text also draws only visible lines.
  tv->set_highlights({{0, tv->layout_data().glyph_count()}});
  NullCanvas whole_canvas;
  tv->paint_tree(whole_canvas);
  const int whole_fills = fill_count(whole_canvas, tc.text_highlight);
  CHECK(whole_fills > 0 && whole_fills < 20);
}

void test_text_view_highlight_work_cost() {
  CountingTextMeasurer measurer;
  ScopedTextMeasurer scoped(&measurer);
  const FontSpec mono{13, false, true};
  ThemeColors tc = classic_modern_theme();
  tc.text_highlight = Color::rgb(11, 22, 33);
  Theme::Scope theme(tc);
  RootView root;
  root.set_size({300, 100});
  auto* sv = root.add_child(std::make_unique<ScrollView>());
  sv->set_bounds({0, 0, 300, 100});
  auto* tv = static_cast<TextView*>(
      sv->set_contents(std::make_unique<TextView>()));
  tv->set_base_style(mono, colors::kBlack);
  std::string text;
  for (int i = 0; i < 4000; ++i) text += "abcde";
  tv->set_plain_text(text);
  root.layout();
  std::vector<TextView::Range> ranges;
  ranges.reserve(4000);
  for (int i = 0; i < 4000; ++i)
    ranges.push_back({static_cast<uint32_t>(i * 5),
                      static_cast<uint32_t>(i * 5 + 2)});
  tv->set_highlights(ranges);
  const float lh = ui_line_height(mono);
  sv->set_scroll_offset(200.0f * lh);
  tv->reset_highlight_counters();
  measurer.reset();
  NullCanvas canvas;
  tv->paint_tree(canvas);
  CHECK(fill_count(canvas, tc.text_highlight) > 0);
  CHECK(tv->highlight_range_visits() > 0);
  CHECK(tv->highlight_range_visits() < 200);
  CHECK(tv->highlight_cluster_measures() > 0);
  CHECK(tv->highlight_cluster_measures() < 1000);
  CHECK(measurer.calls == tv->highlight_cluster_measures());
}

void test_highlight_measure_work_one_line() {
  CountingTextMeasurer measurer;
  ScopedTextMeasurer scoped(&measurer);
  const FontSpec mono{13, false, true};
  ThemeColors tc = classic_modern_theme();
  tc.text = colors::kBlack;
  tc.field_bg = colors::kWhite;
  tc.text_highlight = Color::rgb(11, 22, 33);
  tc.text_highlight_current = Color::rgb(44, 55, 66);
  Theme::Scope theme(tc);

  RootView root;
  root.set_size({1000, 200});
  auto* tv = root.add_child(std::make_unique<TextView>());
  tv->set_bounds({0, 0, 1000, 200});
  tv->set_base_style(mono, tc.text);
  tv->set_plain_text(std::string(100, 'x'));
  tv->preferred_height_for_width(1000);
  tv->set_highlights({{0, 100}});
  tv->reset_highlight_counters();
  measurer.reset();
  NullCanvas full_text;
  tv->paint_tree(full_text);
  const size_t text_calls = measurer.calls;
  const size_t text_bytes = measurer.bytes;
  CHECK(text_calls == 100);
  CHECK(text_bytes == 100);
  CHECK(tv->highlight_cluster_measures() == text_calls);

  std::vector<TextView::Range> many_text;
  for (int i = 0; i < 49; ++i)
    many_text.push_back({static_cast<uint32_t>(i * 2),
                         static_cast<uint32_t>(i * 2 + 1)});
  many_text.push_back({98, 100});
  tv->set_highlights(many_text, 0);
  tv->reset_highlight_counters();
  measurer.reset();
  NullCanvas many_text_canvas;
  tv->paint_tree(many_text_canvas);
  CHECK(measurer.calls == text_calls);
  CHECK(measurer.bytes == text_bytes);
  CHECK(tv->highlight_cluster_measures() == text_calls);
  CHECK(fill_count(many_text_canvas, tc.text_highlight) == 49);
  CHECK(fill_count(many_text_canvas, tc.text_highlight_current) == 1);

  TextAreaFixture f;
  TextArea& area = *f.area;
  area.set_base_style(mono);
  area.set_bounds({0, 0, 1000, 200});
  area.set_text(std::string(100, 'x'));
  area.set_highlights({{0, 100}});
  area.reset_highlight_counters();
  measurer.reset();
  NullCanvas full_area;
  area.paint_tree(full_area);
  const size_t area_calls = measurer.calls;
  const size_t area_bytes = measurer.bytes;
  CHECK(area_calls == 100);
  CHECK(area_bytes == 100);
  CHECK(area.highlight_cluster_measures() == area_calls);

  std::vector<TextArea::Range> many_area;
  for (int i = 0; i < 49; ++i)
    many_area.push_back({static_cast<size_t>(i * 2),
                         static_cast<size_t>(i * 2 + 1)});
  many_area.push_back({98, 100});
  area.set_highlights(many_area, 0);
  area.reset_highlight_counters();
  measurer.reset();
  NullCanvas many_area_canvas;
  area.paint_tree(many_area_canvas);
  CHECK(measurer.calls == area_calls);
  CHECK(measurer.bytes == area_bytes);
  CHECK(area.highlight_cluster_measures() == area_calls);
  CHECK(fill_count(many_area_canvas, tc.text_highlight) == 49);
  CHECK(fill_count(many_area_canvas, tc.text_highlight_current) == 1);
}

void test_text_view_preferred_height() {
  TextView tv;
  const FontSpec mono{13, false, true};
  tv.set_base_style(mono, colors::kBlack);
  tv.set_plain_text(std::string(100, 'x'));
  const float w0 = measure_ui_text("x", mono);
  const float one = tv.preferred_height_for_width(10000);
  CHECK(one == ui_line_height(mono));
  const float wrapped = tv.preferred_height_for_width(w0 * 10 + 1);
  // Height accumulates per line; allow sub-pixel float slack.
  CHECK(wrapped > one * 10 - 0.5f && wrapped < one * 10 + 0.5f);
}

// --- CodeView ---------------------------------------------------------------

void test_code_view() {
  RootView root;
  root.set_size({420, 260});
  auto* cv = root.add_child(std::make_unique<CodeView>());
  cv->set_bounds({0, 0, 420, 260});
  const FontSpec mono{13, false, true};
  cv->set_base_style(mono, colors::kBlack);
  cv->set_plain_text("{\n  \"a\": 1,\n  \"b\": true\n}");
  cv->set_line_numbers(true);
  FakeClipboard clip;
  cv->set_clipboard(&clip);

  CHECK(cv->line_numbers());
  CHECK(cv->preferred_height_for_width(420) > 2.0f * ui_line_height(mono));
  CHECK(cv->a11y_name() == "{\n  \"a\": 1,\n  \"b\": true\n}");

  // Line numbers are painted in the gutter; the text fragments are painted
  // inside the padded content area. The gutter also paints a separator.
  NullCanvas canvas;
  root.dispatch_paint(canvas);
  CHECK(canvas.vertical_strokes >= 1);
  bool saw_line_number = false;
  bool saw_json_text = false;
  for (const std::string& t : canvas.texts) {
    if (t == "4") saw_line_number = true;
    if (t.find("\"a\"") != std::string::npos) saw_json_text = true;
  }
  CHECK(saw_line_number);
  CHECK(saw_json_text);

  // Selection copies only the selected glyph range (gutter excluded).
  // Content starts at code_x = padding(12) + gutter(34 for 1 digit);
  // y at the first line.
  const float w0 = measure_ui_text("x", mono);
  const float code_x = 12.0f + measure_ui_text("0", FontSpec{12, false, true}) +
                       10.0f + 12.0f;
  const float first_y = 12.0f + ui_line_height(mono) * 0.4f;
  root.dispatch_mouse(mouse(MouseKind::Down, code_x + 0.1f, first_y,
                            MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Move, code_x + w0 * 6 + 0.1f, first_y));
  root.dispatch_mouse(
      mouse(MouseKind::Up, code_x + w0 * 6 + 0.1f, first_y,
            MouseButton::Left));
  const auto dragged_sel = cv->selection();
  CHECK(dragged_sel.first == 0 && dragged_sel.second > 0);
  const std::string dragged = cv->selected_text();
  CHECK(!dragged.empty());
  root.dispatch_key(key_down('C', true, false, true));
  CHECK(clip.data == dragged);

  // Ctrl+A selects all text; clicking clears selection.
  root.dispatch_key(key_down('A', true, false, true));
  CHECK(cv->selected_text() == "{\n  \"a\": 1,\n  \"b\": true\n}");
  root.dispatch_mouse(
      mouse(MouseKind::Down, 2, 2, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 2, 2, MouseButton::Left));
  CHECK(cv->selection().first == 0 && cv->selection().second == 0);

  // Disabling line numbers removes the gutter stroke and narrows the left
  // inset while keeping the code height.
  const float with_gutter = cv->preferred_height_for_width(420);
  cv->set_line_numbers(false);
  NullCanvas canvas2;
  root.dispatch_paint(canvas2);
  CHECK(canvas2.vertical_strokes == 0);
  CHECK(std::abs(cv->preferred_height_for_width(420) - with_gutter) < 0.5f);

  // Wrapped logical lines keep a single logical line number.
  cv->set_line_numbers(true);
  cv->set_plain_text("aaaa bbbb cccc dddd eeee ffff");
  const float wrap_w = 220.0f;
  const float wrap_h = cv->preferred_height_for_width(wrap_w);
  CHECK(wrap_h > ui_line_height(mono) * 2.0f);
  cv->set_bounds({0, 0, wrap_w, wrap_h});
  NullCanvas canvas3;
  root.dispatch_paint(canvas3);
  int one_count = 0;
  for (const std::string& t : canvas3.texts)
    if (t == "1") ++one_count;
  CHECK(one_count == 1);
}

bool has_color(const std::vector<Color>& colors, Color color) {
  return std::find(colors.begin(), colors.end(), color) != colors.end();
}

bool same_theme(const ThemeColors& a, const ThemeColors& b) {
  return a.chrome == b.chrome && a.panel == b.panel &&
         a.field_bg == b.field_bg && a.text == b.text &&
         a.text_disabled == b.text_disabled &&
         a.selection == b.selection && a.button == b.button &&
         a.bevel_light == b.bevel_light && a.bevel_shadow == b.bevel_shadow &&
         a.control_border == b.control_border && a.danger == b.danger;
}

void test_theme_scope() {
  Theme::clear_override();
  const ThemeColors native = Theme::colors();
  ThemeColors first = classic_modern_theme();
  first.chrome = Color::rgb(1, 2, 3);
  first.panel = Color::rgb(4, 5, 6);
  first.selection = Color::rgba(7, 8, 9, 40);
  first.danger = Color::rgb(10, 11, 12);
  ThemeColors second = classic_modern_theme();
  second.chrome = Color::rgb(21, 22, 23);
  second.panel = Color::rgb(24, 25, 26);
  second.selection = Color::rgba(27, 28, 29, 50);
  second.danger = Color::rgb(30, 31, 32);

  {
    Theme::Scope outer(first);
    CHECK(same_theme(Theme::colors(), first));
    {
      Theme::Scope inner(second);
      CHECK(same_theme(Theme::colors(), second));
    }
    CHECK(same_theme(Theme::colors(), first));
    auto early_return = [&]() {
      Theme::Scope scope(second);
      return;
    };
    early_return();
    CHECK(same_theme(Theme::colors(), first));
    bool caught = false;
    try {
      Theme::Scope scope(second);
      throw 7;
    } catch (int value) {
      caught = value == 7;
    }
    CHECK(caught);
    CHECK(same_theme(Theme::colors(), first));
  }
  CHECK(same_theme(Theme::colors(), native));

  Theme::set_override(first);
  {
    Theme::Scope scope(second);
    CHECK(same_theme(Theme::colors(), second));
  }
  CHECK(same_theme(Theme::colors(), first));
  Theme::clear_override();
  CHECK(same_theme(Theme::colors(), native));
}

void test_text_highlight_theme_contrast() {
  Theme::clear_override();
  const ThemeColors classic = classic_modern_theme();
  CHECK(classic.text_highlight.a > 0 && classic.text_highlight.a < 255);
  CHECK(classic.text_highlight_current.a > 0 &&
        classic.text_highlight_current.a < 255);
  CHECK(classic.text_highlight != classic.text_highlight_current);

  const auto check = [](const ThemeColors& tc) {
    const Color normal_bg = composite_over(tc.text_highlight, tc.field_bg);
    const Color current_bg =
        composite_over(tc.text_highlight_current, tc.field_bg);
    CHECK(contrast_ratio(tc.text, normal_bg) >= 4.5);
    CHECK(contrast_ratio(tc.text, current_bg) >= 4.5);
  };
  check(classic);
  ThemeColors light = classic;
  light.field_bg = colors::kWhite;
  light.text = colors::kBlack;
  check(light);
  ThemeColors dark = classic;
  dark.field_bg = Color::rgb(0x1e, 0x1e, 0x1e);
  dark.text = colors::kWhite;
  check(dark);
  ThemeColors dark_gray = classic;
  dark_gray.field_bg = Color::rgb(0x44, 0x44, 0x44);
  dark_gray.text = colors::kWhite;
  check(dark_gray);
  check(Theme::colors());
}

void test_code_view_widget_colors() {
  Theme::set_override(classic_modern_theme());
  const ThemeColors tc = Theme::colors();
  RootView root;
  root.set_size({400, 140});
  auto* dark = root.add_child(std::make_unique<CodeView>());
  dark->set_bounds({0, 0, 180, 120});
  auto* light = root.add_child(std::make_unique<CodeView>());
  light->set_bounds({200, 0, 180, 120});
  const FontSpec mono{13, false, true};
  dark->set_base_style(mono, colors::kWhite);
  dark->set_plain_text("alpha\nbeta");
  dark->select_all();
  light->set_base_style(mono, colors::kBlack);
  light->set_plain_text("alpha\nbeta");
  light->select_all();

  const Color surface = Color::rgb(8, 10, 14);
  const Color selection = Color::rgb(120, 40, 180);
  const Color gutter = Color::rgb(18, 28, 38);
  const Color gutter_text = Color::rgb(140, 190, 240);
  const Color gutter_sep = Color::rgb(70, 80, 90);
  dark->set_background(surface);
  dark->set_selection_color(selection);
  dark->set_gutter_color(gutter);
  dark->set_gutter_text_color(gutter_text);
  dark->set_gutter_separator_color(gutter_sep);

  NullCanvas dark_canvas;
  dark->paint_tree(dark_canvas);
  CHECK(has_color(dark_canvas.fill_colors, surface));
  CHECK(has_color(dark_canvas.fill_colors, selection));
  CHECK(has_color(dark_canvas.fill_colors, gutter));
  CHECK(has_color(dark_canvas.text_colors, gutter_text));
  CHECK(has_color(dark_canvas.line_colors, gutter_sep));
  CHECK(!has_color(dark_canvas.fill_colors, tc.selection));
  CHECK(!has_color(dark_canvas.text_colors, tc.text_disabled));
  CHECK(has_color(dark_canvas.text_colors, colors::kWhite));

  NullCanvas light_canvas;
  light->paint_tree(light_canvas);
  CHECK(has_color(light_canvas.fill_colors, tc.field_bg));
  CHECK(has_color(light_canvas.fill_colors,
                  mix(tc.field_bg, tc.panel, 0.55f)));
  CHECK(has_color(light_canvas.fill_colors, tc.selection));
  CHECK(has_color(light_canvas.text_colors, tc.text_disabled));
  CHECK(has_color(light_canvas.line_colors, tc.bevel_shadow));
  CHECK(!has_color(light_canvas.fill_colors, surface));
  CHECK(!has_color(light_canvas.fill_colors, selection));
  CHECK(same_theme(Theme::colors(), tc));
  Theme::clear_override();
}

void test_scroll_view_scrollbar_colors() {
  Theme::set_override(classic_modern_theme());
  const ThemeColors tc = Theme::colors();
  RootView root;
  root.set_size({300, 120});
  auto* custom = root.add_child(std::make_unique<ScrollView>());
  custom->set_bounds({0, 0, 150, 120});
  custom->set_contents(std::make_unique<TallView>(600));
  auto* plain = root.add_child(std::make_unique<ScrollView>());
  plain->set_bounds({160, 0, 140, 120});
  plain->set_contents(std::make_unique<TallView>(600));

  const Color background = Color::rgb(8, 10, 12);
  const Color track = Color::rgb(22, 28, 34);
  const Color track_edge = Color::rgb(45, 52, 60);
  const Color thumb = Color::rgb(110, 150, 190);
  custom->set_background(background);
  custom->set_scrollbar_track_color(track);
  custom->set_scrollbar_track_edge_color(track_edge);
  custom->set_scrollbar_thumb_color(thumb);

  NullCanvas custom_canvas;
  custom->paint_tree(custom_canvas);
  CHECK(has_color(custom_canvas.fill_colors, background));
  CHECK(has_color(custom_canvas.fill_colors, track));
  CHECK(has_color(custom_canvas.line_colors, track_edge));
  CHECK(has_color(custom_canvas.rounded_colors, thumb));
  CHECK(!custom_canvas.gradient_colors.empty());
  bool custom_thumb_face = false;
  for (const auto& [top, bottom] : custom_canvas.gradient_colors)
    if (bottom == thumb) custom_thumb_face = true;
  CHECK(custom_thumb_face);
  CHECK(!has_color(custom_canvas.fill_colors,
                   mix(tc.chrome, tc.panel, 0.35f)));
  CHECK(!has_color(custom_canvas.rounded_colors, tc.control_border));

  NullCanvas plain_canvas;
  plain->paint_tree(plain_canvas);
  CHECK(has_color(plain_canvas.fill_colors, tc.panel));
  CHECK(has_color(plain_canvas.fill_colors,
                  mix(tc.chrome, tc.panel, 0.35f)));
  CHECK(has_color(plain_canvas.line_colors, tc.bevel_shadow));
  CHECK(has_color(plain_canvas.rounded_colors, tc.control_border));
  bool default_thumb_face = false;
  for (const auto& [top, bottom] : plain_canvas.gradient_colors)
    if (top == mix(tc.button, tc.bevel_light, 0.55f) &&
        bottom == tc.button)
      default_thumb_face = true;
  CHECK(default_thumb_face);
  CHECK(!has_color(plain_canvas.fill_colors, background));
  CHECK(!has_color(plain_canvas.fill_colors, track));

  const Color track2 = Color::rgb(30, 35, 40);
  const Color thumb2 = Color::rgb(160, 170, 180);
  custom->set_scrollbar_colors(track2, thumb2);
  NullCanvas pair_canvas;
  custom->paint_tree(pair_canvas);
  CHECK(has_color(pair_canvas.fill_colors, track2));
  CHECK(has_color(pair_canvas.rounded_colors, thumb2));
  CHECK(same_theme(Theme::colors(), tc));
  Theme::clear_override();
}

void test_list_view_background() {
  Theme::set_override(classic_modern_theme());
  const ThemeColors tc = Theme::colors();
  RootView root;
  root.set_size({240, 100});
  auto* custom = root.add_child(std::make_unique<ListView>());
  custom->set_bounds({0, 0, 100, 80});
  auto* plain = root.add_child(std::make_unique<ListView>());
  plain->set_bounds({120, 0, 100, 80});

  const Color background = Color::rgb(8, 10, 12);
  custom->set_background(background);

  NullCanvas custom_canvas;
  custom->paint_tree(custom_canvas);
  CHECK(has_color(custom_canvas.fill_colors, background));
  CHECK(!has_color(custom_canvas.fill_colors, tc.chrome));

  NullCanvas plain_canvas;
  plain->paint_tree(plain_canvas);
  CHECK(has_color(plain_canvas.fill_colors, tc.chrome));
  CHECK(!has_color(plain_canvas.fill_colors, background));
  CHECK(same_theme(Theme::colors(), tc));
  Theme::clear_override();
}

// --- M8.4: ImageView ---------------------------------------------------------

// 2x2 opaque red PNG, zlib-generated (73 bytes).
static const unsigned char kTinyPng[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D,
    0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02,
    0x08, 0x02, 0x00, 0x00, 0x00, 0xFD, 0xD4, 0x9A, 0x73, 0x00, 0x00, 0x00,
    0x10, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0xF8, 0xCF, 0xC0, 0x00,
    0x44, 0x0C, 0x10, 0x0A, 0x00, 0x1F, 0xEE, 0x03, 0xFD, 0x8B, 0x5F, 0x14,
    0xD4, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60,
    0x82};



void test_damage_accumulate() {
  RootView root;
  root.set_size({400, 300});
  auto* a = root.add_child(std::make_unique<View>());
  a->set_bounds({10, 10, 100, 50});
  auto* b = root.add_child(std::make_unique<View>());
  b->set_bounds({200, 100, 50, 50});

  // Initial state is full damage (first paint covers everything).
  Damage d = root.take_damage();
  CHECK(d.full);
  d = root.take_damage();
  CHECK(!d.full && d.rects.empty());

  // View::invalidate reports the view bounds in root coordinates.
  a->invalidate();
  d = root.take_damage();
  CHECK(!d.full && d.rects.size() == 1);
  CHECK(d.rects[0].x == 10 && d.rects[0].y == 10 && d.rects[0].w == 100 &&
        d.rects[0].h == 50);

  // Disjoint invalidates accumulate.
  a->invalidate();
  b->invalidate();
  d = root.take_damage();
  CHECK(d.rects.size() == 2);

  // Overlapping invalidates merge into their union.
  root.invalidate_rect({50, 20, 40, 20});   // inside a
  root.invalidate_rect({80, 30, 60, 40});   // overlaps the first
  d = root.take_damage();
  CHECK(d.rects.size() == 1);
  CHECK(d.rects[0].x == 50 && d.rects[0].y == 20 &&
        d.rects[0].right() == 140 && d.rects[0].bottom() == 70);

  // Damage is clamped to the client area.
  root.invalidate_rect({-50, -50, 100, 100});
  d = root.take_damage();
  CHECK(d.rects.size() == 1 && d.rects[0].x == 0 && d.rects[0].y == 0 &&
        d.rects[0].w == 50 && d.rects[0].h == 50);

  // Past 16 disjoint rects the set collapses into its bounding union.
  for (int i = 0; i < 17; ++i)
    root.invalidate_rect({10.0f * i, 200, 5, 5});
  d = root.take_damage();
  CHECK(d.rects.size() == 1);
  CHECK(d.rects[0].x == 0 && d.rects[0].right() == 165);

  // RootView::invalidate marks full damage.
  root.invalidate();
  d = root.take_damage();
  CHECK(d.full && d.rects.empty());

  // Inserting an already-sized view damages its area, and removing a view
  // damages the vacated area so overlays/dialogs do not leave stale pixels.
  auto sized = std::make_unique<View>();
  sized->set_bounds({300, 200, 40, 30});  // detached: no damage yet
  d = root.take_damage();
  CHECK(!d.full && d.rects.empty());
  View* added = root.add_child(std::move(sized));
  d = root.take_damage();
  CHECK(!d.full && d.rects.size() == 1 && d.rects[0].x == 300 &&
        d.rects[0].y == 200 && d.rects[0].w == 40 && d.rects[0].h == 30);
  root.remove_child(added);
  d = root.take_damage();
  CHECK(!d.full && d.rects.size() == 1 && d.rects[0].x == 300 &&
        d.rects[0].y == 200 && d.rects[0].w == 40 && d.rects[0].h == 30);
}

void test_damage_paint_clips() {
  RootView root;
  root.set_size({400, 300});
  auto* probe = root.add_child(std::make_unique<ProbeView>());
  probe->set_bounds({10, 10, 100, 50});

  NullCanvas canvas;

  // Full damage (initial): one unclipped pass, each view clips itself.
  root.dispatch_paint(canvas);
  CHECK(probe->paints == 1);
  const int full_clips = canvas.clips;
  CHECK(full_clips == 2);  // root + probe
  CHECK(canvas.saves == canvas.restores && canvas.clips == canvas.unclips);

  // One damaged rect: the pass is wrapped in one extra damage clip.
  probe->invalidate();
  root.dispatch_paint(canvas);
  CHECK(probe->paints == 2);
  CHECK(canvas.clips - full_clips == full_clips + 1);
  CHECK(canvas.saves == canvas.restores && canvas.clips == canvas.unclips);

  // No damage accumulated (e.g. OS expose): full repaint again.
  root.dispatch_paint(canvas);
  CHECK(canvas.clips == 3 * full_clips + 1);
  CHECK(probe->paints == 3);
  CHECK(canvas.saves == canvas.restores && canvas.clips == canvas.unclips);
}


class ClickProbe final : public View {
 public:
  int downs = 0;
  bool on_mouse(const MouseEvent& e) override {
    if (e.kind == MouseKind::Down) ++downs;
    return true;
  }
};

std::vector<MenuItem> sample_menu_items() {
  MenuItem open;
  open.id = 1;
  open.label = "Open";
  open.shortcut = "Ctrl+O";
  MenuItem disabled;
  disabled.id = 2;
  disabled.label = "Nope";
  disabled.enabled = false;
  MenuItem recent;
  recent.id = 0;
  recent.label = "Recent";
  MenuItem a;
  a.id = 10;
  a.label = "Alpha";
  MenuItem b;
  b.id = 11;
  b.label = "Beta";
  recent.submenu = {a, b};
  MenuItem quit;
  quit.id = 3;
  quit.label = "Quit";
  quit.shortcut = "Ctrl+Q";
  return {open, disabled, MenuItem::make_separator(), recent, quit};
}

MenuBarView* add_sample_bar(RootView& root, int* dispatched) {
  auto* bar = root.add_child(std::make_unique<MenuBarView>());
  bar->set_bounds({0, 0, 400, MenuBarView::kHeight});
  Menu file;
  file.title = "File";
  for (const MenuItem& item : sample_menu_items()) file.add(item);
  Menu edit;
  edit.title = "Edit";
  MenuItem cut;
  cut.id = 20;
  cut.label = "Cut";
  edit.add(cut);
  bar->set_menus(
      {file, edit},
      [dispatched](int id) { *dispatched = id; });
  return bar;
}

MenuLayer* open_bar_menu(RootView& root, MenuBarView* bar, int title) {
  Rect tr = bar->title_rect(title);
  root.dispatch_mouse(
      mouse(MouseKind::Down, tr.x + 2, tr.y + 2, MouseButton::Left));
  root.dispatch_mouse(
      mouse(MouseKind::Up, tr.x + 2, tr.y + 2, MouseButton::Left));
  if (root.children().empty()) return nullptr;
  return dynamic_cast<MenuLayer*>(root.children().back().get());
}

void test_menu_bar_open_dismiss() {
  RootView root;
  root.set_size({400, 300});
  int dispatched = 0;
  MenuBarView* bar = add_sample_bar(root, &dispatched);
  auto* probe = root.add_child(std::make_unique<ClickProbe>());
  probe->set_bounds({280, 160, 100, 80});  // clear of the File dropdown

  CHECK(bar->title_at({10, 5}) == 0);  // first title after the pad
  CHECK(bar->title_at({390, 5}) == -1);

  MenuLayer* layer = open_bar_menu(root, bar, 0);
  CHECK(layer && bar->menu_open());
  CHECK(root.focused() == layer);  // grabs focus for Escape
  CHECK(layer->popup_count() == 1);
  const MenuPopupView* popup = layer->popups()[0];
  CHECK(popup->bounds().y >= MenuBarView::kHeight);  // below the bar

  // Outside click dismisses and is re-delivered to the view underneath.
  root.dispatch_mouse(mouse(MouseKind::Down, 300, 180, MouseButton::Left));
  CHECK(probe->downs == 1);
  CHECK(!bar->menu_open());
  CHECK(dynamic_cast<MenuLayer*>(root.children().back().get()) == nullptr);
  CHECK(dispatched == 0);
}

void test_menu_dispatch_and_escape() {
  RootView root;
  root.set_size({400, 300});
  int dispatched = 0;
  MenuBarView* bar = add_sample_bar(root, &dispatched);
  auto* field = root.add_child(std::make_unique<Button>("Focus me"));
  field->set_bounds({100, 100, 100, 30});
  root.set_focus(field);

  MenuLayer* layer = open_bar_menu(root, bar, 0);
  CHECK(layer && root.focused() == layer);
  root.dispatch_key({KeyKind::Down, 0, kKeyEscape});
  CHECK(!bar->menu_open());
  CHECK(root.focused() == field);  // focus restored
  CHECK(dispatched == 0);

  // Click the "Quit" row: handler fires, layer closes.
  layer = open_bar_menu(root, bar, 0);
  CHECK(layer);
  MenuPopupView* popup = layer->popups()[0];
  const int quit_row = 4;  // Open, Nope, sep, Recent, Quit
  Rect row = popup->row_rect(quit_row);
  CHECK(!row.is_empty());
  const Point at{popup->bounds().x + 10,
                 popup->bounds().y + row.y + row.h / 2};
  root.dispatch_mouse(mouse(MouseKind::Down, at.x, at.y, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, at.x, at.y, MouseButton::Left));
  CHECK(dispatched == 3);
  CHECK(!bar->menu_open());

  // Disabled rows never dispatch.
  layer = open_bar_menu(root, bar, 0);
  CHECK(layer);
  popup = layer->popups()[0];
  row = popup->row_rect(1);  // "Nope", disabled
  const Point nope{popup->bounds().x + 10,
                   popup->bounds().y + row.y + row.h / 2};
  dispatched = 0;
  root.dispatch_mouse(
      mouse(MouseKind::Down, nope.x, nope.y, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, nope.x, nope.y,
                            MouseButton::Left));
  CHECK(dispatched == 0);
  CHECK(bar->menu_open());  // menu stays open on disabled rows
}

void test_menu_submenu_cascade() {
  RootView root;
  root.set_size({400, 300});
  int dispatched = 0;
  MenuBarView* bar = add_sample_bar(root, &dispatched);

  MenuLayer* layer = open_bar_menu(root, bar, 0);
  CHECK(layer && layer->popup_count() == 1);
  MenuPopupView* popup = layer->popups()[0];

  // Hovering "Recent" opens its submenu to the right.
  Rect row = popup->row_rect(3);
  const Point over{popup->bounds().x + 10,
                   popup->bounds().y + row.y + row.h / 2};
  root.dispatch_mouse(mouse(MouseKind::Move, over.x, over.y));
  CHECK(layer->popup_count() == 2);
  MenuPopupView* sub = layer->popups()[1];
  CHECK(sub->bounds().x >= popup->bounds().right() - 2);

  // Moving back onto a leaf row closes the submenu.
  row = popup->row_rect(0);  // "Open"
  root.dispatch_mouse(mouse(MouseKind::Move, popup->bounds().x + 10,
                            popup->bounds().y + row.y + row.h / 2));
  CHECK(layer->popup_count() == 1);

  // Reopen and click "Beta" in the submenu.
  row = popup->row_rect(3);
  root.dispatch_mouse(mouse(MouseKind::Move, popup->bounds().x + 10,
                            popup->bounds().y + row.y + row.h / 2));
  CHECK(layer->popup_count() == 2);
  sub = layer->popups()[1];
  Rect beta = sub->row_rect(1);
  root.dispatch_mouse(mouse(MouseKind::Down, sub->bounds().x + 10,
                            sub->bounds().y + beta.y + beta.h / 2,
                            MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, sub->bounds().x + 10,
                            sub->bounds().y + beta.y + beta.h / 2,
                            MouseButton::Left));
  CHECK(dispatched == 11);
  CHECK(!bar->menu_open());
}

void test_context_menu_layer() {
  RootView root;
  root.set_size({400, 300});
  int dispatched = -1;
  // Widget::show_context_menu needs a window; drive the layer directly
  // with the same calls it makes.
  auto* layer = root.add_child(std::make_unique<MenuLayer>(
      [&dispatched](int id) { dispatched = id; }));
  layer->set_bounds({0, 0, 400, 300});
  Menu menu;
  MenuItem copy;
  copy.id = 42;
  copy.label = "Copy";
  menu.add(copy);
  layer->open(menu.items, {390, 290});  // corner: must clamp on-screen
  CHECK(layer->popup_count() == 1);
  MenuPopupView* popup = layer->popups()[0];
  CHECK(popup->bounds().right() <= 400 && popup->bounds().bottom() <= 300);
  Rect row = popup->row_rect(0);
  root.dispatch_mouse(mouse(MouseKind::Down, popup->bounds().x + 5,
                            popup->bounds().y + row.y + 2,
                            MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, popup->bounds().x + 5,
                            popup->bounds().y + row.y + 2,
                            MouseButton::Left));
  CHECK(dispatched == 42);
}

void test_menu_a11y() {
  auto find_node = [](const auto& self, const a11y::Node& node,
                      a11y::Role role,
                      std::string_view name) -> const a11y::Node* {
    if (node.role == role && node.name == name) return &node;
    for (const a11y::Node& child : node.children) {
      if (const a11y::Node* found = self(self, child, role, name))
        return found;
    }
    return nullptr;
  };
  auto count_role = [](const auto& self, const a11y::Node& node,
                       a11y::Role role) -> int {
    int count = node.role == role ? 1 : 0;
    for (const a11y::Node& child : node.children)
      count += self(self, child, role);
    return count;
  };

  RootView root;
  root.set_size({400, 300});
  int last_id = -1;
  int calls = 0;
  Menu file;
  file.title = "File";
  MenuItem open;
  open.id = 1;
  open.label = "Open";
  open.shortcut = "Ctrl+O";
  file.add(open);
  MenuItem nope;
  nope.id = 2;
  nope.label = "Nope";
  nope.enabled = false;
  file.add(nope);
  MenuItem wrap;
  wrap.id = 3;
  wrap.label = "Wrap";
  wrap.checked = true;
  file.add(wrap);
  file.add(MenuItem::make_separator());
  MenuItem recent;
  recent.label = "Recent";
  MenuItem alpha;
  alpha.id = 10;
  alpha.label = "Alpha";
  recent.submenu.push_back(alpha);
  file.add(recent);

  auto* bar = root.add_child(std::make_unique<MenuBarView>());
  bar->set_bounds({0, 0, 400, MenuBarView::kHeight});
  bar->set_menus({file}, [&](int id) {
    last_id = id;
    ++calls;
  });

  a11y::Node snap = a11y::snapshot(root);
  const a11y::Node* bar_node =
      find_node(find_node, snap, a11y::Role::MenuBar, "Menu bar");
  const a11y::Node* file_node =
      find_node(find_node, snap, a11y::Role::Menu, "File");
  CHECK(bar_node && file_node);
  CHECK(file_node && file_node->expandable && !file_node->expanded);
  CHECK(file_node && a11y::has_action(file_node->actions, a11y::Action::Press));
  CHECK(file_node &&
        a11y::has_action(file_node->actions, a11y::Action::Expand));
  CHECK(file_node &&
        a11y::has_action(file_node->actions, a11y::Action::Collapse));
  CHECK(find_node(find_node, snap, a11y::Role::MenuItem, "Open") == nullptr);

  CHECK(file_node &&
        a11y::perform(root, file_node->id, a11y::Action::Expand));
  CHECK(bar->menu_open());

  snap = a11y::snapshot(root);
  const a11y::Node* open_node =
      find_node(find_node, snap, a11y::Role::MenuItem, "Open");
  const a11y::Node* nope_node =
      find_node(find_node, snap, a11y::Role::MenuItem, "Nope");
  const a11y::Node* wrap_node =
      find_node(find_node, snap, a11y::Role::MenuItem, "Wrap");
  const a11y::Node* recent_node =
      find_node(find_node, snap, a11y::Role::MenuItem, "Recent");
  const a11y::Node* popup_node =
      find_node(find_node, snap, a11y::Role::Menu, "File");
  CHECK(open_node && nope_node && wrap_node && recent_node && popup_node);
  CHECK(open_node && open_node->enabled &&
        a11y::has_action(open_node->actions, a11y::Action::Press));
  CHECK(nope_node && !nope_node->enabled);
  CHECK(wrap_node && wrap_node->checked);
  CHECK(recent_node && recent_node->expandable && !recent_node->expanded);
  CHECK(recent_node &&
        a11y::has_action(recent_node->actions, a11y::Action::Expand));
  CHECK(recent_node &&
        a11y::has_action(recent_node->actions, a11y::Action::Collapse));
  CHECK(count_role(count_role, snap, a11y::Role::MenuItem) == 4);

  CHECK(nope_node &&
        !a11y::perform(root, nope_node->id, a11y::Action::Press));
  CHECK(calls == 0);
  CHECK(bar->menu_open());

  CHECK(recent_node &&
        a11y::perform(root, recent_node->id, a11y::Action::Expand));
  snap = a11y::snapshot(root);
  const a11y::Node* alpha_node =
      find_node(find_node, snap, a11y::Role::MenuItem, "Alpha");
  const a11y::Node* recent_open =
      find_node(find_node, snap, a11y::Role::MenuItem, "Recent");
  CHECK(alpha_node && recent_open && recent_open->expanded);
  CHECK(alpha_node &&
        a11y::perform(root, alpha_node->id, a11y::Action::Press));
  CHECK(calls == 1 && last_id == 10);
  CHECK(!bar->menu_open());

  // Reopen through the top-level Menu node and invoke a leaf item.
  snap = a11y::snapshot(root);
  file_node = find_node(find_node, snap, a11y::Role::Menu, "File");
  CHECK(file_node && a11y::perform(root, file_node->id, a11y::Action::Press));
  CHECK(bar->menu_open());
  snap = a11y::snapshot(root);
  open_node = find_node(find_node, snap, a11y::Role::MenuItem, "Open");
  CHECK(open_node &&
        a11y::perform(root, open_node->id, a11y::Action::Press));
  CHECK(calls == 2 && last_id == 1);
  CHECK(!bar->menu_open());

  // Collapse on the top-level menu closes it.
  snap = a11y::snapshot(root);
  file_node = find_node(find_node, snap, a11y::Role::Menu, "File");
  CHECK(file_node && a11y::perform(root, file_node->id, a11y::Action::Expand));
  snap = a11y::snapshot(root);
  file_node = find_node(find_node, snap, a11y::Role::Menu, "File");
  CHECK(file_node && file_node->expanded);
  CHECK(file_node &&
        a11y::perform(root, file_node->id, a11y::Action::Collapse));
  CHECK(!bar->menu_open());

  // Toggle on a checked item reaches the handler once with its id.
  snap = a11y::snapshot(root);
  file_node = find_node(find_node, snap, a11y::Role::Menu, "File");
  CHECK(file_node && a11y::perform(root, file_node->id, a11y::Action::Expand));
  snap = a11y::snapshot(root);
  wrap_node = find_node(find_node, snap, a11y::Role::MenuItem, "Wrap");
  CHECK(wrap_node &&
        a11y::has_action(wrap_node->actions, a11y::Action::Toggle));
  const int toggle_before = calls;
  last_id = -1;
  CHECK(wrap_node &&
        a11y::perform(root, wrap_node->id, a11y::Action::Toggle));
  CHECK(calls == toggle_before + 1 && last_id == 3);
  CHECK(!bar->menu_open());

  // A focus callback may delete the bar while switching menus.
  {
    RootView switch_root;
    switch_root.set_size({400, 300});
    auto* switch_bar =
        switch_root.add_child(std::make_unique<MenuBarView>());
    switch_bar->set_bounds({0, 0, 400, MenuBarView::kHeight});
    Menu first;
    first.title = "File";
    MenuItem open_first;
    open_first.id = 1;
    open_first.label = "Open";
    first.add(open_first);
    Menu second;
    second.title = "Edit";
    MenuItem open_second;
    open_second.id = 2;
    open_second.label = "Open";
    second.add(open_second);
    switch_bar->set_menus({first, second}, [](int) {});
    struct DeleteBarOnFocus final : public View {
      RootView* root = nullptr;
      MenuBarView* bar = nullptr;
      bool armed = false;
      int fired = 0;
      bool can_focus() const override { return true; }
      void on_focus() override {
        if (!armed || !root || !bar) return;
        armed = false;
        ++fired;
        root->remove_child(bar);
        bar = nullptr;
      }
    };
    auto* focus_view =
        switch_root.add_child(std::make_unique<DeleteBarOnFocus>());
    focus_view->root = &switch_root;
    focus_view->bar = switch_bar;
    focus_view->set_bounds({0, 40, 100, 30});
    switch_root.set_focus(focus_view);
    focus_view->armed = true;
    switch_bar->open_menu(0);
    a11y::Node switch_snap = a11y::snapshot(switch_root);
    const a11y::Node* edit_node =
        find_node(find_node, switch_snap, a11y::Role::Menu, "Edit");
    CHECK(edit_node &&
          a11y::perform(switch_root, edit_node->id,
                        a11y::Action::Expand));
    CHECK(focus_view->fired == 1);
    CHECK(switch_root.focused() == focus_view);
    a11y::Node after = a11y::snapshot(switch_root);
    CHECK(find_node(find_node, after, a11y::Role::MenuBar, "Menu bar") ==
          nullptr);
  }

  // Context menu popup on a MenuLayer exposes its items and dispatches ids.
  RootView context_root;
  context_root.set_size({400, 300});
  int context_id = -1;
  int context_calls = 0;
  Menu context_menu;
  context_menu.title = "Context";
  MenuItem copy;
  copy.id = 42;
  copy.label = "Copy";
  context_menu.add(copy);
  MenuItem disabled;
  disabled.id = 43;
  disabled.label = "Disabled";
  disabled.enabled = false;
  context_menu.add(disabled);
  context_menu.add(MenuItem::make_separator());
  MenuItem pin;
  pin.id = 44;
  pin.label = "Pin";
  pin.checked = true;
  context_menu.add(pin);

  auto* layer = context_root.add_child(std::make_unique<MenuLayer>(
      [&](int id) {
        context_id = id;
        ++context_calls;
      }));
  layer->set_bounds({0, 0, 400, 300});
  layer->open(context_menu.items, {10, 10}, context_menu.title);
  snap = a11y::snapshot(context_root);
  const a11y::Node* context_popup_node =
      find_node(find_node, snap, a11y::Role::Menu, "Context");
  const a11y::Node* copy_node =
      find_node(find_node, snap, a11y::Role::MenuItem, "Copy");
  const a11y::Node* disabled_node =
      find_node(find_node, snap, a11y::Role::MenuItem, "Disabled");
  const a11y::Node* pin_node =
      find_node(find_node, snap, a11y::Role::MenuItem, "Pin");
  CHECK(context_popup_node && copy_node && disabled_node && pin_node);
  CHECK(context_popup_node && !context_popup_node->expandable &&
        !context_popup_node->expanded);
  CHECK(context_popup_node &&
        !a11y::has_action(context_popup_node->actions,
                          a11y::Action::Expand) &&
        !a11y::has_action(context_popup_node->actions,
                          a11y::Action::Collapse));
  CHECK(pin_node && pin_node->checked);
  CHECK(count_role(count_role, snap, a11y::Role::MenuItem) == 3);
  CHECK(disabled_node &&
        !a11y::perform(context_root, disabled_node->id, a11y::Action::Press));
  CHECK(context_calls == 0);
  CHECK(copy_node &&
        a11y::perform(context_root, copy_node->id, a11y::Action::Press));
  CHECK(context_calls == 1 && context_id == 42);
}

std::string focused_menu_item_name(RootView& root) {
  const a11y::Node snap = a11y::snapshot(root);
  const auto find = [](const auto& self, const a11y::Node& node) -> std::string {
    if (node.role == a11y::Role::MenuItem && node.focused)
      return node.name;
    for (const a11y::Node& child : node.children) {
      std::string found = self(self, child);
      if (!found.empty()) return found;
    }
    return {};
  };
  return find(find, snap);
}

bool menu_item_expanded(RootView& root, std::string_view name) {
  const a11y::Node snap = a11y::snapshot(root);
  const auto find = [name](const auto& self, const a11y::Node& node) -> bool {
    if (node.role == a11y::Role::MenuItem && node.name == name)
      return node.expanded;
    for (const a11y::Node& child : node.children) {
      if (self(self, child)) return true;
    }
    return false;
  };
  return find(find, snap);
}

MenuItem test_menu_item(int id, std::string label) {
  MenuItem item;
  item.id = id;
  item.label = std::move(label);
  return item;
}

void test_menu_keyboard_navigation() {
  RootView root;
  root.set_size({400, 300});
  int calls = 0;
  int last_id = -1;
  Menu file;
  file.title = "File";
  MenuItem zero = test_menu_item(9, "Zero");
  zero.enabled = false;
  file.add(zero);
  file.add(test_menu_item(1, "Open"));
  file.add(MenuItem::make_separator());
  file.add(test_menu_item(2, "Copy"));
  file.add(test_menu_item(3, "Paste"));
  MenuItem print = test_menu_item(4, "Print");
  print.enabled = false;
  file.add(print);
  file.add(test_menu_item(5, "Preview"));
  file.add(test_menu_item(6, "Quit"));
  MenuItem zed = test_menu_item(7, "Zed");
  zed.enabled = false;
  file.add(zed);

  auto* bar = root.add_child(std::make_unique<MenuBarView>());
  bar->set_bounds({0, 0, 400, MenuBarView::kHeight});
  bar->set_menus({file}, [&](int id) {
    last_id = id;
    ++calls;
  });
  auto* back = root.add_child(std::make_unique<Button>("Back"));
  back->set_bounds({280, 200, 80, 28});
  root.set_focus(back);

  MenuLayer* layer = open_bar_menu(root, bar, 0);
  CHECK(layer && bar->menu_open());
  MenuPopupView* popup = layer->popups()[0];
  CHECK(focused_menu_item_name(root).empty());  // mouse open starts unhighlighted
  press_key(root, kKeyDown);
  CHECK(focused_menu_item_name(root) == "Open");
  press_key(root, kKeyDown);
  CHECK(focused_menu_item_name(root) == "Copy");
  press_key(root, kKeyDown);
  CHECK(focused_menu_item_name(root) == "Paste");
  press_key(root, kKeyDown);  // skips disabled Print
  CHECK(focused_menu_item_name(root) == "Preview");
  press_key(root, kKeyDown);
  CHECK(focused_menu_item_name(root) == "Quit");
  press_key(root, kKeyDown);  // skips disabled Zed, wraps
  CHECK(focused_menu_item_name(root) == "Open");
  press_key(root, kKeyUp);  // wraps back over disabled/separator
  CHECK(focused_menu_item_name(root) == "Quit");
  press_key(root, kKeyUp);
  CHECK(focused_menu_item_name(root) == "Preview");
  press_key(root, kKeyHome);
  CHECK(focused_menu_item_name(root) == "Open");
  press_key(root, kKeyEnd);
  CHECK(focused_menu_item_name(root) == "Quit");

  // Enter chooses once, closes the menu and restores focus.
  press_key(root, kKeyEnter);
  CHECK(calls == 1 && last_id == 6);
  CHECK(!bar->menu_open());
  CHECK(root.focused() == back);

  // Space chooses once as well.
  layer = open_bar_menu(root, bar, 0);
  CHECK(layer);
  popup = layer->popups()[0];
  press_key(root, kKeyDown);  // Open
  press_key(root, kKeySpace, ' ');
  CHECK(calls == 2 && last_id == 1);
  CHECK(!bar->menu_open());
  CHECK(root.focused() == back);

  // Letter search is case-insensitive, wraps and skips disabled items.
  layer = open_bar_menu(root, bar, 0);
  CHECK(layer);
  popup = layer->popups()[0];
  press_key(root, kKeyDown);  // Open
  press_key(root, kKeyDown);  // Copy
  press_char(root, 'p');
  CHECK(focused_menu_item_name(root) == "Paste");
  press_char(root, 'p');
  CHECK(focused_menu_item_name(root) == "Preview");
  press_char(root, 'P');
  CHECK(focused_menu_item_name(root) == "Paste");
  press_char(root, 'c');
  CHECK(focused_menu_item_name(root) == "Copy");
  press_char(root, 'z');
  CHECK(focused_menu_item_name(root) == "Copy");

  // Mouse and keyboard share one highlight; a disabled row never fires.
  const Rect print_row = popup->row_rect(5);
  const Point print_at{popup->bounds().x + 10,
                       popup->bounds().y + print_row.y + 4};
  root.dispatch_mouse(mouse(MouseKind::Move, print_at.x, print_at.y));
  CHECK(focused_menu_item_name(root).empty());
  const int calls_before = calls;
  press_key(root, kKeyEnter);
  press_key(root, kKeySpace, ' ');
  CHECK(calls == calls_before);
  CHECK(bar->menu_open());
  press_key(root, kKeyDown);
  CHECK(focused_menu_item_name(root) == "Preview");
  press_key(root, kKeyEscape);
  CHECK(!bar->menu_open());
  CHECK(root.focused() == back);

  // Up from no highlight lands on the last enabled item; Home/End skip
  // disabled items at both ends.
  layer = open_bar_menu(root, bar, 0);
  CHECK(layer);
  press_key(root, kKeyUp);
  CHECK(focused_menu_item_name(root) == "Quit");
  press_key(root, kKeyHome);
  CHECK(focused_menu_item_name(root) == "Open");
  press_key(root, kKeyEnd);
  CHECK(focused_menu_item_name(root) == "Quit");
  press_key(root, kKeyEscape);
}

void test_menu_keyboard_submenus() {
  RootView root;
  root.set_size({400, 300});
  int calls = 0;
  int last_id = -1;
  Menu file;
  file.title = "File";
  file.add(test_menu_item(1, "Open"));
  MenuItem recent = test_menu_item(0, "Recent");
  MenuItem nope = test_menu_item(9, "Nope");
  nope.enabled = false;
  recent.submenu.push_back(nope);
  recent.submenu.push_back(test_menu_item(10, "Alpha"));
  recent.submenu.push_back(test_menu_item(11, "Beta"));
  MenuItem more = test_menu_item(0, "More");
  more.submenu.push_back(test_menu_item(12, "Gamma"));
  recent.submenu.push_back(more);
  file.add(recent);
  file.add(test_menu_item(3, "Quit"));

  auto* bar = root.add_child(std::make_unique<MenuBarView>());
  bar->set_bounds({0, 0, 400, MenuBarView::kHeight});
  bar->set_menus({file}, [&](int id) {
    last_id = id;
    ++calls;
  });
  auto* back = root.add_child(std::make_unique<Button>("Back"));
  back->set_bounds({280, 200, 80, 28});
  root.set_focus(back);

  MenuLayer* layer = open_bar_menu(root, bar, 0);
  CHECK(layer);
  press_key(root, kKeyDown);  // Open
  press_key(root, kKeyDown);  // Recent
  CHECK(focused_menu_item_name(root) == "Recent");
  press_key(root, kKeyRight);
  CHECK(layer->popup_count() == 2);
  CHECK(focused_menu_item_name(root) == "Alpha");  // skips disabled Nope
  CHECK(menu_item_expanded(root, "Recent"));
  press_key(root, kKeyLeft);
  CHECK(layer->popup_count() == 1);
  CHECK(focused_menu_item_name(root) == "Recent");
  CHECK(!menu_item_expanded(root, "Recent"));
  CHECK(bar->menu_open());

  // Right opens nested submenus; Escape closes one level at a time.
  press_key(root, kKeyRight);
  CHECK(layer->popup_count() == 2);
  press_key(root, kKeyDown);  // Beta
  press_key(root, kKeyDown);  // More
  CHECK(focused_menu_item_name(root) == "More");
  press_key(root, kKeyRight);
  CHECK(layer->popup_count() == 3);
  CHECK(focused_menu_item_name(root) == "Gamma");
  CHECK(menu_item_expanded(root, "More"));
  press_key(root, kKeyEscape);
  CHECK(layer->popup_count() == 2);
  CHECK(focused_menu_item_name(root) == "More");
  CHECK(!menu_item_expanded(root, "More"));
  press_key(root, kKeyEscape);
  CHECK(layer->popup_count() == 1);
  CHECK(focused_menu_item_name(root) == "Recent");
  CHECK(!menu_item_expanded(root, "Recent"));
  CHECK(bar->menu_open());
  press_key(root, kKeyEscape);
  CHECK(!bar->menu_open());
  CHECK(root.focused() == back);

  // Enter opens a submenu and highlights its first enabled item; Space
  // chooses a submenu leaf.
  layer = open_bar_menu(root, bar, 0);
  CHECK(layer);
  press_key(root, kKeyDown);  // Open
  press_key(root, kKeyDown);  // Recent
  press_key(root, kKeyEnter);
  CHECK(layer->popup_count() == 2);
  CHECK(focused_menu_item_name(root) == "Alpha");
  press_key(root, kKeyDown);
  CHECK(focused_menu_item_name(root) == "Beta");
  press_key(root, kKeySpace, ' ');
  CHECK(calls == 1 && last_id == 11);
  CHECK(!bar->menu_open());
  CHECK(root.focused() == back);

  // A mouse-opened submenu has no highlight; Right, Enter and Space enter
  // it by highlighting its first enabled item.
  for (int which = 0; which < 3; ++which) {
    RootView mouse_root;
    mouse_root.set_size({400, 300});
    int mouse_calls = 0;
    Menu mouse_file;
    mouse_file.title = "File";
    mouse_file.add(test_menu_item(1, "Open"));
    MenuItem mouse_recent = test_menu_item(0, "Recent");
    MenuItem mouse_nope = test_menu_item(9, "Nope");
    mouse_nope.enabled = false;
    mouse_recent.submenu.push_back(mouse_nope);
    mouse_recent.submenu.push_back(test_menu_item(10, "Alpha"));
    mouse_file.add(mouse_recent);
    Menu mouse_edit;
    mouse_edit.title = "Edit";
    mouse_edit.add(test_menu_item(20, "Cut"));
    auto* mouse_bar =
        mouse_root.add_child(std::make_unique<MenuBarView>());
    mouse_bar->set_bounds({0, 0, 400, MenuBarView::kHeight});
    mouse_bar->set_menus({mouse_file, mouse_edit},
                         [&](int) { ++mouse_calls; });
    MenuLayer* mouse_layer = open_bar_menu(mouse_root, mouse_bar, 0);
    CHECK(mouse_layer);
    const uint64_t mouse_layer_id =
        mouse_layer ? mouse_layer->a11y_id() : 0;
    MenuPopupView* mouse_popup = mouse_layer->popups()[0];
    const Rect recent_row = mouse_popup->row_rect(1);
    mouse_root.dispatch_mouse(mouse(
        MouseKind::Move, mouse_popup->bounds().x + 10,
        mouse_popup->bounds().y + recent_row.y + 4));
    CHECK(mouse_layer->popup_count() == 2);
    CHECK(focused_menu_item_name(mouse_root) == "Recent");
    if (which == 0)
      press_key(mouse_root, kKeyRight);
    else if (which == 1)
      press_key(mouse_root, kKeyEnter);
    else
      press_key(mouse_root, kKeySpace, ' ');
    auto* current =
        dynamic_cast<MenuLayer*>(mouse_root.children().back().get());
    CHECK(current && current->a11y_id() == mouse_layer_id);
    if (current) {
      CHECK(current->popup_count() == 2);
      if (current->popup_count() == 2) {
        CHECK(current->popups()[0]->a11y_name() == "File");
        CHECK(current->popups()[1]->a11y_name() == "Recent");
      }
    }
    CHECK(focused_menu_item_name(mouse_root) == "Alpha");
    CHECK(mouse_calls == 0);
  }
}

void test_menu_space_preserves_text() {
  for (int kind = 0; kind < 2; ++kind) {
    RootView root;
    root.set_size({400, 300});
    View* field = nullptr;
    TextField* text_field = nullptr;
    TextArea* text_area = nullptr;
    if (kind == 0) {
      text_field = root.add_child(std::make_unique<TextField>());
      text_field->set_bounds({10, 10, 200, 28});
      text_field->set_text("hello");
      field = text_field;
    } else {
      text_area = root.add_child(std::make_unique<TextArea>());
      text_area->set_bounds({10, 10, 200, 60});
      text_area->set_text("hello");
      field = text_area;
    }
    root.set_focus(field);
    if (text_field)
      text_field->select_all();
    else
      text_area->select_all();

    int calls = 0;
    int last_id = -1;
    Menu context;
    context.title = "Context";
    context.add(test_menu_item(21, "Copy"));
    auto* layer = root.add_child(std::make_unique<MenuLayer>([&](int id) {
      last_id = id;
      ++calls;
    }));
    layer->set_bounds({0, 0, 400, 300});
    layer->open(context.items, {10, 50}, context.title);
    CHECK(root.focused() == layer);
    press_key(root, kKeyDown);
    CHECK(focused_menu_item_name(root) == "Copy");
    press_key(root, kKeySpace, ' ');
    CHECK(calls == 1 && last_id == 21);
    CHECK(root.focused() == field);
    if (text_field)
      CHECK(text_field->text() == "hello");
    else
      CHECK(text_area->text() == "hello");
  }
}

void test_menu_keyboard_handler_lifetime() {
  // A handler may delete the window.
  {
    auto root = std::make_unique<RootView>();
    root->set_size({300, 200});
    Menu menu;
    menu.title = "Context";
    menu.add(test_menu_item(7, "Close"));
    int calls = 0;
    auto* layer = root->add_child(std::make_unique<MenuLayer>(
        [&](int id) {
          if (id == 7) ++calls;
          root.reset();
        }));
    layer->set_bounds({0, 0, 300, 200});
    layer->open(menu.items, {10, 10}, menu.title);
    root->dispatch_key(key_down(kKeyDown));
    root->dispatch_key(key_up(kKeyDown));
    root->dispatch_key(key_down(kKeyEnter));
    CHECK(calls == 1);
    CHECK(root == nullptr);
  }

  // A handler may open another menu while the old one is closing.
  {
    RootView root;
    root.set_size({300, 200});
    Menu first;
    first.title = "First";
    first.add(test_menu_item(1, "Open next"));
    Menu second;
    second.title = "Second";
    second.add(test_menu_item(2, "Chosen"));
    int first_calls = 0;
    int second_id = -1;
    MenuLayer* first_layer = nullptr;
    first_layer = root.add_child(std::make_unique<MenuLayer>([&](int id) {
      if (id != 1) return;
      ++first_calls;
      auto* next = root.add_child(std::make_unique<MenuLayer>(
          [&](int next_id) { second_id = next_id; }));
      next->set_bounds({0, 0, 300, 200});
      next->open(second.items, {20, 20}, second.title);
    }));
    first_layer->set_bounds({0, 0, 300, 200});
    first_layer->open(first.items, {10, 10}, first.title);
    const uint64_t first_layer_id = first_layer->a11y_id();
    press_key(root, kKeyDown);
    press_key(root, kKeyEnter);
    CHECK(first_calls == 1);
    CHECK(root.children().size() == 1);
    auto* next = dynamic_cast<MenuLayer*>(root.children().back().get());
    CHECK(next && next->a11y_id() != first_layer_id &&
          next->popup_count() == 1);
    if (next) CHECK(next->popups()[0]->a11y_name() == "Second");
    press_key(root, kKeyDown);
    press_key(root, kKeyEnter);
    CHECK(second_id == 2);
    CHECK(root.children().empty());
  }
}

void test_menu_bar_handler_lifetime() {
  // A bar handler may replace the menu bar while it runs.
  {
    RootView root;
    root.set_size({400, 300});
    int next_calls = 0;
    int next_id = -1;
    auto owner = std::make_shared<int>(42);
    std::weak_ptr<int> weak = owner;
    auto* bar = root.add_child(std::make_unique<MenuBarView>());
    bar->set_bounds({0, 0, 400, MenuBarView::kHeight});
    Menu first;
    first.title = "File";
    first.add(test_menu_item(1, "Replace"));
    bar->set_menus({first}, [owner = std::move(owner), &weak, bar,
                              &next_calls, &next_id](int id) {
      if (id != 1) return;
      std::weak_ptr<int>* check = &weak;
      Menu next;
      next.title = "File";
      next.add(test_menu_item(2, "Next"));
      bar->set_menus({next}, [&next_calls, &next_id](int next_command) {
        ++next_calls;
        next_id = next_command;
      });
      CHECK(!check->expired());
    });
    auto* back = root.add_child(std::make_unique<Button>("Back"));
    back->set_bounds({280, 200, 80, 28});
    root.set_focus(back);

    MenuLayer* layer = open_bar_menu(root, bar, 0);
    CHECK(layer != nullptr);
    if (layer) {
      press_key(root, kKeyDown);
      press_key(root, kKeyEnter);
    }
    CHECK(!bar->menu_open());
    CHECK(weak.expired());
    CHECK(next_calls == 0);

    layer = open_bar_menu(root, bar, 0);
    CHECK(layer != nullptr);
    if (layer) {
      press_key(root, kKeyDown);
      press_key(root, kKeyEnter);
    }
    CHECK(!bar->menu_open());
    CHECK(next_calls == 1);
    CHECK(next_id == 2);
  }

  // A bar handler may close its own window (the root view).
  {
    auto root = std::make_unique<RootView>();
    root->set_size({400, 300});
    auto* bar = root->add_child(std::make_unique<MenuBarView>());
    bar->set_bounds({0, 0, 400, MenuBarView::kHeight});
    Menu menu;
    menu.title = "File";
    menu.add(test_menu_item(3, "Close"));
    int calls = 0;
    bar->set_menus({menu}, [&](int id) {
      if (id == 3) ++calls;
      root.reset();
    });
    MenuLayer* layer = open_bar_menu(*root, bar, 0);
    CHECK(layer != nullptr);
    if (layer) {
      root->dispatch_key(key_down(kKeyDown));
      root->dispatch_key(key_up(kKeyDown));
      root->dispatch_key(key_down(kKeyEnter));
    }
    CHECK(calls == 1);
    CHECK(root == nullptr);
  }
}

void test_menu_bar_keyboard() {
  RootView root;
  root.set_size({400, 300});
  int last_id = -1;
  Menu file;
  file.title = "File";
  file.add(test_menu_item(1, "Open"));
  MenuItem nope = test_menu_item(2, "Nope");
  nope.enabled = false;
  file.add(nope);
  file.add(MenuItem::make_separator());
  MenuItem recent = test_menu_item(0, "Recent");
  recent.submenu.push_back(test_menu_item(10, "Alpha"));
  recent.submenu.push_back(test_menu_item(11, "Beta"));
  file.add(recent);
  file.add(test_menu_item(3, "Quit"));
  Menu edit;
  edit.title = "Edit";
  edit.add(test_menu_item(20, "Cut"));
  edit.add(MenuItem::make_separator());
  edit.add(test_menu_item(21, "Copy"));

  auto* bar = root.add_child(std::make_unique<MenuBarView>());
  bar->set_bounds({0, 0, 400, MenuBarView::kHeight});
  bar->set_menus({file, edit}, [&](int id) { last_id = id; });
  auto* back = root.add_child(std::make_unique<Button>("Back"));
  back->set_bounds({280, 200, 80, 28});
  class KeyConsumer final : public View {
   public:
    int used = 0;
    bool can_focus() const override { return true; }
    bool on_key(const KeyEvent& e) override {
      if (e.kind == KeyKind::Down && e.vk == kKeyF10) {
        ++used;
        return true;
      }
      return false;
    }
  };
  auto* consumer = root.add_child(std::make_unique<KeyConsumer>());
  consumer->set_bounds({300, 200, 80, 28});

  // An app that uses F10 keeps it.
  root.set_focus(consumer);
  press_key(root, kKeyF10);
  CHECK(consumer->used == 1);
  CHECK(!bar->menu_open());
  CHECK(root.focused() == consumer);

  // Otherwise F10 opens the first menu with its first enabled item
  // highlighted.
  root.set_focus(back);
  press_key(root, kKeyF10);
  CHECK(bar->menu_open());
  auto* layer = dynamic_cast<MenuLayer*>(root.children().back().get());
  CHECK(layer);
  CHECK(root.focused() == layer);
  const uint64_t first_layer_id = layer ? layer->a11y_id() : 0;
  if (layer) {
    CHECK(layer->popup_count() == 1);
    CHECK(layer->popups()[0]->a11y_name() == "File");
  }
  CHECK(focused_menu_item_name(root) == "Open");

  // Right on a leaf moves to the next menu in the bar; Left moves back.
  press_key(root, kKeyRight);
  auto* edit_layer = dynamic_cast<MenuLayer*>(root.children().back().get());
  CHECK(bar->menu_open());
  CHECK(edit_layer && edit_layer->a11y_id() != first_layer_id);
  const uint64_t edit_layer_id = edit_layer ? edit_layer->a11y_id() : 0;
  CHECK(root.focused() == edit_layer);
  if (edit_layer) {
    CHECK(edit_layer->popups()[0]->a11y_name() == "Edit");
  }
  CHECK(focused_menu_item_name(root) == "Cut");
  press_key(root, kKeyLeft);
  auto* file_layer = dynamic_cast<MenuLayer*>(root.children().back().get());
  CHECK(file_layer && file_layer->a11y_id() != edit_layer_id);
  CHECK(root.focused() == file_layer);
  if (file_layer) {
    CHECK(file_layer->popups()[0]->a11y_name() == "File");
  }
  CHECK(focused_menu_item_name(root) == "Open");

  // Right opens a submenu rather than switching menus; Left closes it.
  press_key(root, kKeyDown);  // Recent
  CHECK(focused_menu_item_name(root) == "Recent");
  press_key(root, kKeyRight);
  CHECK(file_layer && file_layer->popup_count() == 2);
  CHECK(focused_menu_item_name(root) == "Alpha");
  if (file_layer) CHECK(file_layer->popups()[0]->a11y_name() == "File");
  press_key(root, kKeyLeft);
  CHECK(file_layer && file_layer->popup_count() == 1);
  CHECK(focused_menu_item_name(root) == "Recent");
  // With no submenu left to close, Left moves to the previous menu.
  press_key(root, kKeyLeft);
  auto* previous_layer =
      dynamic_cast<MenuLayer*>(root.children().back().get());
  CHECK(previous_layer && previous_layer->popups()[0]->a11y_name() == "Edit");
  CHECK(focused_menu_item_name(root) == "Cut");
  press_key(root, kKeyEscape);
  CHECK(!bar->menu_open());
  CHECK(root.focused() == back);
  CHECK(last_id == -1);
}

void test_menu_keyboard_highlight_paint() {
  auto item = [](int id, const char* label) {
    return test_menu_item(id, label);
  };
  auto open_menu = [&](RootView& root, MenuLayer** out_layer,
                       MenuPopupView** out_popup) {
    root.set_size({300, 200});
    Menu menu;
    menu.title = "Menu";
    menu.add(item(1, "Open"));
    MenuItem disabled = item(2, "Disabled");
    disabled.enabled = false;
    menu.add(disabled);
    menu.add(MenuItem::make_separator());
    menu.add(item(3, "Copy"));
    menu.add(item(4, "Paste"));
    auto* layer = root.add_child(
        std::make_unique<MenuLayer>([](int) {}));
    layer->set_bounds({0, 0, 300, 200});
    layer->open(menu.items, {10, 10}, menu.title);
    *out_layer = layer;
    *out_popup = layer->popups()[0];
  };
  auto same_paint = [](const NullCanvas& a, const NullCanvas& b) {
    if (a.rounded_rects != b.rounded_rects || a.fills != b.fills ||
        a.strokes != b.strokes || a.texts != b.texts ||
        a.rounded_colors != b.rounded_colors ||
        a.line_colors != b.line_colors ||
        a.text_colors != b.text_colors ||
        a.fill_colors != b.fill_colors ||
        a.gradient_colors != b.gradient_colors ||
        a.rounded_bounds.size() != b.rounded_bounds.size() ||
        a.text_positions.size() != b.text_positions.size())
      return false;
    for (size_t i = 0; i < a.rounded_bounds.size(); ++i) {
      const Rect& ra = a.rounded_bounds[i];
      const Rect& rb = b.rounded_bounds[i];
      if (ra.x != rb.x || ra.y != rb.y || ra.w != rb.w || ra.h != rb.h)
        return false;
    }
    for (size_t i = 0; i < a.text_positions.size(); ++i) {
      if (a.text_positions[i].x != b.text_positions[i].x ||
          a.text_positions[i].y != b.text_positions[i].y)
        return false;
    }
    return true;
  };
  auto has_accent_fill = [](const NullCanvas& canvas) {
    const Color accent = Theme::colors().accent_strong;
    for (const Color& color : canvas.rounded_colors)
      if (color == accent) return true;
    return false;
  };

  RootView mouse_root;
  MenuLayer* mouse_layer = nullptr;
  MenuPopupView* mouse_popup = nullptr;
  open_menu(mouse_root, &mouse_layer, &mouse_popup);
  NullCanvas plain_canvas;
  mouse_popup->paint_tree(plain_canvas);
  CHECK(!has_accent_fill(plain_canvas));
  const Rect copy_row = mouse_popup->row_rect(3);
  const Point over{mouse_popup->bounds().x + 10,
                   mouse_popup->bounds().y + copy_row.y + 4};
  mouse_root.dispatch_mouse(mouse(MouseKind::Move, over.x, over.y));
  NullCanvas mouse_canvas;
  mouse_popup->paint_tree(mouse_canvas);
  CHECK(has_accent_fill(mouse_canvas));
  CHECK(plain_canvas.rounded_rects + 1 == mouse_canvas.rounded_rects);

  RootView key_root;
  MenuLayer* key_layer = nullptr;
  MenuPopupView* key_popup = nullptr;
  open_menu(key_root, &key_layer, &key_popup);
  press_key(key_root, kKeyDown);  // Open
  press_key(key_root, kKeyDown);  // Copy
  NullCanvas key_canvas;
  key_popup->paint_tree(key_canvas);
  CHECK(same_paint(mouse_canvas, key_canvas));
}

void test_menu_a11y_focus_notifications() {
  class MockSink final : public a11y::ChangeSink {
   public:
    std::vector<std::vector<a11y::ChangeEvent>> batches;
    void on_changes(const std::vector<a11y::ChangeEvent>& events) override {
      batches.push_back(events);
    }
  };
  RootView root;
  root.set_size({400, 300});
  Menu file;
  file.title = "File";
  file.add(test_menu_item(1, "Open"));
  MenuItem nope = test_menu_item(2, "Nope");
  nope.enabled = false;
  file.add(nope);
  file.add(MenuItem::make_separator());
  MenuItem recent = test_menu_item(0, "Recent");
  recent.submenu.push_back(test_menu_item(10, "Alpha"));
  recent.submenu.push_back(test_menu_item(11, "Beta"));
  file.add(recent);
  file.add(test_menu_item(3, "Quit"));
  auto* bar = root.add_child(std::make_unique<MenuBarView>());
  bar->set_bounds({0, 0, 400, MenuBarView::kHeight});
  bar->set_menus({file}, [](int) {});
  auto* back = root.add_child(std::make_unique<Button>("Back"));
  back->set_bounds({280, 200, 80, 28});
  root.set_focus(back);

  MockSink sink;
  a11y::set_change_sink(&sink);
  auto pump = [] {
    detail::pump_loop_for_test(std::chrono::steady_clock::now());
  };
  auto has_focus_event = [&](uint64_t id) {
    for (const auto& batch : sink.batches) {
      for (const a11y::ChangeEvent& event : batch) {
        if (event.node_id == id &&
            event.changes == a11y::Change::Focused)
          return true;
      }
    }
    return false;
  };

  MenuLayer* layer = open_bar_menu(root, bar, 0);
  CHECK(layer);
  MenuPopupView* popup = layer->popups()[0];
  pump();
  sink.batches.clear();
  CHECK(focused_menu_item_name(root).empty());

  // Moving the highlight coalesces focused updates for old and new items.
  press_key(root, kKeyDown);  // Open
  pump();
  const uint64_t open_id = a11y::make_virtual_id(popup->a11y_id(), 0);
  CHECK(focused_menu_item_name(root) == "Open");
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    CHECK(sink.batches[0][0].node_id == open_id);
    CHECK(sink.batches[0][0].changes == a11y::Change::Focused);
  }
  sink.batches.clear();
  press_key(root, kKeyDown);  // Recent
  pump();
  const uint64_t recent_id = a11y::make_virtual_id(popup->a11y_id(), 3);
  CHECK(focused_menu_item_name(root) == "Recent");
  CHECK(has_focus_event(open_id));
  CHECK(has_focus_event(recent_id));
  sink.batches.clear();

  // Opening a submenu moves focus to its first enabled item.
  press_key(root, kKeyRight);
  pump();
  CHECK(layer->popup_count() == 2);
  MenuPopupView* submenu = layer->popups()[1];
  const uint64_t alpha_id =
      a11y::make_virtual_id(submenu->a11y_id(), 0);
  CHECK(focused_menu_item_name(root) == "Alpha");
  CHECK(has_focus_event(recent_id));
  CHECK(has_focus_event(alpha_id));
  sink.batches.clear();

  // Closing the submenu returns focus to the parent item.
  press_key(root, kKeyLeft);
  pump();
  CHECK(layer->popup_count() == 1);
  CHECK(focused_menu_item_name(root) == "Recent");
  CHECK(has_focus_event(recent_id));
  sink.batches.clear();

  // Closing the menu restores and reports the original focused widget.
  press_key(root, kKeyEscape);
  pump();
  CHECK(!bar->menu_open());
  CHECK(root.focused() == back);
  CHECK(focused_menu_item_name(root).empty());
  CHECK(has_focus_event(back->a11y_id()));
  sink.batches.clear();

  // Mouse hover uses the same focused-item reporting.
  layer = open_bar_menu(root, bar, 0);
  CHECK(layer);
  popup = layer->popups()[0];
  pump();
  sink.batches.clear();
  Rect open_row = popup->row_rect(0);
  root.dispatch_mouse(mouse(MouseKind::Move, popup->bounds().x + 10,
                            popup->bounds().y + open_row.y + 4));
  pump();
  CHECK(focused_menu_item_name(root) == "Open");
  CHECK(has_focus_event(a11y::make_virtual_id(popup->a11y_id(), 0)));
  sink.batches.clear();
  Rect nope_row = popup->row_rect(1);
  root.dispatch_mouse(mouse(MouseKind::Move, popup->bounds().x + 10,
                            popup->bounds().y + nope_row.y + 4));
  pump();
  CHECK(focused_menu_item_name(root).empty());
  a11y::set_change_sink(nullptr);
}

void test_split_view() {
  RootView root;
  root.set_size({400, 200});
  auto* split = root.add_child(std::make_unique<SplitView>());
  split->set_bounds({0, 0, 400, 200});
  auto* first = split->set_first(std::make_unique<View>());
  auto* second = split->set_second(std::make_unique<View>());

  // 50/50 of 400 minus the 6px strip: 197 each.
  CHECK(split->divider_position() == 197);
  CHECK(first->size().w == 197 && first->size().h == 200);
  CHECK(second->bounds().x == 203 && second->size().w == 197);
  Rect strip = split->divider_rect();
  CHECK(strip.x == 197 && strip.w == 6 && strip.h == 200);

  // set_ratio re-lays out; ratio persists across resize.
  split->set_ratio(0.25f);
  CHECK(split->divider_position() == 394 * 0.25f);
  split->set_bounds({0, 0, 800, 200});
  split->layout();
  CHECK(split->ratio() == 0.25f);
  CHECK(split->divider_position() == 794 * 0.25f);

  // Drag the divider by its strip; position follows the cursor.
  split->set_bounds({0, 0, 400, 200});
  split->set_ratio(0.5f);
  strip = split->divider_rect();
  root.dispatch_mouse(
      mouse(MouseKind::Down, strip.x + 3, 100, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Move, strip.x + 3 + 100, 100));
  CHECK(split->divider_position() == 197 + 100);
  root.dispatch_mouse(
      mouse(MouseKind::Up, strip.x + 3 + 100, 100, MouseButton::Left));

  // Press outside the strip does not start a drag (event falls through
  // to the pane under the cursor).
  const float before = split->divider_position();
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 100, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Move, 60, 100));
  root.dispatch_mouse(mouse(MouseKind::Up, 60, 100, MouseButton::Left));
  CHECK(split->divider_position() == before);

  // Minimums clamp both dragging and set_ratio.
  split->set_min_first(100);
  split->set_min_second(150);
  root.dispatch_mouse(
      mouse(MouseKind::Down, split->divider_rect().x + 3, 100,
            MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Move, 0, 100));  // far left
  CHECK(split->divider_position() == 100);
  root.dispatch_mouse(mouse(MouseKind::Move, 400, 100));  // far right
  CHECK(split->divider_position() == 394 - 150);
  root.dispatch_mouse(
      mouse(MouseKind::Up, 400, 100, MouseButton::Left));
  split->set_ratio(0.0f);
  CHECK(split->divider_position() == 100);
  split->set_ratio(1.0f);
  CHECK(split->divider_position() == 394 - 150);
}

void test_split_cursor() {
  RootView root;
  root.set_size({400, 240});
  auto* split = root.add_child(
      std::make_unique<SplitView>(SplitOrientation::Horizontal));
  split->set_bounds({0, 0, 400, 200});
  split->set_first(std::make_unique<View>());
  split->set_second(std::make_unique<View>());
  int changes = 0;
  CursorShape last = CursorShape::Default;
  root.set_cursor_callback([&](CursorShape shape) {
    last = shape;
    ++changes;
  });
  Rect strip = split->divider_rect();
  root.dispatch_mouse(mouse(MouseKind::Move, strip.x + 2, 100));
  CHECK(root.cursor_shape() == CursorShape::ResizeHorizontal);
  CHECK(last == CursorShape::ResizeHorizontal && changes == 1);
  CHECK(split->cursor_shape() == CursorShape::ResizeHorizontal);
  root.dispatch_mouse(
      mouse(MouseKind::Down, strip.x + 2, 100, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Move, strip.x + 80, 100));
  CHECK(root.cursor_shape() == CursorShape::ResizeHorizontal);
  root.dispatch_mouse(
      mouse(MouseKind::Up, strip.x + 80, 100, MouseButton::Left));
  CHECK(root.cursor_shape() == CursorShape::ResizeHorizontal);
  root.dispatch_mouse(mouse(MouseKind::Move, 20, 100));
  CHECK(root.cursor_shape() == CursorShape::Default);
  CHECK(last == CursorShape::Default && changes == 2);

  RootView vroot;
  vroot.set_size({220, 300});
  auto* vsplit = vroot.add_child(
      std::make_unique<SplitView>(SplitOrientation::Vertical));
  vsplit->set_bounds({0, 0, 220, 300});
  vsplit->set_first(std::make_unique<View>());
  vsplit->set_second(std::make_unique<View>());
  vroot.set_cursor_callback([&](CursorShape shape) { last = shape; });
  Rect vstrip = vsplit->divider_rect();
  vroot.dispatch_mouse(mouse(MouseKind::Move, 100, vstrip.y + 2));
  CHECK(vroot.cursor_shape() == CursorShape::ResizeVertical);
  CHECK(last == CursorShape::ResizeVertical);
  CHECK(vsplit->cursor_shape() == CursorShape::ResizeVertical);
}

void test_split_view_vertical() {
  RootView root;
  root.set_size({200, 400});
  auto* split = root.add_child(
      std::make_unique<SplitView>(SplitOrientation::Vertical));
  split->set_bounds({0, 0, 200, 400});
  auto* first = split->set_first(std::make_unique<View>());
  auto* second = split->set_second(std::make_unique<View>());

  CHECK(split->divider_position() == 197);
  CHECK(first->size().h == 197 && first->size().w == 200);
  CHECK(second->bounds().y == 203 && second->size().h == 197);

  Rect strip = split->divider_rect();
  root.dispatch_mouse(
      mouse(MouseKind::Down, 100, strip.y + 3, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Move, 100, strip.y + 3 - 97));
  root.dispatch_mouse(
      mouse(MouseKind::Up, 100, strip.y + 3 - 97, MouseButton::Left));
  CHECK(split->divider_position() == 100);
}

void test_split_view_small_geometry() {
  const float strip_px = 6.0f;
  const float cross_size = 113.0f;
  auto approx = [](float a, float b) {
    return std::fabs(a - b) <= 1e-3f;
  };
  struct MinPair {
    float first_min;
    float second_min;
  };
  const MinPair pairs[] = {
      {0.0f, 0.0f}, {40.0f, 0.0f}, {0.0f, 60.0f}, {40.0f, 60.0f}};

  for (SplitOrientation orientation :
       {SplitOrientation::Horizontal, SplitOrientation::Vertical}) {
    const bool horizontal = orientation == SplitOrientation::Horizontal;
    for (const MinPair& pair : pairs) {
      RootView root;
      root.set_size({600, 600});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      split->set_min_first(pair.first_min);
      split->set_min_second(pair.second_min);
      split->set_ratio(0.37f);
      auto* first = split->set_first(std::make_unique<View>());
      auto* second = split->set_second(std::make_unique<View>());

      const float limit =
          pair.first_min + pair.second_min + strip_px + 20.0f;
      std::vector<float> extents;
      for (int step = 0; step <= static_cast<int>(std::floor(limit)); ++step) {
        for (float frac : {0.0f, 0.25f, 0.5f, 0.75f}) {
          const float extent = static_cast<float>(step) + frac;
          if (extent <= limit + 1e-3f) extents.push_back(extent);
        }
      }
      extents.push_back(limit);

      for (float extent : extents) {
        if (horizontal) {
          split->set_bounds({0, 0, extent, cross_size});
        } else {
          split->set_bounds({0, 0, cross_size, extent});
        }
        const Rect first_bounds = first->bounds();
        const Rect second_bounds = second->bounds();
        const Rect strip = split->divider_rect();
        const float first_size =
            horizontal ? first_bounds.w : first_bounds.h;
        const float second_size =
            horizontal ? second_bounds.w : second_bounds.h;
        const float strip_size = horizontal ? strip.w : strip.h;
        const float first_start =
            horizontal ? first_bounds.x : first_bounds.y;
        const float second_start =
            horizontal ? second_bounds.x : second_bounds.y;
        const float strip_start = horizontal ? strip.x : strip.y;

        CHECK(first_size >= 0.0f);
        CHECK(second_size >= 0.0f);
        CHECK(strip_size >= 0.0f);
        CHECK(first_size <= extent + 1e-3f);
        CHECK(second_size <= extent + 1e-3f);
        CHECK(strip_size <= extent + 1e-3f);
        CHECK(approx(first_start, 0.0f));
        CHECK(approx(strip_start, first_size));
        CHECK(approx(split->divider_position(), strip_start));
        CHECK(approx(second_start, first_size + strip_size));
        CHECK(approx(first_size + strip_size + second_size, extent));
        CHECK(approx(strip_start + strip_size, second_start));
        if (horizontal) {
          CHECK(first_bounds.y == 0.0f && first_bounds.h == cross_size);
          CHECK(strip.y == 0.0f && strip.h == cross_size);
          CHECK(second_bounds.y == 0.0f && second_bounds.h == cross_size);
        } else {
          CHECK(first_bounds.x == 0.0f && first_bounds.w == cross_size);
          CHECK(strip.x == 0.0f && strip.w == cross_size);
          CHECK(second_bounds.x == 0.0f && second_bounds.w == cross_size);
        }
      }
    }
  }

  // Issue example: 60 px with a 220 px first minimum gives 54 + 6 + 0.
  {
    RootView root;
    root.set_size({80, 100});
    auto* split = root.add_child(
        std::make_unique<SplitView>(SplitOrientation::Horizontal));
    split->set_bounds({0, 0, 60, 100});
    split->set_min_first(220);
    auto* first = split->set_first(std::make_unique<View>());
    auto* second = split->set_second(std::make_unique<View>());
    CHECK(first->bounds().x == 0.0f && first->bounds().w == 54.0f);
    const Rect strip = split->divider_rect();
    CHECK(strip.x == 54.0f && strip.w == 6.0f && strip.h == 100.0f);
    CHECK(split->divider_position() == 54.0f);
    CHECK(second->bounds().x == 60.0f && second->bounds().w == 0.0f);
  }

  // From the point where the first minimum and the strip fit, layout is
  // the old formula written out here.
  auto old_layout = [&](float extent, float ratio, float first_min,
                        float second_min, float& old_first,
                        float& old_second) {
    const float avail = extent - strip_px;
    const float lo = first_min;
    const float hi = avail - second_min > lo ? avail - second_min : lo;
    const float pos = std::clamp(avail * ratio, lo, hi);
    old_first = pos;
    old_second = avail - pos;
  };

  for (SplitOrientation orientation :
       {SplitOrientation::Horizontal, SplitOrientation::Vertical}) {
    const bool horizontal = orientation == SplitOrientation::Horizontal;
    for (const MinPair& pair : pairs) {
      RootView root;
      root.set_size({600, 600});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      split->set_min_first(pair.first_min);
      split->set_min_second(pair.second_min);
      auto* first = split->set_first(std::make_unique<View>());
      auto* second = split->set_second(std::make_unique<View>());
      const float start_extent = pair.first_min + strip_px;
      const float end_extent =
          pair.first_min + pair.second_min + strip_px + 40.0f;
      for (float ratio : {0.0f, 0.25f, 0.37f, 0.5f, 0.73f, 1.0f}) {
        split->set_ratio(ratio);
        for (float base = start_extent; base <= end_extent + 1e-3f;
             base += 1.0f) {
          for (float frac : {0.0f, 0.5f}) {
            const float extent = base + frac;
            if (extent > end_extent + 1e-3f) continue;
            if (horizontal) {
              split->set_bounds({0, 0, extent, cross_size});
            } else {
              split->set_bounds({0, 0, cross_size, extent});
            }
            float old_first = 0.0f;
            float old_second = 0.0f;
            old_layout(extent, ratio, pair.first_min, pair.second_min,
                       old_first, old_second);
            const Rect first_bounds = first->bounds();
            const Rect second_bounds = second->bounds();
            const Rect strip = split->divider_rect();
            const float first_size =
                horizontal ? first_bounds.w : first_bounds.h;
            const float second_size =
                horizontal ? second_bounds.w : second_bounds.h;
            CHECK(approx(split->divider_position(), old_first));
            CHECK(approx(first_size, old_first));
            CHECK(approx(second_size, old_second));
            CHECK(approx(horizontal ? strip.w : strip.h, strip_px));
          }
        }
      }
    }
  }
}

void test_split_view_small_ratio() {
  const float cross_size = 240.0f;
  const float normal_extent = 600.0f;
  const float strip_px = 6.0f;
  auto approx = [](float a, float b) {
    return std::fabs(a - b) <= 1e-3f;
  };

  for (SplitOrientation orientation :
       {SplitOrientation::Horizontal, SplitOrientation::Vertical}) {
    const bool horizontal = orientation == SplitOrientation::Horizontal;
    RootView root;
    root.set_size({800, 800});
    auto* split = root.add_child(std::make_unique<SplitView>(orientation));
    split->set_min_first(220.0f);
    split->set_min_second(100.0f);
    split->set_ratio(0.55f);
    auto* first = split->set_first(std::make_unique<View>());
    auto* second = split->set_second(std::make_unique<View>());

    auto set_extent = [&](float extent) {
      if (horizontal) {
        split->set_bounds({0, 0, extent, cross_size});
      } else {
        split->set_bounds({0, 0, cross_size, extent});
      }
    };
    set_extent(normal_extent);
    const float original_ratio = split->ratio();
    const float original_position = split->divider_position();
    CHECK(original_position > 220.0f);
    CHECK(original_position < normal_extent - strip_px - 100.0f);
    CHECK(original_ratio == 0.55f);

    auto check_sizes = [&](float expected_first, float expected_strip,
                           float expected_second) {
      const Rect first_bounds = first->bounds();
      const Rect second_bounds = second->bounds();
      const Rect strip = split->divider_rect();
      CHECK(approx(horizontal ? first_bounds.w : first_bounds.h,
                   expected_first));
      CHECK(approx(horizontal ? strip.w : strip.h, expected_strip));
      CHECK(approx(horizontal ? second_bounds.w : second_bounds.h,
                   expected_second));
      CHECK(approx(split->divider_position(), expected_first));
      CHECK(split->ratio() == original_ratio);
    };

    // Shrink to zero and grow back: ratio and divider position return.
    set_extent(0.0f);
    CHECK(split->ratio() == original_ratio);
    CHECK(split->divider_position() == 0.0f);
    check_sizes(0.0f, 0.0f, 0.0f);
    set_extent(normal_extent);
    CHECK(split->ratio() == original_ratio);
    CHECK(approx(split->divider_position(), original_position));

    // Drag attempt while the first minimum and strip fit, but both
    // minimums do not: the divider stays at the first minimum and the
    // ratio is kept.
    const float first_only_extent = 220.0f + strip_px + 34.0f;
    set_extent(first_only_extent);
    check_sizes(220.0f, strip_px, 34.0f);
    const Rect first_only_strip = split->divider_rect();
    root.dispatch_mouse(mouse(
        MouseKind::Move, horizontal ? first_only_strip.x + 3.0f : 120.0f,
        horizontal ? 120.0f : first_only_strip.y + 3.0f));
    root.dispatch_mouse(mouse(
        MouseKind::Down, horizontal ? first_only_strip.x + 3.0f : 120.0f,
        horizontal ? 120.0f : first_only_strip.y + 3.0f,
        MouseButton::Left));
    root.dispatch_mouse(mouse(MouseKind::Move, horizontal ? 40.0f : 120.0f,
                              horizontal ? 120.0f : 40.0f));
    root.dispatch_mouse(mouse(MouseKind::Up, horizontal ? 40.0f : 120.0f,
                              horizontal ? 120.0f : 40.0f,
                              MouseButton::Left));
    check_sizes(220.0f, strip_px, 34.0f);

    // Drag attempt after the first pane has shrunk below its minimum too.
    const float tiny_extent = 120.0f;
    set_extent(tiny_extent);
    check_sizes(114.0f, strip_px, 0.0f);
    const Rect tiny_strip = split->divider_rect();
    root.dispatch_mouse(mouse(
        MouseKind::Move, horizontal ? tiny_strip.x + 3.0f : 120.0f,
        horizontal ? 120.0f : tiny_strip.y + 3.0f));
    root.dispatch_mouse(mouse(
        MouseKind::Down, horizontal ? tiny_strip.x + 3.0f : 120.0f,
        horizontal ? 120.0f : tiny_strip.y + 3.0f, MouseButton::Left));
    root.dispatch_mouse(mouse(MouseKind::Move, horizontal ? 300.0f : 120.0f,
                              horizontal ? 120.0f : 300.0f));
    root.dispatch_mouse(mouse(MouseKind::Up, horizontal ? 300.0f : 120.0f,
                              horizontal ? 120.0f : 300.0f,
                              MouseButton::Left));
    check_sizes(114.0f, strip_px, 0.0f);

    // Grow back after the drag attempts: same ratio and divider position.
    set_extent(normal_extent);
    CHECK(split->ratio() == original_ratio);
    CHECK(approx(split->divider_position(), original_position));
  }
}

void test_split_view_small_nested() {
  const float strip_px = 6.0f;
  const float cross_size = 140.0f;
  auto approx = [](float a, float b) {
    return std::fabs(a - b) <= 1e-3f;
  };

  for (SplitOrientation orientation :
       {SplitOrientation::Horizontal, SplitOrientation::Vertical}) {
    const bool horizontal = orientation == SplitOrientation::Horizontal;
    RootView root;
    root.set_size({500, 500});
    auto* outer = root.add_child(std::make_unique<SplitView>(orientation));
    outer->set_min_first(120.0f);
    auto* outer_first = outer->set_first(std::make_unique<View>());
    auto* inner = static_cast<SplitView*>(
        outer->set_second(std::make_unique<SplitView>(orientation)));
    inner->set_min_first(10.0f);
    inner->set_min_second(20.0f);
    inner->set_ratio(0.6f);
    auto* inner_first = inner->set_first(std::make_unique<View>());
    auto* inner_second = inner->set_second(std::make_unique<View>());

    for (float extent : {50.0f, 130.0f, 140.0f, 150.0f, 170.0f}) {
      if (horizontal) {
        outer->set_bounds({0, 0, extent, cross_size});
      } else {
        outer->set_bounds({0, 0, cross_size, extent});
      }

      const Rect outer_first_bounds = outer_first->bounds();
      const Rect inner_bounds = inner->bounds();
      const Rect outer_strip = outer->divider_rect();
      const float outer_first_size =
          horizontal ? outer_first_bounds.w : outer_first_bounds.h;
      const float outer_second_size =
          horizontal ? inner_bounds.w : inner_bounds.h;
      const float outer_strip_size =
          horizontal ? outer_strip.w : outer_strip.h;
      const float outer_second_start =
          horizontal ? inner_bounds.x : inner_bounds.y;
      const float outer_strip_start =
          horizontal ? outer_strip.x : outer_strip.y;
      CHECK(approx(outer_strip_start, outer_first_size));
      CHECK(approx(outer_second_start, outer_first_size + outer_strip_size));
      CHECK(approx(outer_first_size + outer_strip_size + outer_second_size,
                   extent));

      const Rect inner_first_bounds = inner_first->bounds();
      const Rect inner_second_bounds = inner_second->bounds();
      const Rect inner_strip = inner->divider_rect();
      const float inner_extent =
          horizontal ? inner_bounds.w : inner_bounds.h;
      const float inner_first_size =
          horizontal ? inner_first_bounds.w : inner_first_bounds.h;
      const float inner_second_size =
          horizontal ? inner_second_bounds.w : inner_second_bounds.h;
      const float inner_strip_size =
          horizontal ? inner_strip.w : inner_strip.h;
      const float inner_second_start =
          horizontal ? inner_second_bounds.x : inner_second_bounds.y;
      const float inner_strip_start =
          horizontal ? inner_strip.x : inner_strip.y;
      CHECK(approx(inner_extent, outer_second_size));
      CHECK(inner_first_size >= 0.0f);
      CHECK(inner_second_size >= 0.0f);
      CHECK(inner_strip_size >= 0.0f);
      CHECK(approx(inner_strip_start, inner_first_size));
      CHECK(approx(inner_second_start, inner_first_size + inner_strip_size));
      CHECK(approx(inner_first_size + inner_strip_size + inner_second_size,
                   inner_extent));
      CHECK(approx(inner->divider_position(), inner_strip_start));
      if (inner_extent >= strip_px) {
        CHECK(approx(inner_strip_size, strip_px));
      } else {
        CHECK(approx(inner_strip_size, inner_extent));
      }
      if (horizontal) {
        CHECK(inner_first_bounds.h == cross_size);
        CHECK(inner_strip.h == cross_size);
        CHECK(inner_second_bounds.h == cross_size);
      } else {
        CHECK(inner_first_bounds.w == cross_size);
        CHECK(inner_strip.w == cross_size);
        CHECK(inner_second_bounds.w == cross_size);
      }
    }
  }
}

void test_split_view_small_paint_mouse() {
  {
    RootView root;
    root.set_size({200, 200});
    auto* split = root.add_child(
        std::make_unique<SplitView>(SplitOrientation::Horizontal));
    split->set_bounds({0, 0, 60, 200});
    split->set_min_first(220.0f);
    split->set_first(std::make_unique<View>());
    split->set_second(std::make_unique<View>());
    const float original_ratio = split->ratio();

    NullCanvas canvas;
    root.dispatch_paint(canvas);
    CHECK(canvas.fills == 2);
    if (canvas.fills == 2) {
      CHECK(canvas.fill_bounds[0].x == 54.0f);
      CHECK(canvas.fill_bounds[0].y == 0.0f);
      CHECK(canvas.fill_bounds[0].w == 6.0f);
      CHECK(canvas.fill_bounds[0].h == 200.0f);
      CHECK(canvas.fill_bounds[1].x == 54.0f + 3.0f - 0.5f);
      CHECK(canvas.fill_bounds[1].y == 0.0f);
      CHECK(canvas.fill_bounds[1].w == 1.0f);
      CHECK(canvas.fill_bounds[1].h == 200.0f);
    }

    // Mouse hover and drag use the narrowed strip.
    root.dispatch_mouse(mouse(MouseKind::Move, 57.0f, 100.0f));
    CHECK(split->cursor_shape() == CursorShape::ResizeHorizontal);
    root.dispatch_mouse(
        mouse(MouseKind::Down, 57.0f, 100.0f, MouseButton::Left));
    root.dispatch_mouse(mouse(MouseKind::Move, 20.0f, 100.0f));
    CHECK(split->divider_position() == 54.0f);
    CHECK(split->ratio() == original_ratio);
    root.dispatch_mouse(
        mouse(MouseKind::Up, 20.0f, 100.0f, MouseButton::Left));
  }

  {
    RootView root;
    root.set_size({120, 40});
    auto* split = root.add_child(
        std::make_unique<SplitView>(SplitOrientation::Vertical));
    split->set_bounds({0, 0, 120, 3});
    split->set_min_first(220.0f);
    split->set_first(std::make_unique<View>());
    split->set_second(std::make_unique<View>());

    const Rect strip = split->divider_rect();
    CHECK(strip.x == 0.0f && strip.y == 0.0f);
    CHECK(strip.w == 120.0f && strip.h == 3.0f);
    NullCanvas canvas;
    root.dispatch_paint(canvas);
    CHECK(canvas.fills == 2);
    if (canvas.fills == 2) {
      CHECK(canvas.fill_bounds[0].x == 0.0f);
      CHECK(canvas.fill_bounds[0].y == 0.0f);
      CHECK(canvas.fill_bounds[0].w == 120.0f);
      CHECK(canvas.fill_bounds[0].h == 3.0f);
      CHECK(canvas.fill_bounds[1].x == 0.0f);
      CHECK(canvas.fill_bounds[1].y == 1.0f);
      CHECK(canvas.fill_bounds[1].w == 120.0f);
      CHECK(canvas.fill_bounds[1].h == 1.0f);
    }
    root.dispatch_mouse(mouse(MouseKind::Move, 60.0f, 1.0f));
    CHECK(split->cursor_shape() == CursorShape::ResizeVertical);
  }
}

float split_axis_extent(const Rect& rect, SplitOrientation orientation) {
  return orientation == SplitOrientation::Horizontal ? rect.w : rect.h;
}

float split_axis_start(const Rect& rect, SplitOrientation orientation) {
  return orientation == SplitOrientation::Horizontal ? rect.x : rect.y;
}

void set_split_main_extent(SplitView* split, SplitOrientation orientation,
                           float extent, float cross) {
  if (orientation == SplitOrientation::Horizontal) {
    split->set_bounds({0, 0, extent, cross});
  } else {
    split->set_bounds({0, 0, cross, extent});
  }
}

void test_split_view_fixed_layout() {
  auto approx = [](float a, float b) {
    return std::fabs(a - b) <= 1e-3f;
  };
  const float strip_px = 6.0f;
  const float cross = 130.0f;

  for (SplitOrientation orientation :
       {SplitOrientation::Horizontal, SplitOrientation::Vertical}) {
    for (bool fix_first : {true, false}) {
      RootView root;
      root.set_size({800, 800});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      split->set_ratio(0.37f);
      auto* first = split->set_first(std::make_unique<View>());
      auto* second = split->set_second(std::make_unique<View>());
      const float wanted = 180.0f;
      if (fix_first) {
        split->set_fixed_first(wanted);
        CHECK(split->sizing() == SplitSizing::FixedFirst);
      } else {
        split->set_fixed_second(wanted);
        CHECK(split->sizing() == SplitSizing::FixedSecond);
      }
      CHECK(split->fixed_size() == wanted);
      CHECK(split->ratio() == 0.37f);

      for (float extent : {500.0f, 400.0f, 800.0f, 640.5f}) {
        set_split_main_extent(split, orientation, extent, cross);
        CHECK(split->fixed_size() == wanted);
        CHECK(split->ratio() == 0.37f);
        const float first_size =
            split_axis_extent(first->bounds(), orientation);
        const float second_size =
            split_axis_extent(second->bounds(), orientation);
        const float strip_size =
            split_axis_extent(split->divider_rect(), orientation);
        CHECK(approx(strip_size, strip_px));
        CHECK(approx(split_axis_start(first->bounds(), orientation), 0.0f));
        CHECK(approx(split_axis_start(second->bounds(), orientation),
                     first_size + strip_size));
        if (fix_first) {
          CHECK(approx(first_size, wanted));
          CHECK(approx(second_size, extent - strip_px - wanted));
          CHECK(approx(split->divider_position(), wanted));
        } else {
          CHECK(approx(second_size, wanted));
          CHECK(approx(first_size, extent - strip_px - wanted));
          CHECK(approx(split->divider_position(),
                       extent - strip_px - wanted));
        }
      }

      // Limited in a split too small for the fixed pane.
      set_split_main_extent(split, orientation, 100.0f, cross);
      CHECK(split->fixed_size() == wanted);
      const float first_small =
          split_axis_extent(first->bounds(), orientation);
      const float second_small =
          split_axis_extent(second->bounds(), orientation);
      const float strip_small =
          split_axis_extent(split->divider_rect(), orientation);
      if (fix_first) {
        CHECK(approx(first_small, 94.0f));
        CHECK(approx(second_small, 0.0f));
        CHECK(approx(split->divider_position(), 94.0f));
      } else {
        CHECK(approx(first_small, 0.0f));
        CHECK(approx(second_small, 94.0f));
        CHECK(approx(split->divider_position(), 0.0f));
      }
      CHECK(approx(strip_small, strip_px));

      set_split_main_extent(split, orientation, 3.0f, cross);
      CHECK(approx(split_axis_extent(first->bounds(), orientation), 0.0f));
      CHECK(approx(split_axis_extent(second->bounds(), orientation), 0.0f));
      CHECK(approx(split_axis_extent(split->divider_rect(), orientation),
                   3.0f));
      CHECK(split->fixed_size() == wanted);

      // Back to the wanted size when the split grows again.
      set_split_main_extent(split, orientation, 500.0f, cross);
      CHECK(split->fixed_size() == wanted);
      if (fix_first) {
        CHECK(approx(split_axis_extent(first->bounds(), orientation), wanted));
      } else {
        CHECK(approx(split_axis_extent(second->bounds(), orientation),
                     wanted));
      }
      CHECK(split->ratio() == 0.37f);
    }

    struct FixedCase {
      bool fix_first;
      float fixed_px;
      float first_limit;
      float second_limit;
      float extent;
      float expected_first;
      float expected_second;
      float grow_extent;
      float grow_first;
      float grow_second;
    };
    const FixedCase cases[] = {
        {true, 50.0f, 100.0f, 150.0f, 500.0f, 100.0f, 394.0f, 600.0f, 100.0f,
         494.0f},
        {true, 220.0f, 100.0f, 150.0f, 300.0f, 144.0f, 150.0f, 600.0f, 220.0f,
         374.0f},
        {true, 400.0f, 100.0f, 150.0f, 500.0f, 344.0f, 150.0f, 800.0f, 400.0f,
         394.0f},
        {false, 50.0f, 100.0f, 150.0f, 500.0f, 344.0f, 150.0f, 600.0f, 444.0f,
         150.0f},
        {false, 400.0f, 100.0f, 150.0f, 300.0f, 100.0f, 194.0f, 800.0f, 394.0f,
         400.0f},
    };
    for (const FixedCase& c : cases) {
      RootView root;
      root.set_size({900, 900});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      auto* first = split->set_first(std::make_unique<View>());
      auto* second = split->set_second(std::make_unique<View>());
      split->set_min_first(c.first_limit);
      split->set_min_second(c.second_limit);
      if (c.fix_first) {
        split->set_fixed_first(c.fixed_px);
      } else {
        split->set_fixed_second(c.fixed_px);
      }
      set_split_main_extent(split, orientation, c.extent, cross);
      CHECK(split->sizing() ==
            (c.fix_first ? SplitSizing::FixedFirst
                         : SplitSizing::FixedSecond));
      CHECK(split->fixed_size() == c.fixed_px);
      CHECK(approx(split_axis_extent(first->bounds(), orientation),
                   c.expected_first));
      CHECK(approx(split_axis_extent(second->bounds(), orientation),
                   c.expected_second));
      CHECK(approx(split_axis_extent(split->divider_rect(), orientation),
                   strip_px));
      CHECK(approx(split->divider_position(), c.expected_first));

      set_split_main_extent(split, orientation, c.grow_extent, cross);
      CHECK(split->fixed_size() == c.fixed_px);
      CHECK(approx(split_axis_extent(first->bounds(), orientation),
                   c.grow_first));
      CHECK(approx(split_axis_extent(second->bounds(), orientation),
                   c.grow_second));
      CHECK(approx(split->divider_position(), c.grow_first));
    }

    {
      RootView root;
      root.set_size({800, 800});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      auto* first = split->set_first(std::make_unique<View>());
      auto* second = split->set_second(std::make_unique<View>());
      set_split_main_extent(split, orientation, 400.0f, cross);
      CHECK(split->sizing() == SplitSizing::Ratio);
      CHECK(split->fixed_size() == 0.0f);
      CHECK(split->ratio() == 0.5f);

      split->set_fixed_first(-25.0f);
      CHECK(split->sizing() == SplitSizing::FixedFirst);
      CHECK(split->fixed_size() == 0.0f);
      CHECK(approx(split->divider_position(), 0.0f));

      split->set_fixed_first(std::numeric_limits<float>::quiet_NaN());
      CHECK(split->sizing() == SplitSizing::FixedFirst);
      CHECK(split->fixed_size() == 0.0f);

      split->set_fixed_second(std::numeric_limits<float>::infinity());
      CHECK(split->sizing() == SplitSizing::FixedSecond);
      CHECK(split->fixed_size() == 0.0f);
      CHECK(approx(split->divider_position(), 394.0f));

      split->set_fixed_first(150.0f);
      CHECK(split->sizing() == SplitSizing::FixedFirst);
      CHECK(split->fixed_size() == 150.0f);
      CHECK(split->ratio() == 0.5f);
      CHECK(approx(split->divider_position(), 150.0f));

      split->set_ratio(0.25f);
      CHECK(split->sizing() == SplitSizing::Ratio);
      CHECK(split->fixed_size() == 0.0f);
      CHECK(split->ratio() == 0.25f);
      CHECK(approx(split->divider_position(), 394.0f * 0.25f));

      split->set_fixed_second(120.0f);
      CHECK(split->sizing() == SplitSizing::FixedSecond);
      CHECK(split->fixed_size() == 120.0f);
      CHECK(split->ratio() == 0.25f);
      CHECK(approx(split->divider_position(), 394.0f - 120.0f));
      CHECK(approx(split_axis_extent(second->bounds(), orientation), 120.0f));

      split->set_fixed_second(-1.0f);
      CHECK(split->fixed_size() == 0.0f);
      CHECK(approx(split_axis_extent(second->bounds(), orientation), 0.0f));

      split->set_fixed_first(160.0f);
      CHECK(split->sizing() == SplitSizing::FixedFirst);
      CHECK(split->fixed_size() == 160.0f);
      CHECK(split->ratio() == 0.25f);
      CHECK(approx(split_axis_extent(first->bounds(), orientation), 160.0f));

      split->set_ratio(0.5f);
      CHECK(split->sizing() == SplitSizing::Ratio);
      CHECK(split->fixed_size() == 0.0f);
      CHECK(split->ratio() == 0.5f);
      CHECK(approx(split->divider_position(), 197.0f));
      CHECK(approx(split_axis_extent(first->bounds(), orientation), 197.0f));
    }
  }
}

void test_split_view_fixed_drag() {
  auto approx = [](float a, float b) {
    return std::fabs(a - b) <= 1e-3f;
  };
  const float strip_px = 6.0f;
  const float cross = 160.0f;
  const float cross_mid = cross * 0.5f;

  for (SplitOrientation orientation :
       {SplitOrientation::Horizontal, SplitOrientation::Vertical}) {
    auto main_point = [&](float main_coord, float cross_coord) {
      return orientation == SplitOrientation::Horizontal
                 ? Point{main_coord, cross_coord}
                 : Point{cross_coord, main_coord};
    };

    // Fixed first pane: dragging changes the wanted first size.
    {
      RootView root;
      root.set_size({800, 800});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      auto* first = split->set_first(std::make_unique<View>());
      auto* second = split->set_second(std::make_unique<View>());
      split->set_ratio(0.4f);
      split->set_fixed_first(180.0f);
      set_split_main_extent(split, orientation, 500.0f, cross);
      int callbacks = 0;
      SplitSizing seen_sizing = SplitSizing::Ratio;
      float seen_fixed = -1.0f;
      float seen_ratio = -1.0f;
      float seen_position = -1.0f;
      float seen_first = -1.0f;
      float seen_second = -1.0f;
      split->set_on_divider_dragged([&] {
        ++callbacks;
        seen_sizing = split->sizing();
        seen_fixed = split->fixed_size();
        seen_ratio = split->ratio();
        seen_position = split->divider_position();
        seen_first = split_axis_extent(first->bounds(), orientation);
        seen_second = split_axis_extent(second->bounds(), orientation);
      });
      const float press_main = split->divider_position() + 3.0f;
      const Point press = main_point(press_main, cross_mid);
      const Point moved = main_point(press_main + 60.0f, cross_mid);
      root.dispatch_mouse(
          mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
      CHECK(callbacks == 0);
      root.dispatch_mouse(mouse(MouseKind::Move, moved.x, moved.y));
      CHECK(callbacks == 0);
      CHECK(approx(split->fixed_size(), 240.0f));
      CHECK(approx(split->divider_position(), 240.0f));
      CHECK(split->ratio() == 0.4f);
      CHECK(approx(split_axis_extent(first->bounds(), orientation), 240.0f));
      root.dispatch_mouse(
          mouse(MouseKind::Up, moved.x, moved.y, MouseButton::Left));
      CHECK(callbacks == 1);
      CHECK(seen_sizing == SplitSizing::FixedFirst);
      CHECK(approx(seen_fixed, 240.0f));
      CHECK(seen_ratio == 0.4f);
      CHECK(approx(seen_position, 240.0f));
      CHECK(approx(seen_first, 240.0f));
      CHECK(approx(seen_second, 500.0f - strip_px - 240.0f));
    }

    // Fixed second pane: dragging changes the wanted second size.
    {
      RootView root;
      root.set_size({800, 800});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      auto* first = split->set_first(std::make_unique<View>());
      auto* second = split->set_second(std::make_unique<View>());
      split->set_ratio(0.4f);
      split->set_fixed_second(180.0f);
      set_split_main_extent(split, orientation, 500.0f, cross);
      int callbacks = 0;
      SplitSizing seen_sizing = SplitSizing::Ratio;
      float seen_fixed = -1.0f;
      float seen_ratio = -1.0f;
      float seen_position = -1.0f;
      float seen_first = -1.0f;
      float seen_second = -1.0f;
      split->set_on_divider_dragged([&] {
        ++callbacks;
        seen_sizing = split->sizing();
        seen_fixed = split->fixed_size();
        seen_ratio = split->ratio();
        seen_position = split->divider_position();
        seen_first = split_axis_extent(first->bounds(), orientation);
        seen_second = split_axis_extent(second->bounds(), orientation);
      });
      const float press_main = split->divider_position() + 3.0f;
      const Point press = main_point(press_main, cross_mid);
      const Point moved = main_point(press_main - 40.0f, cross_mid);
      root.dispatch_mouse(
          mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
      CHECK(callbacks == 0);
      root.dispatch_mouse(mouse(MouseKind::Move, moved.x, moved.y));
      CHECK(callbacks == 0);
      CHECK(approx(split->fixed_size(), 220.0f));
      CHECK(approx(split->divider_position(), 274.0f));
      CHECK(split->ratio() == 0.4f);
      CHECK(approx(split_axis_extent(second->bounds(), orientation), 220.0f));
      root.dispatch_mouse(
          mouse(MouseKind::Up, moved.x, moved.y, MouseButton::Left));
      CHECK(callbacks == 1);
      CHECK(seen_sizing == SplitSizing::FixedSecond);
      CHECK(approx(seen_fixed, 220.0f));
      CHECK(seen_ratio == 0.4f);
      CHECK(approx(seen_position, 274.0f));
      CHECK(approx(seen_first, 274.0f));
      CHECK(approx(seen_second, 220.0f));
    }

    // Ratio mode: dragging still changes the ratio and fires the callback.
    {
      RootView root;
      root.set_size({800, 800});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      auto* first = split->set_first(std::make_unique<View>());
      split->set_second(std::make_unique<View>());
      split->set_ratio(0.5f);
      set_split_main_extent(split, orientation, 500.0f, cross);
      int callbacks = 0;
      SplitSizing seen_sizing = SplitSizing::FixedSecond;
      float seen_fixed = -1.0f;
      float seen_ratio = -1.0f;
      float seen_position = -1.0f;
      split->set_on_divider_dragged([&] {
        ++callbacks;
        seen_sizing = split->sizing();
        seen_fixed = split->fixed_size();
        seen_ratio = split->ratio();
        seen_position = split->divider_position();
      });
      const float press_main = split->divider_position() + 3.0f;
      const Point press = main_point(press_main, cross_mid);
      const Point moved = main_point(press_main + 50.0f, cross_mid);
      root.dispatch_mouse(
          mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
      root.dispatch_mouse(mouse(MouseKind::Move, moved.x, moved.y));
      CHECK(callbacks == 0);
      const float expected_ratio = 297.0f / 494.0f;
      CHECK(approx(split->ratio(), expected_ratio));
      CHECK(approx(split->divider_position(), 297.0f));
      CHECK(approx(split_axis_extent(first->bounds(), orientation), 297.0f));
      root.dispatch_mouse(
          mouse(MouseKind::Up, moved.x, moved.y, MouseButton::Left));
      CHECK(callbacks == 1);
      CHECK(seen_sizing == SplitSizing::Ratio);
      CHECK(seen_fixed == 0.0f);
      CHECK(approx(seen_ratio, expected_ratio));
      CHECK(approx(seen_position, 297.0f));
    }
  }
}

void test_split_view_drag_rules() {
  auto approx = [](float a, float b) {
    return std::fabs(a - b) <= 1e-3f;
  };
  const float cross = 160.0f;
  const float cross_mid = cross * 0.5f;

  for (SplitOrientation orientation :
       {SplitOrientation::Horizontal, SplitOrientation::Vertical}) {
    auto main_point = [&](float main_coord, float cross_coord) {
      return orientation == SplitOrientation::Horizontal
                 ? Point{main_coord, cross_coord}
                 : Point{cross_coord, main_coord};
    };

    // Press and release without a move.
    {
      RootView root;
      root.set_size({800, 800});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      split->set_first(std::make_unique<View>());
      split->set_second(std::make_unique<View>());
      split->set_fixed_first(180.0f);
      set_split_main_extent(split, orientation, 500.0f, cross);
      int callbacks = 0;
      split->set_on_divider_dragged([&] { ++callbacks; });
      const Point press =
          main_point(split->divider_position() + 3.0f, cross_mid);
      root.dispatch_mouse(
          mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
      root.dispatch_mouse(
          mouse(MouseKind::Up, press.x, press.y, MouseButton::Left));
      CHECK(callbacks == 0);
      CHECK(split->fixed_size() == 180.0f);
      CHECK(approx(split->divider_position(), 180.0f));
    }

    // A wanted size larger than shown: a click and a move stopped by the
    // minimums change nothing.
    for (bool fix_first : {true, false}) {
      RootView root;
      root.set_size({800, 800});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      split->set_first(std::make_unique<View>());
      split->set_second(std::make_unique<View>());
      split->set_min_first(100.0f);
      split->set_min_second(150.0f);
      if (fix_first) {
        split->set_fixed_first(500.0f);
      } else {
        split->set_fixed_second(500.0f);
      }
      set_split_main_extent(split, orientation, 400.0f, cross);
      const float shown = split->divider_position();
      CHECK(fix_first ? approx(shown, 244.0f) : approx(shown, 100.0f));
      int callbacks = 0;
      split->set_on_divider_dragged([&] { ++callbacks; });
      const float press_main = shown + 3.0f;
      const Point press = main_point(press_main, cross_mid);
      root.dispatch_mouse(
          mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
      CHECK(split->fixed_size() == 500.0f);
      const Point clamped = main_point(
          fix_first ? press_main + 30.0f : press_main - 30.0f, cross_mid);
      root.dispatch_mouse(
          mouse(MouseKind::Move, clamped.x, clamped.y));
      root.dispatch_mouse(
          mouse(MouseKind::Up, clamped.x, clamped.y, MouseButton::Left));
      CHECK(callbacks == 0);
      CHECK(split->fixed_size() == 500.0f);
      CHECK(approx(split->divider_position(), shown));
    }

    // Drag against a minimum: moving to it changes the wanted size, then
    // trying to go further changes nothing; starting at it fires nothing.
    {
      RootView root;
      root.set_size({800, 800});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      split->set_first(std::make_unique<View>());
      split->set_second(std::make_unique<View>());
      split->set_min_first(100.0f);
      split->set_min_second(150.0f);
      split->set_fixed_first(200.0f);
      set_split_main_extent(split, orientation, 400.0f, cross);
      int callbacks = 0;
      split->set_on_divider_dragged([&] { ++callbacks; });
      const Point press =
          main_point(split->divider_position() + 3.0f, cross_mid);
      const Point at_min = main_point(0.0f, cross_mid);
      root.dispatch_mouse(
          mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
      root.dispatch_mouse(
          mouse(MouseKind::Move, at_min.x, at_min.y));
      CHECK(callbacks == 0);
      CHECK(split->fixed_size() == 100.0f);
      CHECK(approx(split->divider_position(), 100.0f));
      root.dispatch_mouse(
          mouse(MouseKind::Move, at_min.x, at_min.y));
      CHECK(split->fixed_size() == 100.0f);
      root.dispatch_mouse(
          mouse(MouseKind::Up, at_min.x, at_min.y, MouseButton::Left));
      CHECK(callbacks == 1);

      const Point min_press =
          main_point(split->divider_position() + 3.0f, cross_mid);
      root.dispatch_mouse(
          mouse(MouseKind::Down, min_press.x, min_press.y,
                MouseButton::Left));
      root.dispatch_mouse(
          mouse(MouseKind::Move, at_min.x, at_min.y));
      root.dispatch_mouse(
          mouse(MouseKind::Up, at_min.x, at_min.y, MouseButton::Left));
      CHECK(callbacks == 1);
      CHECK(split->fixed_size() == 100.0f);
    }

    // Drag out and back to where it began: no callback.
    {
      RootView root;
      root.set_size({800, 800});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      split->set_first(std::make_unique<View>());
      split->set_second(std::make_unique<View>());
      split->set_min_first(100.0f);
      split->set_min_second(150.0f);
      split->set_fixed_first(200.0f);
      set_split_main_extent(split, orientation, 400.0f, cross);
      int callbacks = 0;
      split->set_on_divider_dragged([&] { ++callbacks; });
      const float press_main = split->divider_position() + 3.0f;
      const Point press = main_point(press_main, cross_mid);
      const Point away = main_point(press_main - 80.0f, cross_mid);
      root.dispatch_mouse(
          mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
      root.dispatch_mouse(mouse(MouseKind::Move, away.x, away.y));
      CHECK(approx(split->fixed_size(), 120.0f));
      CHECK(approx(split->divider_position(), 120.0f));
      root.dispatch_mouse(mouse(MouseKind::Move, press.x, press.y));
      CHECK(approx(split->fixed_size(), 200.0f));
      CHECK(approx(split->divider_position(), 200.0f));
      root.dispatch_mouse(
          mouse(MouseKind::Up, press.x, press.y, MouseButton::Left));
      CHECK(callbacks == 0);
      CHECK(split->fixed_size() == 200.0f);
      CHECK(approx(split->divider_position(), 200.0f));
    }

    // Resize during a drag with no drag movement: no callback.
    {
      RootView root;
      root.set_size({800, 800});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      split->set_first(std::make_unique<View>());
      split->set_second(std::make_unique<View>());
      split->set_fixed_second(180.0f);
      set_split_main_extent(split, orientation, 500.0f, cross);
      int callbacks = 0;
      split->set_on_divider_dragged([&] { ++callbacks; });
      const Point press =
          main_point(split->divider_position() + 3.0f, cross_mid);
      root.dispatch_mouse(
          mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
      set_split_main_extent(split, orientation, 600.0f, cross);
      CHECK(approx(split->divider_position(), 414.0f));
      CHECK(split->fixed_size() == 180.0f);
      root.dispatch_mouse(
          mouse(MouseKind::Up, press.x, press.y, MouseButton::Left));
      CHECK(callbacks == 0);
      CHECK(split->fixed_size() == 180.0f);
      CHECK(approx(split->divider_position(), 414.0f));
    }

    // Drag movement before a resize still counts once.
    {
      RootView root;
      root.set_size({800, 800});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      split->set_first(std::make_unique<View>());
      split->set_second(std::make_unique<View>());
      split->set_ratio(0.3f);
      split->set_fixed_second(180.0f);
      set_split_main_extent(split, orientation, 500.0f, cross);
      int callbacks = 0;
      float seen_fixed = -1.0f;
      float seen_position = -1.0f;
      float seen_ratio = -1.0f;
      split->set_on_divider_dragged([&] {
        ++callbacks;
        seen_fixed = split->fixed_size();
        seen_position = split->divider_position();
        seen_ratio = split->ratio();
      });
      const float press_main = split->divider_position() + 3.0f;
      const Point press = main_point(press_main, cross_mid);
      const Point moved = main_point(press_main - 40.0f, cross_mid);
      root.dispatch_mouse(
          mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
      root.dispatch_mouse(mouse(MouseKind::Move, moved.x, moved.y));
      CHECK(approx(split->fixed_size(), 220.0f));
      CHECK(approx(split->divider_position(), 274.0f));
      set_split_main_extent(split, orientation, 600.0f, cross);
      CHECK(approx(split->divider_position(), 374.0f));
      root.dispatch_mouse(
          mouse(MouseKind::Up, moved.x, moved.y, MouseButton::Left));
      CHECK(callbacks == 1);
      CHECK(approx(split->fixed_size(), 220.0f));
      CHECK(approx(seen_fixed, 220.0f));
      CHECK(approx(seen_position, 374.0f));
      CHECK(approx(seen_ratio, 0.3f));
    }

    // The app setting a size during a drag is not a drag movement.
    {
      RootView root;
      root.set_size({800, 800});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      split->set_first(std::make_unique<View>());
      split->set_second(std::make_unique<View>());
      split->set_fixed_first(180.0f);
      set_split_main_extent(split, orientation, 500.0f, cross);
      int callbacks = 0;
      split->set_on_divider_dragged([&] { ++callbacks; });
      const Point press =
          main_point(split->divider_position() + 3.0f, cross_mid);
      root.dispatch_mouse(
          mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
      split->set_fixed_first(260.0f);
      CHECK(approx(split->divider_position(), 260.0f));
      root.dispatch_mouse(
          mouse(MouseKind::Up, press.x, press.y, MouseButton::Left));
      CHECK(callbacks == 0);
      CHECK(split->fixed_size() == 260.0f);
      CHECK(approx(split->divider_position(), 260.0f));
    }
    {
      RootView root;
      root.set_size({800, 800});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      split->set_first(std::make_unique<View>());
      split->set_second(std::make_unique<View>());
      split->set_ratio(0.5f);
      set_split_main_extent(split, orientation, 400.0f, cross);
      int callbacks = 0;
      split->set_on_divider_dragged([&] { ++callbacks; });
      const Point press =
          main_point(split->divider_position() + 3.0f, cross_mid);
      root.dispatch_mouse(
          mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
      split->set_ratio(0.25f);
      root.dispatch_mouse(
          mouse(MouseKind::Up, press.x, press.y, MouseButton::Left));
      CHECK(callbacks == 0);
      CHECK(split->sizing() == SplitSizing::Ratio);
      CHECK(split->ratio() == 0.25f);
    }

    // External changes never fire the callback.
    {
      RootView root;
      root.set_size({800, 800});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      split->set_first(std::make_unique<View>());
      split->set_second(std::make_unique<View>());
      int callbacks = 0;
      split->set_on_divider_dragged([&] { ++callbacks; });
      set_split_main_extent(split, orientation, 400.0f, cross);
      set_split_main_extent(split, orientation, 500.0f, cross);
      split->set_min_first(40.0f);
      split->set_min_second(60.0f);
      split->set_ratio(0.25f);
      split->set_fixed_first(180.0f);
      set_split_main_extent(split, orientation, 300.0f, cross);
      split->set_fixed_second(120.0f);
      split->set_min_first(20.0f);
      split->layout();
      CHECK(callbacks == 0);
    }

    // Ratio drag stopped by a minimum changes nothing and fires nothing.
    {
      RootView root;
      root.set_size({800, 800});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      split->set_first(std::make_unique<View>());
      split->set_second(std::make_unique<View>());
      split->set_min_first(100.0f);
      split->set_min_second(150.0f);
      split->set_ratio(1.0f);
      set_split_main_extent(split, orientation, 400.0f, cross);
      CHECK(approx(split->divider_position(), 244.0f));
      int callbacks = 0;
      split->set_on_divider_dragged([&] { ++callbacks; });
      const Point press =
          main_point(split->divider_position() + 3.0f, cross_mid);
      const Point beyond = main_point(400.0f, cross_mid);
      root.dispatch_mouse(
          mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
      root.dispatch_mouse(
          mouse(MouseKind::Move, beyond.x, beyond.y));
      root.dispatch_mouse(
          mouse(MouseKind::Up, beyond.x, beyond.y, MouseButton::Left));
      CHECK(callbacks == 0);
      CHECK(split->ratio() == 1.0f);
      CHECK(approx(split->divider_position(), 244.0f));
    }

    // Ratio drag out and back keeps the ratio and fires nothing.
    {
      RootView root;
      root.set_size({800, 800});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      split->set_first(std::make_unique<View>());
      split->set_second(std::make_unique<View>());
      split->set_min_first(100.0f);
      split->set_min_second(150.0f);
      split->set_ratio(0.5f);
      set_split_main_extent(split, orientation, 400.0f, cross);
      int callbacks = 0;
      split->set_on_divider_dragged([&] { ++callbacks; });
      const float press_main = split->divider_position() + 3.0f;
      const Point press = main_point(press_main, cross_mid);
      const Point away = main_point(press_main - 50.0f, cross_mid);
      root.dispatch_mouse(
          mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
      root.dispatch_mouse(mouse(MouseKind::Move, away.x, away.y));
      CHECK(approx(split->divider_position(), 147.0f));
      root.dispatch_mouse(mouse(MouseKind::Move, press.x, press.y));
      CHECK(approx(split->ratio(), 0.5f));
      root.dispatch_mouse(
          mouse(MouseKind::Up, press.x, press.y, MouseButton::Left));
      CHECK(callbacks == 0);
      CHECK(approx(split->divider_position(), 197.0f));
    }
  }
}

void test_split_view_drag_callback_lifetimes() {
  // The callback removes the split itself.
  {
    RootView root;
    root.set_size({800, 300});
    auto* split = root.add_child(
        std::make_unique<SplitView>(SplitOrientation::Horizontal));
    split->set_bounds({0, 0, 500, 200});
    split->set_first(std::make_unique<View>());
    split->set_second(std::make_unique<View>());
    split->set_fixed_first(180.0f);
    int callbacks = 0;
    split->set_on_divider_dragged([&] {
      ++callbacks;
      root.remove_child(split);
    });
    const float start = split->divider_position();
    root.dispatch_mouse(
        mouse(MouseKind::Down, start + 3.0f, 100.0f, MouseButton::Left));
    root.dispatch_mouse(
        mouse(MouseKind::Move, start + 43.0f, 100.0f));
    root.dispatch_mouse(
        mouse(MouseKind::Up, start + 43.0f, 100.0f, MouseButton::Left));
    CHECK(callbacks == 1);
    CHECK(root.children().empty());
  }

  // The callback replaces a pane.
  {
    RootView root;
    root.set_size({800, 300});
    auto* split = root.add_child(
        std::make_unique<SplitView>(SplitOrientation::Horizontal));
    split->set_bounds({0, 0, 500, 200});
    split->set_first(std::make_unique<View>());
    split->set_second(std::make_unique<View>());
    split->set_fixed_first(180.0f);
    int callbacks = 0;
    View* replacement = nullptr;
    split->set_on_divider_dragged([&] {
      ++callbacks;
      CHECK(split->fixed_size() == 220.0f);
      replacement = split->set_first(std::make_unique<View>());
      replacement->set_bounds({0, 0, 220, 200});
    });
    const float start = split->divider_position();
    root.dispatch_mouse(
        mouse(MouseKind::Down, start + 3.0f, 100.0f, MouseButton::Left));
    root.dispatch_mouse(
        mouse(MouseKind::Move, start + 43.0f, 100.0f));
    root.dispatch_mouse(
        mouse(MouseKind::Up, start + 43.0f, 100.0f, MouseButton::Left));
    CHECK(callbacks == 1);
    CHECK(replacement != nullptr);
    CHECK(split->first() == replacement);
    CHECK(split->first()->bounds().w == 220.0f);
    CHECK(split->second()->bounds().x == 226.0f);
  }

  // The callback replaces itself; the running copy stays alive.
  {
    RootView root;
    root.set_size({800, 300});
    auto* split = root.add_child(
        std::make_unique<SplitView>(SplitOrientation::Horizontal));
    split->set_bounds({0, 0, 500, 200});
    split->set_first(std::make_unique<View>());
    split->set_second(std::make_unique<View>());
    split->set_fixed_first(180.0f);
    int old_calls = 0;
    int new_calls = 0;
    std::string seen;
    split->set_on_divider_dragged([&, tag = std::string(64, 'x')] {
      ++old_calls;
      split->set_on_divider_dragged([&] { ++new_calls; });
      seen = tag;
    });
    const float start = split->divider_position();
    root.dispatch_mouse(
        mouse(MouseKind::Down, start + 3.0f, 100.0f, MouseButton::Left));
    root.dispatch_mouse(
        mouse(MouseKind::Move, start + 33.0f, 100.0f));
    root.dispatch_mouse(
        mouse(MouseKind::Up, start + 33.0f, 100.0f, MouseButton::Left));
    CHECK(old_calls == 1);
    CHECK(new_calls == 0);
    CHECK(seen == std::string(64, 'x'));
    CHECK(split->fixed_size() == 210.0f);

    const float second_start = split->divider_position();
    root.dispatch_mouse(mouse(MouseKind::Down, second_start + 3.0f, 100.0f,
                              MouseButton::Left));
    root.dispatch_mouse(
        mouse(MouseKind::Move, second_start + 33.0f, 100.0f));
    root.dispatch_mouse(mouse(MouseKind::Up, second_start + 33.0f, 100.0f,
                              MouseButton::Left));
    CHECK(old_calls == 1);
    CHECK(new_calls == 1);
    CHECK(split->fixed_size() == 240.0f);
  }

  // The callback changes the sizing with set_fixed_*.
  {
    RootView root;
    root.set_size({800, 300});
    auto* split = root.add_child(
        std::make_unique<SplitView>(SplitOrientation::Horizontal));
    split->set_bounds({0, 0, 500, 200});
    split->set_first(std::make_unique<View>());
    split->set_second(std::make_unique<View>());
    split->set_fixed_first(180.0f);
    int callbacks = 0;
    split->set_on_divider_dragged([&] {
      ++callbacks;
      split->set_fixed_second(140.0f);
    });
    const float start = split->divider_position();
    root.dispatch_mouse(
        mouse(MouseKind::Down, start + 3.0f, 100.0f, MouseButton::Left));
    root.dispatch_mouse(
        mouse(MouseKind::Move, start + 23.0f, 100.0f));
    root.dispatch_mouse(
        mouse(MouseKind::Up, start + 23.0f, 100.0f, MouseButton::Left));
    CHECK(callbacks == 1);
    CHECK(split->sizing() == SplitSizing::FixedSecond);
    CHECK(split->fixed_size() == 140.0f);
    CHECK(split->divider_position() == 354.0f);
    CHECK(split->second()->bounds().w == 140.0f);
  }
}

void test_split_view_drag_tolerance() {
  auto approx = [](float a, float b) {
    return std::fabs(a - b) <= 1e-3f;
  };
  const float cross = 160.0f;
  const float cross_mid = cross * 0.5f;

  for (SplitOrientation orientation :
       {SplitOrientation::Horizontal, SplitOrientation::Vertical}) {
    auto main_point = [&](float main_coord, float cross_coord) {
      return orientation == SplitOrientation::Horizontal
                 ? Point{main_coord, cross_coord}
                 : Point{cross_coord, main_coord};
    };
    for (SplitSizing kind :
         {SplitSizing::Ratio, SplitSizing::FixedFirst,
          SplitSizing::FixedSecond}) {
      auto stored_of = [](SplitView* split) {
        return split->sizing() == SplitSizing::Ratio ? split->ratio()
                                                     : split->fixed_size();
      };
      auto configure = [&](SplitView* split) {
        split->set_min_first(100.0f);
        split->set_min_second(150.0f);
        if (kind == SplitSizing::FixedFirst) {
          split->set_ratio(0.37f);
          split->set_fixed_first(900.0f);
        } else if (kind == SplitSizing::FixedSecond) {
          split->set_ratio(0.37f);
          split->set_fixed_second(900.0f);
        } else {
          split->set_ratio(1.0f);
        }
      };
      const float remembered = kind == SplitSizing::Ratio ? 1.0f : 900.0f;
      const float start =
          kind == SplitSizing::FixedSecond ? 100.0f : 344.0f;
      const float delta =
          kind == SplitSizing::FixedSecond ? 100.0f : -100.0f;
      const float away_value =
          kind == SplitSizing::FixedFirst
              ? 244.0f
              : kind == SplitSizing::FixedSecond ? 294.0f
                                                 : 244.0f / 494.0f;

      // There and back keeps the remembered value exactly.
      {
        RootView root;
        root.set_size({1000, 1000});
        auto* split = root.add_child(std::make_unique<SplitView>(orientation));
        split->set_first(std::make_unique<View>());
        split->set_second(std::make_unique<View>());
        set_split_main_extent(split, orientation, 500.0f, cross);
        configure(split);
        int callbacks = 0;
        split->set_on_divider_dragged([&] { ++callbacks; });
        const float press_main = split->divider_position() + 3.0f;
        const Point press = main_point(press_main, cross_mid);
        const Point away = main_point(press_main + delta, cross_mid);
        root.dispatch_mouse(
            mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
        root.dispatch_mouse(mouse(MouseKind::Move, away.x, away.y));
        CHECK(split->sizing() == kind);
        CHECK(approx(stored_of(split), away_value));
        root.dispatch_mouse(mouse(MouseKind::Move, press.x, press.y));
        CHECK(split->sizing() == kind);
        CHECK(stored_of(split) == remembered);
        CHECK(approx(split->divider_position(), start));
        root.dispatch_mouse(
            mouse(MouseKind::Up, press.x, press.y, MouseButton::Left));
        CHECK(callbacks == 0);
        CHECK(stored_of(split) == remembered);
        CHECK(approx(split->divider_position(), start));
      }

      // Released elsewhere stores the new value and calls back once.
      {
        RootView root;
        root.set_size({1000, 1000});
        auto* split = root.add_child(std::make_unique<SplitView>(orientation));
        split->set_first(std::make_unique<View>());
        split->set_second(std::make_unique<View>());
        set_split_main_extent(split, orientation, 500.0f, cross);
        configure(split);
        int callbacks = 0;
        SplitSizing seen_kind = SplitSizing::Ratio;
        float seen_value = -1.0f;
        float seen_position = -1.0f;
        float seen_ratio = -1.0f;
        split->set_on_divider_dragged([&] {
          ++callbacks;
          seen_kind = split->sizing();
          seen_value = stored_of(split);
          seen_position = split->divider_position();
          seen_ratio = split->ratio();
        });
        const float press_main = split->divider_position() + 3.0f;
        const Point press = main_point(press_main, cross_mid);
        const Point away = main_point(press_main + delta, cross_mid);
        root.dispatch_mouse(
            mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
        root.dispatch_mouse(mouse(MouseKind::Move, away.x, away.y));
        CHECK(callbacks == 0);
        root.dispatch_mouse(
            mouse(MouseKind::Up, away.x, away.y, MouseButton::Left));
        CHECK(callbacks == 1);
        CHECK(split->sizing() == kind);
        CHECK(stored_of(split) == away_value);
        CHECK(approx(split->divider_position(), start + delta));
        CHECK(seen_kind == kind);
        CHECK(seen_value == away_value);
        CHECK(approx(seen_position, start + delta));
        CHECK(seen_ratio == split->ratio());
      }

      // Resize during the drag, then back to the remembered position under
      // the new size and minimums.
      {
        RootView root;
        root.set_size({1000, 1000});
        auto* split = root.add_child(std::make_unique<SplitView>(orientation));
        split->set_first(std::make_unique<View>());
        split->set_second(std::make_unique<View>());
        set_split_main_extent(split, orientation, 500.0f, cross);
        configure(split);
        int callbacks = 0;
        split->set_on_divider_dragged([&] { ++callbacks; });
        const float press_main = split->divider_position() + 3.0f;
        const Point press = main_point(press_main, cross_mid);
        const Point away = main_point(press_main + delta, cross_mid);
        root.dispatch_mouse(
            mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
        root.dispatch_mouse(mouse(MouseKind::Move, away.x, away.y));
        set_split_main_extent(split, orientation, 700.0f, cross);
        const float remembered_position =
            kind == SplitSizing::FixedSecond ? 100.0f : 544.0f;
        const Point restored =
            main_point(remembered_position + 3.0f, cross_mid);
        root.dispatch_mouse(mouse(MouseKind::Move, restored.x, restored.y));
        CHECK(stored_of(split) == remembered);
        CHECK(approx(split->divider_position(), remembered_position));
        root.dispatch_mouse(
            mouse(MouseKind::Up, restored.x, restored.y, MouseButton::Left));
        CHECK(callbacks == 0);
        CHECK(stored_of(split) == remembered);
        CHECK(approx(split->divider_position(), remembered_position));
      }

      // Released elsewhere after a resize during the drag.
      {
        RootView root;
        root.set_size({1000, 1000});
        auto* split = root.add_child(std::make_unique<SplitView>(orientation));
        split->set_first(std::make_unique<View>());
        split->set_second(std::make_unique<View>());
        set_split_main_extent(split, orientation, 500.0f, cross);
        configure(split);
        int callbacks = 0;
        float seen_value = -1.0f;
        float seen_position = -1.0f;
        split->set_on_divider_dragged([&] {
          ++callbacks;
          seen_value = stored_of(split);
          seen_position = split->divider_position();
        });
        const float press_main = split->divider_position() + 3.0f;
        const Point press = main_point(press_main, cross_mid);
        const Point away = main_point(press_main + delta, cross_mid);
        root.dispatch_mouse(
            mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
        root.dispatch_mouse(mouse(MouseKind::Move, away.x, away.y));
        set_split_main_extent(split, orientation, 700.0f, cross);
        const float target =
            kind == SplitSizing::FixedFirst ? 200.0f : 300.0f;
        const float expected_new =
            kind == SplitSizing::FixedFirst
                ? 200.0f
                : kind == SplitSizing::FixedSecond
                      ? 694.0f - 300.0f
                      : 300.0f / 694.0f;
        const Point elsewhere = main_point(target + 3.0f, cross_mid);
        root.dispatch_mouse(mouse(MouseKind::Move, elsewhere.x, elsewhere.y));
        root.dispatch_mouse(
            mouse(MouseKind::Up, elsewhere.x, elsewhere.y, MouseButton::Left));
        CHECK(callbacks == 1);
        CHECK(split->sizing() == kind);
        CHECK(stored_of(split) == expected_new);
        CHECK(approx(split->divider_position(), target));
        CHECK(seen_value == expected_new);
        CHECK(approx(seen_position, target));
      }
    }
  }
}

void test_split_view_drag_mid_set() {
  auto approx = [](float a, float b) {
    return std::fabs(a - b) <= 1e-3f;
  };
  const float cross = 160.0f;
  const float cross_mid = cross * 0.5f;

  for (SplitOrientation orientation :
       {SplitOrientation::Horizontal, SplitOrientation::Vertical}) {
    auto main_point = [&](float main_coord, float cross_coord) {
      return orientation == SplitOrientation::Horizontal
                 ? Point{main_coord, cross_coord}
                 : Point{cross_coord, main_coord};
    };

    // set_fixed_first during a drag with no move does not call back.
    {
      RootView root;
      root.set_size({1000, 1000});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      split->set_first(std::make_unique<View>());
      split->set_second(std::make_unique<View>());
      set_split_main_extent(split, orientation, 500.0f, cross);
      split->set_fixed_first(180.0f);
      int callbacks = 0;
      split->set_on_divider_dragged([&] { ++callbacks; });
      const Point press =
          main_point(split->divider_position() + 3.0f, cross_mid);
      root.dispatch_mouse(
          mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
      split->set_fixed_first(260.0f);
      CHECK(split->fixed_size() == 260.0f);
      CHECK(approx(split->divider_position(), 260.0f));
      root.dispatch_mouse(
          mouse(MouseKind::Up, press.x, press.y, MouseButton::Left));
      CHECK(callbacks == 0);
      CHECK(split->fixed_size() == 260.0f);
    }

    // set_fixed_first during a drag, then a move and release calls back.
    {
      RootView root;
      root.set_size({1000, 1000});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      split->set_first(std::make_unique<View>());
      split->set_second(std::make_unique<View>());
      set_split_main_extent(split, orientation, 500.0f, cross);
      split->set_fixed_first(180.0f);
      int callbacks = 0;
      float seen_size = -1.0f;
      float seen_position = -1.0f;
      split->set_on_divider_dragged([&] {
        ++callbacks;
        seen_size = split->fixed_size();
        seen_position = split->divider_position();
      });
      const Point press =
          main_point(split->divider_position() + 3.0f, cross_mid);
      root.dispatch_mouse(
          mouse(MouseKind::Down, press.x, press.y, MouseButton::Left));
      split->set_fixed_first(260.0f);
      const Point moved = main_point(303.0f, cross_mid);
      root.dispatch_mouse(mouse(MouseKind::Move, moved.x, moved.y));
      CHECK(approx(split->fixed_size(), 300.0f));
      CHECK(approx(split->divider_position(), 300.0f));
      root.dispatch_mouse(
          mouse(MouseKind::Up, moved.x, moved.y, MouseButton::Left));
      CHECK(callbacks == 1);
      CHECK(seen_size == 300.0f);
      CHECK(approx(seen_position, 300.0f));
    }
  }
}

void test_split_view_drag_random() {
  const float old_scale = ui_scale();
  std::mt19937 rng(0x51F17Du);

  for (SplitOrientation orientation :
       {SplitOrientation::Horizontal, SplitOrientation::Vertical}) {
    for (float scale : {1.25f, 1.5f, 1.75f}) {
      set_ui_scale(scale);
      RootView root;
      root.set_size({1600, 1600});
      auto* split = root.add_child(std::make_unique<SplitView>(orientation));
      split->set_first(std::make_unique<View>());
      split->set_second(std::make_unique<View>());
      int callbacks = 0;
      split->set_on_divider_dragged([&] { ++callbacks; });
      auto unit = [&]() {
        return static_cast<float>(rng() & 0xFFFFu) / 65536.0f;
      };
      auto quantize = [&](float value) {
        return std::floor(value * scale) / scale;
      };
      auto stored_of = [](SplitView* view) {
        return view->sizing() == SplitSizing::Ratio ? view->ratio()
                                                    : view->fixed_size();
      };

      for (int i = 0; i < 750; ++i) {
        const float origin_x = quantize(20.0f + unit() * 120.0f);
        const float origin_y = quantize(15.0f + unit() * 100.0f);
        const float extent = quantize(240.0f + unit() * 480.0f);
        const float cross = quantize(80.0f + unit() * 160.0f);
        const float first_limit = quantize(unit() * 60.0f);
        const float second_limit = quantize(unit() * 60.0f);
        if (orientation == SplitOrientation::Horizontal) {
          split->set_bounds({origin_x, origin_y, extent, cross});
        } else {
          split->set_bounds({origin_x, origin_y, cross, extent});
        }
        split->set_min_first(first_limit);
        split->set_min_second(second_limit);
        const int kind_index = i % 3;
        if (kind_index == 0) {
          split->set_ratio(unit());
        } else if (kind_index == 1) {
          split->set_ratio(unit());
          split->set_fixed_first(quantize(unit() * 900.0f));
        } else {
          split->set_ratio(unit());
          split->set_fixed_second(quantize(unit() * 900.0f));
        }
        const float remembered = stored_of(split);
        const float shown = split->divider_position();
        const float press_offset = 0.25f + unit() * 5.5f;
        const float press_main = shown + press_offset;
        const float press_cross = cross * (0.2f + unit() * 0.6f);
        const Point press_local =
            orientation == SplitOrientation::Horizontal
                ? Point{press_main, press_cross}
                : Point{press_cross, press_main};
        const Point root_press = split->point_to_root(press_local);

        // A click with a zero move.
        root.dispatch_mouse(
            mouse(MouseKind::Down, root_press.x, root_press.y,
                  MouseButton::Left));
        root.dispatch_mouse(mouse(MouseKind::Move, root_press.x, root_press.y));
        root.dispatch_mouse(
            mouse(MouseKind::Up, root_press.x, root_press.y,
                  MouseButton::Left));
        CHECK(callbacks == 0);
        CHECK(stored_of(split) == remembered);

        // There and back with fractional coordinates and a non-zero origin.
        const float direction = unit() < 0.5f ? -1.0f : 1.0f;
        const float drag_delta = direction * (15.0f + unit() * 130.0f);
        const Point away_local =
            orientation == SplitOrientation::Horizontal
                ? Point{press_local.x + drag_delta, press_local.y}
                : Point{press_local.x, press_local.y + drag_delta};
        const Point root_away = split->point_to_root(away_local);
        root.dispatch_mouse(
            mouse(MouseKind::Down, root_press.x, root_press.y,
                  MouseButton::Left));
        root.dispatch_mouse(
            mouse(MouseKind::Move, root_away.x, root_away.y));
        root.dispatch_mouse(mouse(MouseKind::Move, root_press.x, root_press.y));
        root.dispatch_mouse(
            mouse(MouseKind::Up, root_press.x, root_press.y,
                  MouseButton::Left));
        CHECK(callbacks == 0);
        CHECK(stored_of(split) == remembered);
      }
    }
  }
  set_ui_scale(old_scale);
}

uint32_t bl_pixel(const BLImageData& data, int x, int y) {
  const auto* row = static_cast<const uint8_t*>(data.pixel_data) +
                    static_cast<ptrdiff_t>(y) * data.stride;
  return reinterpret_cast<const uint32_t*>(row)[x];
}

uint64_t bl_checksum(Blend2DCanvas& canvas, int w, int h) {
  BLImageData data;
  bl_image_get_data(&canvas.image(), &data);
  uint64_t hash = 1469598103934665603ull;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      uint32_t px = bl_pixel(data, x, y);
      for (int b = 0; b < 4; ++b) {
        hash ^= (px >> (b * 8)) & 0xFFu;
        hash *= 1099511628211ull;
      }
    }
  }
  return hash;
}

void test_split_view_paint() {
  Theme::set_override(classic_modern_theme());
  const ThemeColors& tc = Theme::colors();
  auto packed = [](Color c) {
    return (static_cast<uint32_t>(c.a) << 24) |
           (static_cast<uint32_t>(c.r) << 16) |
           (static_cast<uint32_t>(c.g) << 8) | c.b;
  };
  const uint32_t chrome = packed(tc.chrome);
  const uint32_t edge = packed(tc.edge);
  const uint32_t accent = packed(tc.accent);

  auto paint = [&](RootView& root, Blend2DCanvas& canvas) {
    root.invalidate();
    canvas.begin_frame();
    root.dispatch_paint(canvas);
    canvas.end_frame();
  };

  // Horizontal split at logical 200x100, scale 2. Divider strip is logical
  // x 97..103, device x 194..206; the 1px idle line is device x 199..201.
  {
    RootView root;
    root.set_size({200, 100});
    auto* split = root.add_child(
        std::make_unique<SplitView>(SplitOrientation::Horizontal));
    split->set_bounds({0, 0, 200, 100});
    split->set_first(std::make_unique<View>());
    split->set_second(std::make_unique<View>());
    Blend2DCanvas canvas;
    CHECK(canvas.attach(400, 200, 2.0f));
    paint(root, canvas);
    BLImageData data;
    bl_image_get_data(&canvas.image(), &data);
    for (int x = 194; x < 206; ++x) {
      const uint32_t want = (x == 199 || x == 200) ? edge : chrome;
      CHECK(bl_pixel(data, x, 100) == want);
    }
    CHECK(bl_pixel(data, 193, 100) == 0xFF000000u);
    CHECK(bl_pixel(data, 206, 100) == 0xFF000000u);

    // Dragging widens the centered line to 2 logical px (device 198..202).
    Rect strip = split->divider_rect();
    root.dispatch_mouse(
        mouse(MouseKind::Down, strip.x + 3, 50, MouseButton::Left));
    paint(root, canvas);
    bl_image_get_data(&canvas.image(), &data);
    for (int x = 194; x < 206; ++x) {
      const uint32_t want = (x >= 198 && x < 202) ? accent : chrome;
      CHECK(bl_pixel(data, x, 100) == want);
    }
    root.dispatch_mouse(
        mouse(MouseKind::Up, strip.x + 3, 50, MouseButton::Left));
  }

  // Vertical split at logical 100x200, scale 2. Divider strip is logical
  // y 97..103, device y 194..206.
  {
    RootView root;
    root.set_size({100, 200});
    auto* split = root.add_child(
        std::make_unique<SplitView>(SplitOrientation::Vertical));
    split->set_bounds({0, 0, 100, 200});
    split->set_first(std::make_unique<View>());
    split->set_second(std::make_unique<View>());
    Blend2DCanvas canvas;
    CHECK(canvas.attach(200, 400, 2.0f));
    paint(root, canvas);
    BLImageData data;
    bl_image_get_data(&canvas.image(), &data);
    for (int y = 194; y < 206; ++y) {
      const uint32_t want = (y == 199 || y == 200) ? edge : chrome;
      CHECK(bl_pixel(data, 100, y) == want);
    }
    CHECK(bl_pixel(data, 100, 193) == 0xFF000000u);
    CHECK(bl_pixel(data, 100, 206) == 0xFF000000u);

    Rect strip = split->divider_rect();
    root.dispatch_mouse(
        mouse(MouseKind::Down, 50, strip.y + 3, MouseButton::Left));
    paint(root, canvas);
    bl_image_get_data(&canvas.image(), &data);
    for (int y = 194; y < 206; ++y) {
      const uint32_t want = (y >= 198 && y < 202) ? accent : chrome;
      CHECK(bl_pixel(data, 100, y) == want);
    }
    root.dispatch_mouse(
        mouse(MouseKind::Up, 50, strip.y + 3, MouseButton::Left));
  }
  Theme::clear_override();
}

void test_fractional_repaint_all_edges() {
  const Color white = Color::rgb(255, 255, 255);
  const Color black = Color::rgb(0, 0, 0);
  const Color red = Color::rgb(255, 0, 0);
  const Color blue = Color::rgb(0, 0, 255);
  for (float scale : {1.0f, 1.25f, 1.5f, 2.0f}) {
    const int pw = static_cast<int>(std::lround(400 * scale));
    const int ph = static_cast<int>(std::lround(160 * scale));
    RootView root;
    root.set_size({400, 160});
    auto* bg = root.add_child(std::make_unique<SolidFillView>(white));
    bg->set_bounds({0, 0, 400, 160});

    // Fractional origin and size; both painted right and bottom can snap
    // one device pixel past the logical edge.
    auto* box = root.add_child(std::make_unique<SolidFillView>(black));
    box->set_bounds({10.5f, 20.5f, 100.5f, 80.5f});

    // Nested fractional translations round down at each level; the leaf's
    // painted left and top can land left of its logical root edge.
    auto* w1 = root.add_child(std::make_unique<View>());
    w1->set_bounds({230.3f, 30.3f, 120.7f, 100.7f});
    auto* w2 = w1->add_child(std::make_unique<View>());
    w2->set_bounds({0.3f, 0.3f, 100.1f, 80.1f});
    auto* w3 = w2->add_child(std::make_unique<View>());
    w3->set_bounds({0.3f, 0.3f, 80.1f, 60.1f});
    auto* leaf = w3->add_child(std::make_unique<SolidFillView>(black));
    leaf->set_bounds({0.3f, 0.3f, 40.3f, 30.3f});

    Blend2DCanvas canvas;
    CHECK(canvas.attach(pw, ph, scale));
    auto paint = [&]() {
      canvas.begin_frame();
      root.dispatch_paint(canvas);
      canvas.end_frame();
    };
    auto pixels = [&]() {
      BLImageData data;
      bl_image_get_data(&canvas.image(), &data);
      std::vector<uint32_t> out;
      out.reserve(static_cast<size_t>(pw) * static_cast<size_t>(ph));
      for (int y = 0; y < ph; ++y)
        for (int x = 0; x < pw; ++x) out.push_back(bl_pixel(data, x, y));
      return out;
    };

    root.invalidate();
    paint();
    box->set_color(red);
    box->invalidate();
    leaf->set_color(blue);
    leaf->invalidate();
    paint();
    const auto partial = pixels();

    root.invalidate();
    paint();
    const auto full = pixels();
    CHECK(partial.size() == full.size());
    size_t mismatches = 0;
    for (size_t i = 0; i < partial.size() && i < full.size(); ++i)
      if (partial[i] != full[i]) ++mismatches;
    CHECK(mismatches == 0);
  }
}

void test_fractional_textarea_blur_repaint() {
  Theme::set_override(classic_modern_theme());
  for (float scale : {1.0f, 1.25f, 1.5f, 2.0f}) {
    RootView root;
    root.set_size({900, 240});
    auto* bg = root.add_child(
        std::make_unique<SolidFillView>(Color::rgb(255, 255, 255)));
    bg->set_bounds({0, 0, 900, 240});
    auto* split = root.add_child(
        std::make_unique<SplitView>(SplitOrientation::Horizontal));
    split->set_bounds({0, 0, 801, 240});
    split->set_first(std::make_unique<View>());
    auto* area = static_cast<TextArea*>(
        split->set_second(std::make_unique<TextArea>()));
    // 801 logical px minus the 6 px divider at ratio 0.5 lands at x 403.5
    // with a 397.5 px width: fractional on both edges.
    CHECK(area->bounds().x == 403.5f);
    CHECK(area->size().w == 397.5f);
    area->set_text("draft");

    const int pw = static_cast<int>(std::lround(900 * scale));
    const int ph = static_cast<int>(std::lround(240 * scale));
    Blend2DCanvas canvas;
    CHECK(canvas.attach(pw, ph, scale));
    auto paint = [&]() {
      canvas.begin_frame();
      root.dispatch_paint(canvas);
      canvas.end_frame();
    };
    auto pixels = [&]() {
      BLImageData data;
      bl_image_get_data(&canvas.image(), &data);
      std::vector<uint32_t> out;
      out.reserve(static_cast<size_t>(pw) * static_cast<size_t>(ph));
      for (int y = 0; y < ph; ++y)
        for (int x = 0; x < pw; ++x) out.push_back(bl_pixel(data, x, y));
      return out;
    };

    root.set_focus(area);
    root.invalidate();
    paint();
    root.set_focus(nullptr);
    paint();
    const auto partial = pixels();

    root.invalidate();
    paint();
    const auto full = pixels();
    size_t mismatches = 0;
    for (size_t i = 0; i < partial.size() && i < full.size(); ++i)
      if (partial[i] != full[i]) ++mismatches;
    CHECK(mismatches == 0);
  }
  Theme::clear_override();
}

void test_fractional_clip_edges() {
  Blend2DCanvas canvas;
  CHECK(canvas.attach(80, 100, 1.0f));
  canvas.begin_frame();
  canvas.fill_rect({0, 0, 80, 100}, colors::kWhite);
  canvas.push_clip({10.5f, 20.5f, 30.6f, 40.6f});
  canvas.fill_rect({0, 0, 80, 100}, colors::kBlack);
  canvas.pop_clip();
  canvas.end_frame();
  BLImageData data;
  bl_image_get_data(&canvas.image(), &data);
  // The fractional clip covers device x 10..42 and y 20..62: outward on
  // every edge, without painting past the ceil edge.
  CHECK(bl_pixel(data, 9, 30) == 0xFFFFFFFFu);
  CHECK(bl_pixel(data, 10, 30) == 0xFF000000u);
  CHECK(bl_pixel(data, 41, 30) == 0xFF000000u);
  CHECK(bl_pixel(data, 42, 30) == 0xFFFFFFFFu);
  CHECK(bl_pixel(data, 30, 19) == 0xFFFFFFFFu);
  CHECK(bl_pixel(data, 30, 20) == 0xFF000000u);
  CHECK(bl_pixel(data, 30, 61) == 0xFF000000u);
  CHECK(bl_pixel(data, 30, 62) == 0xFFFFFFFFu);

  // Canvas translations round per view as on master: x 10.5 -> device 11,
  // y 20.5 -> device 21, and the local clip spans x 11..42, y 21..62.
  canvas.begin_frame();
  canvas.fill_rect({0, 0, 80, 100}, colors::kWhite);
  canvas.save();
  canvas.translate({10.5f, 20.5f});
  canvas.push_clip({0, 0, 30.5f, 40.5f});
  canvas.fill_rect({-20, -20, 120, 140}, colors::kBlack);
  canvas.pop_clip();
  canvas.restore();
  canvas.end_frame();
  bl_image_get_data(&canvas.image(), &data);
  CHECK(bl_pixel(data, 10, 30) == 0xFFFFFFFFu);
  CHECK(bl_pixel(data, 11, 30) == 0xFF000000u);
  CHECK(bl_pixel(data, 41, 30) == 0xFF000000u);
  CHECK(bl_pixel(data, 42, 30) == 0xFFFFFFFFu);
  CHECK(bl_pixel(data, 30, 20) == 0xFFFFFFFFu);
  CHECK(bl_pixel(data, 30, 21) == 0xFF000000u);
  CHECK(bl_pixel(data, 30, 61) == 0xFF000000u);
  CHECK(bl_pixel(data, 30, 62) == 0xFFFFFFFFu);
}

class ChecksumListModel final : public ListView::Model {
 public:
  size_t row_count() const override { return 40; }
  float row_height(size_t i, float) const override {
    return 15.0f + static_cast<float>((i * 7) % 5) * 4.0f;
  }
  float estimated_row_height(size_t i, float width) const override {
    return row_height(i, width);
  }
  void bind_row(View& row, size_t i) override {
    static_cast<SolidFillView&>(row)
        .set_color(Color::rgb(static_cast<uint8_t>(40 + (i * 29) % 180),
                              static_cast<uint8_t>(80 + (i * 17) % 140),
                              static_cast<uint8_t>(120 + (i * 11) % 100)));
  }
};

uint64_t fractional_scene_checksum(float scale) {
  RootView root;
  root.set_size({400, 160});
  auto* bg = root.add_child(
      std::make_unique<SolidFillView>(Color::rgb(255, 255, 255)));
  bg->set_bounds({0, 0, 400, 160});
  auto* box = root.add_child(
      std::make_unique<SolidFillView>(Color::rgb(20, 120, 200)));
  box->set_bounds({10.5f, 20.5f, 100.5f, 80.5f});
  auto* w1 = root.add_child(std::make_unique<View>());
  w1->set_bounds({230.3f, 30.3f, 120.7f, 100.7f});
  auto* w2 = w1->add_child(std::make_unique<View>());
  w2->set_bounds({0.3f, 0.3f, 100.1f, 80.1f});
  auto* w3 = w2->add_child(std::make_unique<View>());
  w3->set_bounds({0.3f, 0.3f, 80.1f, 60.1f});
  auto* leaf = w3->add_child(
      std::make_unique<SolidFillView>(Color::rgb(200, 40, 40)));
  leaf->set_bounds({0.3f, 0.3f, 40.3f, 30.3f});

  const int pw = static_cast<int>(std::lround(400 * scale));
  const int ph = static_cast<int>(std::lround(160 * scale));
  Blend2DCanvas canvas;
  CHECK(canvas.attach(pw, ph, scale));
  root.invalidate();
  canvas.begin_frame();
  root.dispatch_paint(canvas);
  canvas.end_frame();
  return bl_checksum(canvas, pw, ph);
}

uint64_t split_odd_scene_checksum(float scale) {
  Theme::set_override(classic_modern_theme());
  RootView root;
  root.set_size({900, 240});
  auto* bg = root.add_child(
      std::make_unique<SolidFillView>(Color::rgb(255, 255, 255)));
  bg->set_bounds({0, 0, 900, 240});
  auto* split = root.add_child(
      std::make_unique<SplitView>(SplitOrientation::Horizontal));
  split->set_bounds({0, 0, 801, 240});
  auto* first = static_cast<SolidFillView*>(
      split->set_first(std::make_unique<SolidFillView>(
          Color::rgb(235, 230, 220))));
  first->set_color(Color::rgb(235, 230, 220));
  auto* second = static_cast<SolidFillView*>(
      split->set_second(std::make_unique<SolidFillView>(
          Color::rgb(30, 60, 120))));
  second->set_color(Color::rgb(30, 60, 120));

  const int pw = static_cast<int>(std::lround(900 * scale));
  const int ph = static_cast<int>(std::lround(240 * scale));
  Blend2DCanvas canvas;
  CHECK(canvas.attach(pw, ph, scale));
  root.invalidate();
  canvas.begin_frame();
  root.dispatch_paint(canvas);
  canvas.end_frame();
  uint64_t sum = bl_checksum(canvas, pw, ph);
  Theme::clear_override();
  return sum;
}

uint64_t scrolled_list_scene_checksum(float scale) {
  Theme::set_override(classic_modern_theme());
  RootView root;
  root.set_size({240, 140});
  auto* sv = root.add_child(std::make_unique<ScrollView>());
  sv->set_bounds({0, 0, 240, 140});
  auto* lv = static_cast<ListView*>(
      sv->set_contents(std::make_unique<ListView>()));
  ChecksumListModel model;
  lv->set_row_factory(
      [] { return std::make_unique<SolidFillView>(Color::rgb(0, 0, 0)); });
  lv->set_model(&model);
  sv->layout();
  sv->set_scroll_offset(137.5f);
  sv->layout();

  const int pw = static_cast<int>(std::lround(240 * scale));
  const int ph = static_cast<int>(std::lround(140 * scale));
  Blend2DCanvas canvas;
  CHECK(canvas.attach(pw, ph, scale));
  root.invalidate();
  canvas.begin_frame();
  root.dispatch_paint(canvas);
  canvas.end_frame();
  uint64_t sum = bl_checksum(canvas, pw, ph);
  Theme::clear_override();
  return sum;
}

void test_full_repaint_baseline() {
  const float old_scale = ui_scale();
  const float scales[] = {1.0f, 1.25f, 1.5f, 2.0f};
  // Checksums recorded from master 446bb00; painting must not change.
  const uint64_t fractional[] = {
      11896840132264457978ull, 13725772463733048323ull,
      7533040049387222186ull, 16911625028169758815ull};
  const uint64_t split_odd[] = {
      9900235047349696003ull, 11869761367343564203ull,
      16464822127995743027ull, 4227226382062371779ull};
  const uint64_t scrolled[] = {
      51934761631342761ull, 9662227036512326957ull,
      9508998233425470521ull, 15208771241554914249ull};
  for (size_t i = 0; i < 4; ++i) {
    const float scale = scales[i];
    CHECK(fractional_scene_checksum(scale) == fractional[i]);
    CHECK(split_odd_scene_checksum(scale) == split_odd[i]);
    CHECK(scrolled_list_scene_checksum(scale) == scrolled[i]);
  }
  set_ui_scale(old_scale);
}

void test_damage_maps_view_rounding() {
  const float old_scale = ui_scale();
  for (float scale : {1.0f, 1.25f, 1.5f, 2.0f}) {
    Blend2DCanvas canvas;
    CHECK(canvas.attach(static_cast<int>(std::lround(400 * scale)),
                        static_cast<int>(std::lround(240 * scale)), scale));
    auto prime = [&](RootView& root) {
      root.invalidate();
      canvas.begin_frame();
      root.dispatch_paint(canvas);
      canvas.end_frame();
    };
    // Direct fractional view.
    {
      RootView root;
      root.set_size({400, 240});
      auto* box = root.add_child(
          std::make_unique<SolidFillView>(Color::rgb(0, 0, 0)));
      box->set_bounds({10.5f, 20.5f, 100.5f, 80.5f});
      prime(root);
      box->invalidate();
      const Damage d = root.take_damage();
      CHECK(!d.full && d.rects.size() == 1);
      if (d.rects.size() == 1) {
        const double tx = std::round(scale * 10.5);
        const double ty = std::round(scale * 20.5);
        const double x1 = std::ceil(tx + scale * 100.5);
        const double y1 = std::ceil(ty + scale * 80.5);
        const Rect& r = d.rects[0];
        CHECK(r.x == tx && r.y == ty);
        CHECK(r.right() == x1 && r.bottom() == y1);
        const double ideal_x0 = std::floor(scale * 10.5);
        const double ideal_y0 = std::floor(scale * 20.5);
        const double ideal_x1 = std::ceil(scale * (10.5 + 100.5));
        const double ideal_y1 = std::ceil(scale * (20.5 + 80.5));
        CHECK(std::max(0.0, ideal_x0 - r.x) <= 1.0);
        CHECK(std::max(0.0, ideal_y0 - r.y) <= 1.0);
        CHECK(std::max(0.0, r.right() - ideal_x1) <= 1.0);
        CHECK(std::max(0.0, r.bottom() - ideal_y1) <= 1.0);
      }
    }
    // Nested fractional chain: each level uses the same rounded translate
    // as painting, and damage grows at most one device pixel per level.
    for (int levels = 1; levels <= 4; ++levels) {
      RootView root;
      root.set_size({400, 240});
      View* parent = nullptr;
      double tx = 0.0;
      double ty = 0.0;
      double logical_x = 0.0;
      double logical_y = 0.0;
      for (int level = 0; level < levels; ++level) {
        const bool leaf = level == levels - 1;
        const float bx = level == 0 ? 10.5f : 0.3f;
        const float by = level == 0 ? 20.5f : 0.3f;
        const float bw = leaf ? 40.3f : 120.1f;
        const float bh = leaf ? 30.3f : 100.1f;
        std::unique_ptr<SolidFillView> view =
            std::make_unique<SolidFillView>(Color::rgb(10, 20, 30));
        View* raw = view.get();
        if (parent)
          parent->add_child(std::move(view));
        else
          root.add_child(std::move(view));
        raw->set_bounds({bx, by, bw, bh});
        tx += std::round(scale * bx);
        ty += std::round(scale * by);
        logical_x += bx;
        logical_y += by;
        parent = raw;
      }
      prime(root);
      parent->invalidate();
      const Damage d = root.take_damage();
      CHECK(!d.full && d.rects.size() == 1);
      if (d.rects.size() == 1) {
        const double x1 = std::ceil(tx + scale * 40.3);
        const double y1 = std::ceil(ty + scale * 30.3);
        const Rect& r = d.rects[0];
        CHECK(r.x == tx && r.y == ty);
        CHECK(r.right() == x1 && r.bottom() == y1);
        const double ideal_x0 = std::floor(scale * logical_x);
        const double ideal_y0 = std::floor(scale * logical_y);
        const double ideal_x1 =
            std::ceil(scale * (logical_x + 40.3));
        const double ideal_y1 =
            std::ceil(scale * (logical_y + 30.3));
        CHECK(std::max(0.0, ideal_x0 - r.x) <= levels);
        CHECK(std::max(0.0, ideal_y0 - r.y) <= levels);
        CHECK(std::max(0.0, r.right() - ideal_x1) <= levels);
        CHECK(std::max(0.0, r.bottom() - ideal_y1) <= levels);
      }
    }
    // Root-coordinate invalidation maps through the same device scale.
    {
      RootView root;
      root.set_size({400, 240});
      prime(root);
      root.invalidate_rect({10.25f, 20.25f, 30.5f, 40.5f});
      const Damage d = root.take_damage();
      CHECK(!d.full && d.rects.size() == 1);
      if (d.rects.size() == 1) {
        const Rect& r = d.rects[0];
        CHECK(r.x == std::floor(scale * 10.25));
        CHECK(r.y == std::floor(scale * 20.25));
        CHECK(r.right() == std::ceil(scale * (10.25 + 30.5)));
        CHECK(r.bottom() == std::ceil(scale * (20.25 + 40.5)));
      }
    }
  }
  set_ui_scale(old_scale);
}

void test_damage_scale_is_per_paint() {
  const float old_scale = ui_scale();
  auto pixels = [](Blend2DCanvas& canvas, int w, int h) {
    BLImageData data;
    bl_image_get_data(&canvas.image(), &data);
    std::vector<uint32_t> out;
    out.reserve(static_cast<size_t>(w) * static_cast<size_t>(h));
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) out.push_back(bl_pixel(data, x, y));
    return out;
  };
  auto same = [](const std::vector<uint32_t>& a,
                 const std::vector<uint32_t>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
      if (a[i] != b[i]) return false;
    return true;
  };
  auto paint = [](RootView& root, Blend2DCanvas& canvas, int w, int h,
                  float scale) {
    canvas.attach(w, h, scale);
    canvas.begin_frame();
    root.dispatch_paint(canvas);
    canvas.end_frame();
  };

  // Two Roots keep their own damage scale while the other paints between
  // an invalidation and its repaint.
  {
    RootView first;
    first.set_size({200, 120});
    auto* first_bg = first.add_child(
        std::make_unique<SolidFillView>(Color::rgb(255, 255, 255)));
    first_bg->set_bounds({0, 0, 200, 120});
    auto* first_box = first.add_child(
        std::make_unique<SolidFillView>(Color::rgb(10, 20, 30)));
    first_box->set_bounds({10.5f, 20.5f, 100.5f, 80.5f});

    RootView second;
    second.set_size({120, 80});
    auto* second_bg = second.add_child(
        std::make_unique<SolidFillView>(Color::rgb(255, 255, 255)));
    second_bg->set_bounds({0, 0, 120, 80});
    auto* second_box = second.add_child(
        std::make_unique<SolidFillView>(Color::rgb(200, 100, 50)));
    second_box->set_bounds({5.5f, 7.5f, 60.5f, 40.5f});

    const float first_scale = 1.25f;
    const float second_scale = 1.75f;
    const int fw = 250, fh = 150, sw = 210, sh = 140;
    Blend2DCanvas first_canvas;
    Blend2DCanvas second_canvas;
    first.invalidate();
    paint(first, first_canvas, fw, fh, first_scale);
    second.invalidate();
    paint(second, second_canvas, sw, sh, second_scale);

    for (int step = 0; step < 4; ++step) {
      const Color first_color =
          step % 2 ? Color::rgb(220, 30, 60) : Color::rgb(20, 170, 90);
      const Color second_color =
          step % 2 ? Color::rgb(70, 80, 220) : Color::rgb(230, 190, 20);

      // Paint the other window last so the global scale belongs to it.
      paint(second, second_canvas, sw, sh, second_scale);
      first_box->set_color(first_color);
      first_box->invalidate();
      paint(first, first_canvas, fw, fh, first_scale);
      const auto first_partial = pixels(first_canvas, fw, fh);
      first.invalidate();
      paint(first, first_canvas, fw, fh, first_scale);
      const auto first_full = pixels(first_canvas, fw, fh);
      CHECK(same(first_partial, first_full));

      paint(first, first_canvas, fw, fh, first_scale);
      second_box->set_color(second_color);
      second_box->invalidate();
      paint(second, second_canvas, sw, sh, second_scale);
      const auto second_partial = pixels(second_canvas, sw, sh);
      second.invalidate();
      paint(second, second_canvas, sw, sh, second_scale);
      const auto second_full = pixels(second_canvas, sw, sh);
      CHECK(same(second_partial, second_full));
    }
  }

  // A scale change on the same Root between two paints forces a full
  // repaint instead of reusing damage from the old scale.
  {
    RootView root;
    root.set_size({200, 120});
    auto* bg = root.add_child(
        std::make_unique<SolidFillView>(Color::rgb(255, 255, 255)));
    bg->set_bounds({0, 0, 200, 120});
    auto* box = root.add_child(
        std::make_unique<SolidFillView>(Color::rgb(10, 20, 30)));
    box->set_bounds({10.5f, 20.5f, 100.5f, 80.5f});
    Blend2DCanvas canvas;
    root.invalidate();
    paint(root, canvas, 250, 150, 1.25f);
    box->set_color(Color::rgb(220, 30, 60));
    box->invalidate();
    paint(root, canvas, 350, 210, 1.75f);
    const auto partial = pixels(canvas, 350, 210);
    root.invalidate();
    paint(root, canvas, 350, 210, 1.75f);
    const auto full = pixels(canvas, 350, 210);
    CHECK(same(partial, full));

    // After the scale change settles, later partial repaints use the new
    // scale.
    box->set_color(Color::rgb(30, 180, 120));
    box->invalidate();
    paint(root, canvas, 350, 210, 1.75f);
    const auto partial2 = pixels(canvas, 350, 210);
    root.invalidate();
    paint(root, canvas, 350, 210, 1.75f);
    const auto full2 = pixels(canvas, 350, 210);
    CHECK(same(partial2, full2));
  }
  set_ui_scale(old_scale);
}

void test_image_decode() {
  auto img = Image::decode(kTinyPng, sizeof(kTinyPng));
  CHECK(img != nullptr);
  if (!img) return;
  CHECK(!img->empty());
  CHECK(img->size().w == 2 && img->size().h == 2);
  const std::vector<uint8_t> rgba = img->rgba();
  CHECK(rgba.size() == 16);
  for (size_t i = 0; i + 3 < rgba.size(); i += 4) {
    CHECK(rgba[i + 0] == 255 && rgba[i + 1] == 0 && rgba[i + 2] == 0 &&
          rgba[i + 3] == 255);
  }
  // Garbage does not decode.
  const char junk[] = "not an image at all";
  CHECK(Image::decode(junk, sizeof(junk)) == nullptr);
}

void test_image_from_rgba() {
  const uint8_t pixels[] = {
      255, 0,   0,   255,  // opaque red
      0,   255, 0,   128,  // half-alpha green
      0,   0,   255, 0,    // fully transparent
      10,  20,  30,  255,  // opaque dark
  };
  auto img = Image::from_rgba(pixels, 2, 2);
  CHECK(img != nullptr);
  if (!img) return;
  CHECK(!img->empty());
  CHECK(img->size().w == 2 && img->size().h == 2);
  const std::vector<uint8_t> rgba = img->rgba();
  CHECK(rgba.size() == 16);
  CHECK(rgba[0] == 255 && rgba[1] == 0 && rgba[2] == 0 && rgba[3] == 255);
  CHECK(rgba[4] == 0 && rgba[5] == 255 && rgba[6] == 0 && rgba[7] == 128);
  CHECK(rgba[8] == 0 && rgba[9] == 0 && rgba[10] == 0 && rgba[11] == 0);
  CHECK(rgba[12] == 10 && rgba[13] == 20 && rgba[14] == 30 &&
        rgba[15] == 255);
  CHECK(Image::from_rgba(nullptr, 2, 2) == nullptr);
  CHECK(Image::from_rgba(pixels, 0, 2) == nullptr);
  CHECK(Image::from_rgba(pixels, 2, 2, 4) == nullptr);
  // Padded source rows are honored.
  const uint8_t padded[] = {
      1, 2, 3, 255, 0, 0, 0, 0,
      4, 5, 6, 255, 0, 0, 0, 0,
  };
  auto stride_img = Image::from_rgba(padded, 1, 2, 8);
  CHECK(stride_img != nullptr);
  if (stride_img) {
    const auto out = stride_img->rgba();
    CHECK(out.size() == 8);
    CHECK(out[0] == 1 && out[1] == 2 && out[2] == 3 && out[3] == 255);
    CHECK(out[4] == 4 && out[5] == 5 && out[6] == 6 && out[7] == 255);
  }
}

void test_native_folder_icon_loader() {
  auto native = platform::load_folder_icon(16, false);
#if defined(_WIN32) || defined(__APPLE__) || defined(__HAIKU__)
  CHECK(native != nullptr && !native->empty());
#else
  CHECK(native == nullptr || !native->empty());
#endif
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(__HAIKU__)
  namespace fs = std::filesystem;
  const fs::path root = fs::current_path() / "kumikokit-icon-test-data";
  std::error_code ec;
  fs::remove_all(root, ec);
  const fs::path theme_dir = root / "icons" / "kumikokit-test";
  const fs::path places = theme_dir / "32x32" / "places";
  fs::create_directories(places, ec);
  CHECK(!ec);
  for (const char* name : {"folder.png", "folder-open.png"}) {
    std::ofstream out(places / name, std::ios::binary);
    out.write(reinterpret_cast<const char*>(kTinyPng), sizeof(kTinyPng));
    CHECK(out.good());
  }
  const char* previous_home = std::getenv("XDG_DATA_HOME");
  const std::string saved = previous_home ? previous_home : "";
  const bool had_previous = previous_home != nullptr;
  const char* previous_theme = std::getenv("KUMIKOKIT_ICON_THEME");
  const std::string saved_theme = previous_theme ? previous_theme : "";
  const bool had_theme = previous_theme != nullptr;
  setenv("XDG_DATA_HOME", root.c_str(), 1);
  setenv("KUMIKOKIT_ICON_THEME", "kumikokit-test", 1);
  auto closed = platform::load_folder_icon(16, false);
  CHECK(closed != nullptr && closed->size().w == 2 && closed->size().h == 2);
  auto open = platform::load_folder_icon(16, true);
  CHECK(open != nullptr);
  auto too_large = platform::load_folder_icon(48, false);
  CHECK(too_large == nullptr || too_large->size().w >= 48);
  unsetenv("KUMIKOKIT_ICON_THEME");
  platform::set_freedesktop_icon_theme("kumikokit-test");
  auto themed = platform::load_folder_icon(16, false);
  CHECK(themed != nullptr && themed->size().w == 2 && themed->size().h == 2);
  platform::set_freedesktop_icon_theme("");
  if (had_previous)
    setenv("XDG_DATA_HOME", saved.c_str(), 1);
  else
    unsetenv("XDG_DATA_HOME");
  if (had_theme)
    setenv("KUMIKOKIT_ICON_THEME", saved_theme.c_str(), 1);
  else
    unsetenv("KUMIKOKIT_ICON_THEME");
  fs::remove_all(root, ec);
#endif
}

void test_xsettings_icon_theme_parser() {
  auto append_u16 = [](std::vector<uint8_t>& out, bool lsb, uint16_t v) {
    if (lsb) {
      out.push_back(static_cast<uint8_t>(v & 0xFF));
      out.push_back(static_cast<uint8_t>(v >> 8));
    } else {
      out.push_back(static_cast<uint8_t>(v >> 8));
      out.push_back(static_cast<uint8_t>(v & 0xFF));
    }
  };
  auto append_u32 = [](std::vector<uint8_t>& out, bool lsb, uint32_t v) {
    if (lsb) {
      for (int i = 0; i < 4; ++i) out.push_back((v >> (8 * i)) & 0xFF);
    } else {
      for (int i = 3; i >= 0; --i) out.push_back((v >> (8 * i)) & 0xFF);
    }
  };
  auto make_blob = [&](bool lsb, const std::string& theme) {
    std::vector<uint8_t> out;
    out.push_back(lsb ? 0 : 1);
    out.insert(out.end(), 3, 0);
    append_u32(out, lsb, 42);  // serial
    append_u32(out, lsb, 2);   // settings count
    auto add = [&](uint8_t type, const std::string& name,
                   const std::string& value) {
      out.push_back(type);
      out.push_back(0);
      append_u16(out, lsb, static_cast<uint16_t>(name.size()));
      out.insert(out.end(), name.begin(), name.end());
      while (out.size() % 4 != 0) out.push_back(0);
      if (type == 1) {
        append_u32(out, lsb, static_cast<uint32_t>(value.size()));
        out.insert(out.end(), value.begin(), value.end());
      } else {
        append_u32(out, lsb, static_cast<uint32_t>(value.size()));
      }
      while (out.size() % 4 != 0) out.push_back(0);
    };
    add(0, "Net/EnableEventSounds", "");
    add(1, "Net/IconThemeName", theme);
    return out;
  };
  for (bool lsb : {true, false}) {
    auto blob = make_blob(lsb, "Papirus");
    std::string theme;
    CHECK(xsettings::parse_icon_theme(blob.data(), blob.size(), &theme));
    CHECK(theme == "Papirus");
    if (blob.size() > 14) {
      std::string truncated;
      CHECK(!xsettings::parse_icon_theme(blob.data(), blob.size() - 5,
                                         &truncated));
    }
  }
}

void test_xsettings_double_click_parser() {
  auto append_u16 = [](std::vector<uint8_t>& out, bool lsb, uint16_t v) {
    if (lsb) {
      out.push_back(static_cast<uint8_t>(v & 0xFF));
      out.push_back(static_cast<uint8_t>(v >> 8));
    } else {
      out.push_back(static_cast<uint8_t>(v >> 8));
      out.push_back(static_cast<uint8_t>(v & 0xFF));
    }
  };
  auto append_u32 = [](std::vector<uint8_t>& out, bool lsb, uint32_t v) {
    if (lsb) {
      for (int i = 0; i < 4; ++i) out.push_back((v >> (8 * i)) & 0xFF);
    } else {
      for (int i = 3; i >= 0; --i) out.push_back((v >> (8 * i)) & 0xFF);
    }
  };
  auto pad = [](std::vector<uint8_t>& out) {
    while (out.size() % 4 != 0) out.push_back(0);
  };
  auto make_blob = [&](bool lsb, bool with_values, int32_t time_ms,
                       int32_t distance) {
    std::vector<uint8_t> out;
    out.push_back(lsb ? 0 : 1);
    out.insert(out.end(), 3, 0);
    append_u32(out, lsb, 9);  // serial
    append_u32(out, lsb, with_values ? 3 : 1);
    auto add_name = [&](uint8_t type, const std::string& name) {
      out.push_back(type);
      out.push_back(0);
      append_u16(out, lsb, static_cast<uint16_t>(name.size()));
      out.insert(out.end(), name.begin(), name.end());
      pad(out);
    };
    // Icon theme string.
    add_name(1, "Net/IconThemeName");
    const std::string theme = "Adwaita";
    append_u32(out, lsb, static_cast<uint32_t>(theme.size()));
    out.insert(out.end(), theme.begin(), theme.end());
    pad(out);
    if (with_values) {
      // Type 0 is a signed 32-bit integer.
      add_name(0, "Net/DoubleClickTime");
      append_u32(out, lsb, static_cast<uint32_t>(time_ms));
      add_name(0, "Net/DoubleClickDistance");
      append_u32(out, lsb, static_cast<uint32_t>(distance));
    }
    return out;
  };
  struct Entry {
    uint8_t type;
    std::string name;
    int32_t integer = 0;
    std::string text;
  };
  auto make_entries = [&](bool lsb, const std::vector<Entry>& entries) {
    std::vector<uint8_t> out;
    out.push_back(lsb ? 0 : 1);
    out.insert(out.end(), 3, 0);
    append_u32(out, lsb, 10);  // serial
    append_u32(out, lsb, static_cast<uint32_t>(entries.size()));
    for (const Entry& entry : entries) {
      out.push_back(entry.type);
      out.push_back(0);
      append_u16(out, lsb, static_cast<uint16_t>(entry.name.size()));
      out.insert(out.end(), entry.name.begin(), entry.name.end());
      pad(out);
      if (entry.type == 1) {
        append_u32(out, lsb, static_cast<uint32_t>(entry.text.size()));
        out.insert(out.end(), entry.text.begin(), entry.text.end());
        pad(out);
      } else {
        append_u32(out, lsb, static_cast<uint32_t>(entry.integer));
      }
    }
    return out;
  };
  auto write_count = [&](std::vector<uint8_t>& out, bool lsb, uint32_t count) {
    for (int i = 0; i < 4; ++i) {
      const uint32_t shift = lsb ? 8u * i : 8u * (3 - i);
      out[8 + i] = static_cast<uint8_t>((count >> shift) & 0xFF);
    }
  };

  for (bool lsb : {true, false}) {
    const auto blob = make_blob(lsb, true, 360, 7);
    xsettings::Settings settings;
    CHECK(xsettings::parse_settings(blob.data(), blob.size(), &settings));
    CHECK(settings.icon_theme == "Adwaita");
    CHECK(settings.has_double_click_time &&
          settings.double_click_time_ms == 360);
    CHECK(settings.has_double_click_distance &&
          settings.double_click_distance == 7);
    std::string theme;
    CHECK(xsettings::parse_icon_theme(blob.data(), blob.size(), &theme));
    CHECK(theme == "Adwaita");

    const auto absent = make_blob(lsb, false, 0, 0);
    xsettings::Settings defaults;
    CHECK(xsettings::parse_settings(absent.data(), absent.size(),
                                    &defaults));
    CHECK(defaults.icon_theme == "Adwaita");
    CHECK(!defaults.has_double_click_time);
    CHECK(!defaults.has_double_click_distance);

    const auto negative = make_blob(lsb, true, -5, -1);
    xsettings::Settings ignored;
    CHECK(xsettings::parse_settings(negative.data(), negative.size(),
                                    &ignored));
    CHECK(!ignored.has_double_click_time);
    CHECK(!ignored.has_double_click_distance);

    xsettings::Settings truncated;
    CHECK(!xsettings::parse_settings(blob.data(), blob.size() - 3,
                                     &truncated));
    CHECK(!xsettings::parse_settings(blob.data(), 11, &truncated));
    std::vector<uint8_t> malformed = blob;
    malformed[0] = 2;
    CHECK(!xsettings::parse_settings(malformed.data(), malformed.size(),
                                     &truncated));

    // An empty icon theme stays independent of the double click settings.
    const auto empty_theme = make_entries(
        lsb,
        {{1, "Net/IconThemeName", 0, ""},
         {0, "Net/DoubleClickTime", 360, ""},
         {0, "Net/DoubleClickDistance", 7, ""}});
    xsettings::Settings no_theme;
    CHECK(xsettings::parse_settings(empty_theme.data(), empty_theme.size(),
                                    &no_theme));
    CHECK(no_theme.icon_theme.empty());
    CHECK(no_theme.has_double_click_time &&
          no_theme.double_click_time_ms == 360);
    CHECK(no_theme.has_double_click_distance &&
          no_theme.double_click_distance == 7);
    std::string untouched = "Old";
    CHECK(!xsettings::parse_icon_theme(empty_theme.data(), empty_theme.size(),
                                       &untouched));
    CHECK(untouched == "Old");

    // A later truncated entry keeps the settings already read.
    auto partial = make_entries(
        lsb, {{1, "Net/IconThemeName", 0, "Adwaita"},
              {0, "Net/DoubleClickTime", 360, ""}});
    write_count(partial, lsb, 3);
    xsettings::Settings partial_settings;
    CHECK(!xsettings::parse_settings(partial.data(), partial.size(),
                                     &partial_settings));
    CHECK(partial_settings.icon_theme == "Adwaita");
    CHECK(partial_settings.has_double_click_time &&
          partial_settings.double_click_time_ms == 360);
    CHECK(!partial_settings.has_double_click_distance);
    std::string partial_theme;
    CHECK(!xsettings::parse_icon_theme(partial.data(), partial.size(),
                                       &partial_theme));
    CHECK(partial_theme == "Adwaita");

    // A later unknown entry also keeps the earlier theme and settings.
    const auto bad_entry = make_entries(
        lsb, {{1, "Net/IconThemeName", 0, "Adwaita"},
              {0, "Net/DoubleClickTime", 360, ""},
              {9, "Bad/Type", 0, ""}});
    xsettings::Settings bad_settings;
    CHECK(!xsettings::parse_settings(bad_entry.data(), bad_entry.size(),
                                     &bad_settings));
    CHECK(bad_settings.icon_theme == "Adwaita");
    CHECK(bad_settings.has_double_click_time &&
          bad_settings.double_click_time_ms == 360);
    std::string bad_theme;
    CHECK(!xsettings::parse_icon_theme(bad_entry.data(), bad_entry.size(),
                                       &bad_theme));
    CHECK(bad_theme == "Adwaita");
  }
}

void test_image_view() {
  RootView root;
  root.set_size({100, 100});
  auto* iv = root.add_child(std::make_unique<ImageView>());
  iv->set_bounds({0, 0, 100, 100});
  // No image: nothing drawn, zero preferred height.
  NullCanvas c0;
  iv->on_paint(c0);
  CHECK(c0.images == 0);
  CHECK(iv->preferred_height_for_width(100) == 0);

  auto img = Image::decode(kTinyPng, sizeof(kTinyPng));
  CHECK(img != nullptr);
  if (!img) return;
  iv->set_image(img);
  // Square image in a square view: fills exactly.
  NullCanvas c1;
  iv->on_paint(c1);
  CHECK(c1.images == 1);
  const Rect d1 = c1.last_image_dest;
  CHECK(d1.x == 0 && d1.y == 0 && d1.w == 100 && d1.h == 100);
  const Size natural = iv->natural_size();
  CHECK(natural.w == 2 && natural.h == 2);
  CHECK(iv->preferred_height_for_width(50) == 50);

  // Tall view: letterboxed top/bottom, centered.
  iv->set_bounds({0, 0, 100, 200});
  NullCanvas c2;
  iv->on_paint(c2);
  const Rect d2 = c2.last_image_dest;
  CHECK(d2.x == 0 && d2.y == 50 && d2.w == 100 && d2.h == 100);
  // Alt text drives a11y exposure.
  CHECK(!iv->a11y_exposed());
  iv->set_alt_text("red square");
  CHECK(iv->a11y_exposed() && iv->a11y_name() == "red square");
}

// --- M8.3: Label ------------------------------------------------------------

void test_label() {
  Label label("hello");
  const FontSpec mono{13, false, true};
  label.set_font(mono);
  Size natural = label.preferred_size();
  CHECK(natural.w == measure_ui_text("hello", mono));
  CHECK(natural.h == ui_line_height(mono));
  CHECK(label.preferred_height_for_width(5) == natural.h);  // no wrap

  label.set_wrap(true);
  const float w0 = measure_ui_text("x", mono);
  label.set_text(std::string(50, 'x'));
  const float label_h = label.preferred_height_for_width(w0 * 10 + 1);
  CHECK(label_h > natural.h * 5 - 0.5f && label_h < natural.h * 5 + 0.5f);
  CHECK(label.a11y_name().size() == 50);
}

// --- M8.8 dialogs ---------------------------------------------------------

void test_dialog_modal() {
  RootView root;
  root.set_bounds({0, 0, 400, 300});
  auto* probe = root.add_child(std::make_unique<ClickProbe>());
  probe->set_bounds({0, 0, 400, 300});
  auto* field = root.add_child(std::make_unique<TextField>());
  field->set_bounds({10, 10, 120, 24});
  root.set_focus(field);
  CHECK(root.focused() == field);

  // Dialog with two buttons, centered.
  auto panel = std::make_unique<View>();
  auto* ok = new Button("OK");
  auto* cancel = new Button("Cancel");
  ok->set_bounds({10, 10, 60, 24});
  cancel->set_bounds({80, 10, 60, 24});
  panel->add_child(std::unique_ptr<View>(ok));
  panel->add_child(std::unique_ptr<View>(cancel));
  bool closed = false;
  DialogLayer* layer =
      DialogLayer::show(root, std::move(panel), {{200, 100}, true},
                        [&closed] { closed = true; });
  CHECK(layer->size().w == 400 && layer->size().h == 300);
  // Panel centered: (400-200)/2=100, (300-100)/2=100.
  CHECK(std::abs(layer->panel()->bounds().x - 100) < 0.01f &&
              std::abs(layer->panel()->bounds().y - 100) < 0.01f);
  // Focus trapped inside the dialog; landed on the first button.
  CHECK(root.focus_trap() == layer);
  CHECK(root.focused() == ok);

  // Resizing the root keeps the modal layer covering the client area and
  // recenters its panel.
  root.set_size({600, 500});
  CHECK(std::abs(layer->size().w - 600) < 0.01f &&
        std::abs(layer->size().h - 500) < 0.01f);
  CHECK(std::abs(layer->panel()->bounds().x - 200) < 0.01f &&
        std::abs(layer->panel()->bounds().y - 200) < 0.01f);

  // Outside click is blocked: the probe sees nothing, dialog stays.
  root.dispatch_mouse({MouseKind::Down, {20, 250}, MouseButton::Left});
  root.dispatch_mouse({MouseKind::Up, {20, 250}, MouseButton::Left});
  CHECK(probe->downs == 0);
  CHECK(!closed);
  CHECK(root.focused() == ok);  // focus not disturbed

  // Tab cycles within the dialog only.
  root.dispatch_key({KeyKind::Down, 0, kKeyTab});
  CHECK(root.focused() == cancel);
  root.dispatch_key({KeyKind::Down, 0, kKeyTab});
  CHECK(root.focused() == ok);

  // Escape closes (cancellable), restores focus, clears the trap.
  root.dispatch_key({KeyKind::Down, 0, kKeyEscape});
  CHECK(closed);
  CHECK(root.focus_trap() == nullptr);
  CHECK(root.focused() == field);

  // Non-cancellable dialog ignores Escape.
  layer = DialogLayer::show(root, std::make_unique<View>(), {{100, 60}, false});
  root.dispatch_key({KeyKind::Down, 0, kKeyEscape});
  CHECK(root.focus_trap() == layer);
  layer->close();
}

void test_tree_row_style() {
  bool original = tree::connections_enabled();
  TreeStyle original_style = tree::style();
  tree::set_connections_enabled(true);
  tree::reset_style();
  CHECK(tree::connections_enabled());
  CHECK(std::abs(tree::row_height() - 28.0f) < 0.01f);
  CHECK(std::abs(tree::column_center_x(0) - 26.0f) < 0.01f);
  CHECK(std::abs(tree::column_center_x(1) - 44.0f) < 0.01f);
  CHECK(std::abs(tree::icon_left(0) - 40.0f) < 0.01f);
  CHECK(std::abs(tree::label_left(0) - 64.0f) < 0.01f);

  class ProbeCanvas final : public Canvas {
   public:
    using Canvas::draw_text;
    using Canvas::line_height;
    using Canvas::measure_text;
    int small_rounds = 0, boxes = 0, strokes = 0;
    std::vector<Rect> rects;
    void fill_rect(const Rect& r, Color) override { rects.push_back(r); }
    void stroke_rect(const Rect&, Color, float) override {}
    void fill_rounded_rect(const Rect&, float radius, Color) override {
      if (radius <= 1.0f)
        ++small_rounds;
      else
        ++boxes;
    }
    void stroke_line(Point, Point, Color, float) override { ++strokes; }
    void draw_text(std::string_view, Point, const FontSpec&,
                   Color) override {}
    float measure_text(std::string_view s, const FontSpec& font) override {
      return s.size() * font.size * 0.5f;
    }
    float line_height(const FontSpec& font) override { return font.size * 1.2f; }
    void draw_image(const Image&, const Rect&) override {}
    void push_clip(const Rect&) override {}
    void pop_clip() override {}
    void save() override {}
    void restore() override {}
    void translate(Point) override {}
  };

  auto has_dot = [](const ProbeCanvas& canvas, float x, float y) {
    for (const Rect& r : canvas.rects) {
      if (r.x == x && r.y == y && r.w == 1.0f && r.h == 1.0f)
        return true;
    }
    return false;
  };

  TreeRowInfo info;
  info.depth = 2;
  info.is_folder = true;
  info.expanded = true;
  info.has_next_sibling = true;
  info.connector_mask = 1u;
  const Rect row{0, 0, 320, 28};

  ProbeCanvas modern;
  tree::paint_row_background(modern, row, true, false);
  tree::paint_connectors(modern, row, info);
  tree::paint_expander(modern, row, info, false);
  tree::paint_folder_icon(modern, {58, 6}, true, false);
  tree::paint_key_icon(modern, {58, 6}, true);
  CHECK(modern.boxes > 0);
  CHECK(modern.small_rounds > 0);  // connector dots and glyph bars
  CHECK(modern.strokes > 0);        // key glyph

  tree::set_style(tree::sharp_classic_style());
  CHECK(std::abs(tree::row_height() - 24.0f) < 0.01f);
  CHECK(std::abs(tree::column_center_x(0) - 26.0f) < 0.01f);
  CHECK(std::abs(tree::column_center_x(1) - 44.0f) < 0.01f);
  CHECK(std::abs(tree::expander_size() - 11.0f) < 0.01f);
  CHECK(std::abs(tree::icon_left(0) - 40.0f) < 0.01f);
  CHECK(std::abs(tree::label_left(0) - 64.0f) < 0.01f);

  const Rect sharp_row{0, 0, 320, 24};
  TreeRowInfo nested;
  nested.depth = 1;
  nested.is_folder = true;
  nested.expanded = true;
  ProbeCanvas sharp_nested;
  tree::paint_connectors(sharp_nested, sharp_row, nested);
  CHECK(has_dot(sharp_nested, 28, 11));  // parent elbow
  CHECK(has_dot(sharp_nested, 50, 11));  // box-to-icon connector starts
  CHECK(has_dot(sharp_nested, 56, 11));  // reaches the icon
  CHECK(has_dot(sharp_nested, 44, 17));  // expanded trunk leaves box bottom

  TreeRowInfo top;
  top.depth = 0;
  top.is_folder = true;
  top.expanded = true;
  ProbeCanvas sharp_top;
  tree::paint_connectors(sharp_top, sharp_row, top);
  CHECK(has_dot(sharp_top, 32, 11));
  CHECK(has_dot(sharp_top, 38, 11));
  CHECK(has_dot(sharp_top, 26, 17));

  ProbeCanvas sharp_box;
  tree::paint_expander(sharp_box, sharp_row, top, false);
  CHECK(sharp_box.small_rounds == 0);
  CHECK(sharp_box.boxes == 0);
  CHECK(sharp_box.rects.size() >= 3);  // border, fill and minus glyph bar

  class ProbeProvider final : public TreeIconProvider {
   public:
    mutable int folders = 0, keys = 0, servers = 0;
    mutable bool saw_expanded = false;
    bool paint_folder(Canvas&, Point, float size, bool, bool expanded,
                      bool) const override {
      ++folders;
      saw_expanded = expanded;
      return size == 16.0f;
    }
    bool paint_key(Canvas&, Point, float, bool) const override {
      ++keys;
      return true;
    }
    bool paint_server(Canvas&, Point, float, bool) const override {
      ++servers;
      return true;
    }
  };
  auto provider = std::make_shared<ProbeProvider>();
  ProbeProvider* raw_provider = provider.get();
  TreeStyle styled = tree::sharp_classic_style();
  styled.icon_provider = provider;
  tree::set_style(styled);
  ProbeCanvas icons;
  tree::paint_folder_icon(icons, {8, 4}, false, false, true);
  tree::paint_key_icon(icons, {8, 4}, true);
  tree::paint_server_icon(icons, {8, 4}, false);
  CHECK(raw_provider->folders == 1);
  CHECK(raw_provider->saw_expanded);
  CHECK(raw_provider->keys == 1);
  CHECK(raw_provider->servers == 1);
  CHECK(icons.boxes == 0 && icons.strokes == 0);

  tree::set_style(tree::modern_style());
  CHECK(std::abs(tree::row_height() - 26.0f) < 0.01f);
  ProbeCanvas modern_chevron;
  tree::paint_connectors(modern_chevron, row, info);
  CHECK(modern_chevron.small_rounds == 0);
  tree::paint_expander(modern_chevron, row, info, false);
  CHECK(modern_chevron.strokes >= 2);

  tree::set_connections_enabled(false);
  CHECK(!tree::connections_enabled());
  CHECK(std::abs(tree::row_height() - 24.0f) < 0.01f);
  CHECK(std::abs(tree::column_center_x(0) - 13.0f) < 0.01f);
  ProbeCanvas legacy;
  tree::paint_row_background(legacy, row, true, false);
  tree::paint_connectors(legacy, row, info);
  tree::paint_expander(legacy, row, info, false);
  CHECK(legacy.small_rounds == 0);
  CHECK(legacy.strokes >= 2);  // legacy chevron
  CHECK(legacy.boxes == 0);

  tree::set_style(original_style);
  tree::set_connections_enabled(original);
}

void test_native_tree_icon_provider() {
  const uint8_t pixels[] = {255, 0, 0, 255, 0, 255, 0, 255,
                            0, 0, 255, 255, 255, 255, 255, 255};
  auto sample = Image::from_rgba(pixels, 2, 2);
  CHECK(sample != nullptr);
  if (!sample) return;

  int loads = 0;
  int last_px = 0;
  bool last_open = false;
  auto provider = std::make_shared<NativeTreeIconProvider>(
      [&](int px, bool open) {
        ++loads;
        last_px = px;
        last_open = open;
        return sample;
      });
  const float old_scale = ui_scale();
  set_ui_scale(1.0f);
  NullCanvas canvas;
  CHECK(provider->paint_folder(canvas, {4, 6}, 16, false, false, false));
  CHECK(canvas.images == 1);
  CHECK(canvas.last_image_dest.x == 4 && canvas.last_image_dest.y == 6 &&
        canvas.last_image_dest.w == 16 && canvas.last_image_dest.h == 16);
  CHECK(loads == 1 && last_px == 16 && !last_open);
  CHECK(provider->paint_folder(canvas, {4, 6}, 16, false, false, false));
  CHECK(canvas.images == 2 && loads == 1);  // cached by size/open state
  CHECK(provider->paint_folder(canvas, {4, 6}, 16, false, true, false));
  CHECK(canvas.images == 3 && loads == 2 && last_px == 16 && last_open);
  set_ui_scale(1.5f);
  CHECK(provider->paint_folder(canvas, {0, 0}, 16, false, false, false));
  CHECK(canvas.images == 4 && loads == 3 && last_px == 24);
  set_ui_scale(1.0f);
  const int rounds_before = canvas.rounded_rects;
  CHECK(provider->paint_folder(canvas, {0, 0}, 16, false, false, true));
  CHECK(canvas.images == 5 && loads == 3);  // original size reopened
  CHECK(canvas.rounded_rects == rounds_before + 1);  // folder-key dot
  provider->invalidate_cache();
  CHECK(provider->paint_folder(canvas, {4, 6}, 16, false, false, false));
  CHECK(canvas.images == 6 && loads == 4 && last_px == 16 && !last_open);
  set_ui_scale(old_scale);

  struct CountingProvider final : public TreeIconProvider {
    mutable int invalidations = 0;
    void invalidate_cache() const override { ++invalidations; }
  };
  auto counting = std::make_shared<CountingProvider>();
  TreeStyle original_style = tree::style();
  TreeStyle counting_style = tree::sharp_classic_style();
  counting_style.icon_provider = counting;
  tree::set_style(counting_style);
  tree::refresh_native_icons();
  CHECK(counting->invalidations == 1);
  tree::set_style(original_style);

  auto missing = std::make_shared<NativeTreeIconProvider>(
      [](int, bool) -> std::shared_ptr<Image> { return nullptr; });
  NullCanvas fallback_canvas;
  CHECK(!missing->paint_folder(fallback_canvas, {0, 0}, 16, false, false,
                               false));
  CHECK(fallback_canvas.images == 0);

  TreeStyle style = tree::sharp_classic_style();
  style.icon_provider = missing;
  tree::set_style(style);
  NullCanvas vector_canvas;
  tree::paint_folder_icon(vector_canvas, {8, 4}, false, false, true);
  CHECK(vector_canvas.images == 0);
  CHECK(vector_canvas.rounded_rects > 0);  // built-in vector fallback
  tree::set_style(original_style);

  CHECK(tree::native_icon_provider() != nullptr);
}

void test_confirm_dialog() {
  RootView root;
  root.set_bounds({0, 0, 400, 300});
  int result = -1;
  DialogLayer* layer = show_confirm(
      root, "Confirm", "Really delete the file?",
      {.ok_label = "Delete", .cancel_label = "Keep",
       .on_result = [&result](bool ok) { result = ok ? 1 : 0; }});
  CHECK(layer != nullptr);
  CHECK(root.focus_trap() == layer);
  // Two buttons in the panel; focus starts on OK (first).
  std::vector<View*> focusable;
  for (const auto& c : layer->panel()->children())
    if (c->can_focus()) focusable.push_back(c.get());
  CHECK(focusable.size() == 2);
  CHECK(root.focused() == focusable[0]);

  // Activate Cancel via keyboard: Tab then Space.
  root.dispatch_key({KeyKind::Down, 0, kKeyTab});
  CHECK(root.focused() == focusable[1]);
  root.dispatch_key({KeyKind::Down, 0, kKeySpace});
  CHECK(result == 0);
  CHECK(root.focus_trap() == nullptr);

  // OK path via the on_result bool.
  result = -1;
  show_confirm(root, "Note", "Short message",
               {.on_result = [&result](bool ok) { result = ok ? 1 : 0; }});
  root.dispatch_key({KeyKind::Down, 0, kKeySpace});
  CHECK(result == 1);
}

void test_space_focus_change_dialogs_and_button() {
  for (int kind = 0; kind < 2; ++kind) {
    RootView root;
    root.set_size({400, 300});
    View* field = nullptr;
    TextField* text_field = nullptr;
    TextArea* text_area = nullptr;
    if (kind == 0) {
      text_field = root.add_child(std::make_unique<TextField>());
      text_field->set_bounds({10, 10, 200, 28});
      text_field->set_text("hello");
      text_field->select_all();
      field = text_field;
    } else {
      text_area = root.add_child(std::make_unique<TextArea>());
      text_area->set_bounds({10, 10, 200, 60});
      text_area->set_text("hello");
      text_area->select_all();
      field = text_area;
    }
    root.set_focus(field);
    int results = 0;
    bool accepted = false;
    show_confirm(root, "Confirm", "Replace the selection?",
                 {.ok_label = "OK",
                  .cancel_label = "Cancel",
                  .on_result = [&](bool ok) {
                    ++results;
                    accepted = ok;
                  }});
    CHECK(root.focused() != field);
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_up(kKeySpace));
    CHECK(results == 1 && accepted);
    CHECK(root.focus_trap() == nullptr);
    CHECK(root.focused() == field);
    CHECK((text_field ? text_field->text() : text_area->text()) == "hello");

    // A normal Space after the dialog still types into the restored field.
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_up(kKeySpace));
    CHECK((text_field ? text_field->text() : text_area->text()) == " ");
  }

  // Cancel also restores focus during the Space Down.
  {
    RootView root;
    root.set_size({400, 300});
    auto* field = root.add_child(std::make_unique<TextField>());
    field->set_bounds({10, 10, 200, 28});
    field->set_text("hello");
    field->select_all();
    root.set_focus(field);
    int results = 0;
    bool accepted = true;
    show_confirm(root, "Confirm", "Replace the selection?",
                 {.ok_label = "OK",
                  .cancel_label = "Cancel",
                  .on_result = [&](bool ok) {
                    ++results;
                    accepted = ok;
                  }});
    root.dispatch_key(key_down(kKeyTab));
    root.dispatch_key(key_up(kKeyTab));
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_up(kKeySpace));
    CHECK(results == 1 && !accepted);
    CHECK(root.focused() == field);
    CHECK(field->text() == "hello");
  }

  // A button whose handler focuses a text field.
  {
    RootView root;
    root.set_size({400, 300});
    auto* field = root.add_child(std::make_unique<TextField>());
    field->set_bounds({10, 10, 200, 28});
    auto* button = root.add_child(std::make_unique<Button>("Edit"));
    button->set_bounds({10, 50, 80, 28});
    button->set_on_click([&] { root.set_focus(field); });
    root.set_focus(button);
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_up(kKeySpace));
    CHECK(root.focused() == field);
    CHECK(field->text().empty());
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_up(kKeySpace));
    CHECK(field->text() == " ");
  }

  // A dialog opened over a second dialog returns focus synchronously on each
  // close, and neither Space reaches the field behind both dialogs.
  {
    RootView root;
    root.set_size({400, 300});
    auto* field = root.add_child(std::make_unique<TextField>());
    field->set_bounds({10, 10, 200, 28});
    field->set_text("hello");
    field->select_all();
    root.set_focus(field);
    int outer_results = 0;
    int inner_results = 0;
    bool outer_ok = false;
    bool inner_ok = false;
    DialogLayer* outer = show_confirm(
        root, "Outer", "Outer dialog?",
        {.on_result = [&](bool ok) {
          ++outer_results;
          outer_ok = ok;
        }});
    View* outer_focus = root.focused();
    CHECK(outer_focus != nullptr && outer_focus != field);
    DialogLayer* inner = show_confirm(
        root, "Inner", "Inner dialog?",
        {.on_result = [&](bool ok) {
          ++inner_results;
          inner_ok = ok;
        }});
    CHECK(root.focus_trap() == inner);
    CHECK(root.focused() != outer_focus && root.focused() != field);

    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_up(kKeySpace));
    CHECK(inner_results == 1 && inner_ok && outer_results == 0);
    CHECK(root.focus_trap() == outer);
    CHECK(root.focused() == outer_focus);
    CHECK(field->text() == "hello");

    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_up(kKeySpace));
    CHECK(outer_results == 1 && outer_ok);
    CHECK(root.focus_trap() == nullptr);
    CHECK(root.focused() == field);
    CHECK(field->text() == "hello");

    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_up(kKeySpace));
    CHECK(field->text() == " ");
  }
}

void test_space_focus_change_press_lifetime() {
  // Only Space is affected: another key that moves focus still delivers its
  // character to the new focus.
  {
    RootView root;
    root.set_size({300, 120});
    class FocusMoveView final : public View {
     public:
      RootView* root = nullptr;
      View* target = nullptr;
      bool can_focus() const override { return true; }
      bool on_key(const KeyEvent& e) override {
        if (e.kind == KeyKind::Down && e.vk == 'X') {
          root->set_focus(target);
          return true;
        }
        return false;
      }
    };
    auto* field = root.add_child(std::make_unique<TextField>());
    field->set_bounds({10, 10, 160, 28});
    auto* mover = root.add_child(std::make_unique<FocusMoveView>());
    mover->set_bounds({10, 50, 100, 28});
    mover->root = &root;
    mover->target = field;
    root.set_focus(mover);
    root.dispatch_key(key_down('X'));
    root.dispatch_key(char_key('x'));
    root.dispatch_key(key_up('X'));
    CHECK(root.focused() == field);
    CHECK(field->text() == "x");
  }

  // A handled Space Down whose focus does not change leaves its Char intact.
  {
    RootView root;
    root.set_size({300, 80});
    class SpaceEchoView final : public View {
     public:
      int chars = 0;
      bool can_focus() const override { return true; }
      bool on_key(const KeyEvent& e) override {
        if (e.kind == KeyKind::Down && e.vk == kKeySpace) return true;
        if (e.kind == KeyKind::Char && e.ch == ' ') {
          ++chars;
          return true;
        }
        return false;
      }
    };
    auto* echo = root.add_child(std::make_unique<SpaceEchoView>());
    echo->set_bounds({0, 0, 100, 40});
    root.set_focus(echo);
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_up(kKeySpace));
    CHECK(echo->chars == 1);
  }

  // Held Space: repeats are more Down/Char pairs. Once the press moved focus,
  // the repeats must not type either until the Up.
  {
    RootView root;
    root.set_size({400, 300});
    auto* field = root.add_child(std::make_unique<TextField>());
    field->set_bounds({10, 10, 200, 28});
    field->set_text("hello");
    field->select_all();
    root.set_focus(field);
    int results = 0;
    show_confirm(root, "Confirm", "Replace?",
                 {.on_result = [&](bool) { ++results; }});
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    CHECK(results == 1);
    CHECK(field->text() == "hello");
    for (int i = 0; i < 3; ++i) {
      root.dispatch_key(key_repeat_down(kKeySpace));
      root.dispatch_key(char_key(' '));
      CHECK(field->text() == "hello");
    }
    root.dispatch_key(key_up(kKeySpace));
    CHECK(field->text() == "hello");
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_up(kKeySpace));
    CHECK(field->text() == " ");
  }

  // Held Space repeats type normally when the initial Down did not move focus.
  {
    RootView root;
    root.set_size({300, 80});
    auto* field = root.add_child(std::make_unique<TextField>());
    field->set_bounds({10, 10, 160, 28});
    root.set_focus(field);
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_repeat_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_repeat_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_up(kKeySpace));
    CHECK(field->text() == "   ");
  }

  // Held Space whose Char moved focus (a ToolbarButton acts on Char): the
  // consumed Char does not count, and later repeats must not type until Up.
  {
    RootView root;
    root.set_size({300, 120});
    auto* field = root.add_child(std::make_unique<TextField>());
    field->set_bounds({10, 10, 160, 28});
    auto* button = root.add_child(
        std::make_unique<ToolbarButton>(ButtonIcon::Plus, "Edit"));
    button->set_bounds({10, 50, 100, 28});
    int clicks = 0;
    button->set_on_click([&] {
      ++clicks;
      root.set_focus(field);
    });
    root.set_focus(button);
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    CHECK(clicks == 1);
    CHECK(root.focused() == field);
    CHECK(field->text().empty());
    for (int i = 0; i < 2; ++i) {
      root.dispatch_key(key_repeat_down(kKeySpace));
      root.dispatch_key(char_key(' '));
    }
    CHECK(field->text().empty());
    root.dispatch_key(key_up(kKeySpace));
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_up(kKeySpace));
    CHECK(field->text() == " ");
  }

  // A menu activated by Space on Char restores focus to a field; repeats of
  // that same held press still must not type.
  {
    RootView root;
    root.set_size({400, 300});
    auto* field = root.add_child(std::make_unique<TextField>());
    field->set_bounds({10, 10, 200, 28});
    field->set_text("hello");
    field->select_all();
    root.set_focus(field);
    int calls = 0;
    int last_id = -1;
    Menu context;
    context.title = "Context";
    context.add(test_menu_item(21, "Copy"));
    auto* layer = root.add_child(std::make_unique<MenuLayer>([&](int id) {
      last_id = id;
      ++calls;
    }));
    layer->set_bounds({0, 0, 400, 300});
    layer->open(context.items, {10, 50}, context.title);
    root.dispatch_key(key_down(kKeyDown));
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    CHECK(calls == 1 && last_id == 21);
    CHECK(root.focused() == field);
    CHECK(field->text() == "hello");
    for (int i = 0; i < 2; ++i) {
      root.dispatch_key(key_repeat_down(kKeySpace));
      root.dispatch_key(char_key(' '));
    }
    CHECK(field->text() == "hello");
    root.dispatch_key(key_up(kKeySpace));
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_up(kKeySpace));
    CHECK(field->text() == " ");
  }

  // Lost Up: no Space Up arrives after focus moved; the next normal press has
  // repeat=false and must still type.
  {
    RootView root;
    root.set_size({300, 120});
    auto* field = root.add_child(std::make_unique<TextField>());
    field->set_bounds({10, 10, 160, 28});
    auto* button = root.add_child(std::make_unique<Button>("Edit"));
    button->set_bounds({10, 50, 80, 28});
    button->set_on_click([&] { root.set_focus(field); });
    root.set_focus(button);
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    CHECK(field->text().empty());
    // Window lost focus while Space was held: no Up. Next Space is fresh.
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_up(kKeySpace));
    CHECK(field->text() == " ");
  }

  // The pending mark is cleared by the Char it drops, so a following Char
  // arrives.
  {
    RootView root;
    root.set_size({300, 120});
    auto* field = root.add_child(std::make_unique<TextField>());
    field->set_bounds({10, 10, 160, 28});
    auto* button = root.add_child(std::make_unique<Button>("Edit"));
    button->set_bounds({10, 50, 80, 28});
    button->set_on_click([&] { root.set_focus(field); });
    root.set_focus(button);
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(char_key(' '));  // dropped
    root.dispatch_key(char_key(' '));  // mark is gone; arrives
    root.dispatch_key(key_up(kKeySpace));
    CHECK(field->text() == " ");
  }

  // The Space Up clears the mark even if no Char arrived in between.
  {
    RootView root;
    root.set_size({300, 120});
    auto* field = root.add_child(std::make_unique<TextField>());
    field->set_bounds({10, 10, 160, 28});
    auto* button = root.add_child(std::make_unique<Button>("Edit"));
    button->set_bounds({10, 50, 80, 28});
    button->set_on_click([&] { root.set_focus(field); });
    root.set_focus(button);
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(key_up(kKeySpace));
    root.dispatch_key(char_key(' '));
    CHECK(field->text() == " ");
  }

  // A fresh non-repeat Down clears a stale mark, and so does a repeat of a
  // different key.
  for (int mode = 0; mode < 2; ++mode) {
    RootView root;
    root.set_size({300, 120});
    auto* field = root.add_child(std::make_unique<TextField>());
    field->set_bounds({10, 10, 160, 28});
    auto* button = root.add_child(std::make_unique<Button>("Edit"));
    button->set_bounds({10, 50, 80, 28});
    button->set_on_click([&] { root.set_focus(field); });
    root.set_focus(button);
    root.dispatch_key(key_down(kKeySpace));
    root.dispatch_key(mode == 0 ? key_down('A') : key_repeat_down('A'));
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_up('A'));
    CHECK(field->text() == " ");
  }
}

void test_space_focus_change_ime_state() {
  RootView root;
  root.set_size({300, 160});
  auto* field = root.add_child(std::make_unique<TextField>());
  field->set_bounds({10, 10, 160, 28});
  auto* button = root.add_child(std::make_unique<Button>("Edit"));
  button->set_bounds({10, 50, 80, 28});
  button->set_on_click([&] { root.set_focus(field); });
  root.set_focus(button);

  // A handled Space Down moves focus; input-method repeats stay suppressed
  // until the Space Up.
  root.dispatch_key(key_down(kKeySpace));
  root.dispatch_key(char_key(' '));
  CHECK(root.focused() == field);
  CHECK(field->text().empty());
  CHECK(root.note_ime_key(key_repeat_down(kKeySpace)));
  CHECK(root.note_ime_key(key_repeat_down(kKeySpace)));
  root.dispatch_key(key_up(kKeySpace));
  CHECK(!root.note_ime_key(key_repeat_down(kKeySpace)));

  // The next fresh press types normally.
  root.dispatch_key(key_down(kKeySpace));
  root.dispatch_key(char_key(' '));
  root.dispatch_key(key_up(kKeySpace));
  CHECK(field->text() == " ");

  // A repeat of another key clears the held Space suppression.
  root.set_focus(button);
  root.dispatch_key(key_down(kKeySpace));
  root.dispatch_key(char_key(' '));
  CHECK(root.focused() == field);
  CHECK(root.note_ime_key(key_repeat_down(kKeySpace)));
  CHECK(!root.note_ime_key(key_repeat_down('A')));
  CHECK(!root.note_ime_key(key_repeat_down(kKeySpace)));

  // A fresh non-repeat Space Down clears stale suppression after a lost Up.
  root.set_focus(button);
  root.dispatch_key(key_down(kKeySpace));
  root.dispatch_key(char_key(' '));
  CHECK(root.focused() == field);
  CHECK(root.note_ime_key(key_repeat_down(kKeySpace)));
  CHECK(!root.note_ime_key(key_down(kKeySpace)));
  CHECK(!root.note_ime_key(key_repeat_down(kKeySpace)));
}

void test_space_focus_change_lifetimes() {
  // A handler may delete the RootView while Space Down is dispatched.
  {
    auto root = std::make_unique<RootView>();
    root->set_size({300, 200});
    auto* field = root->add_child(std::make_unique<TextField>());
    field->set_bounds({10, 10, 160, 28});
    auto* button = root->add_child(std::make_unique<Button>("Edit"));
    button->set_bounds({10, 50, 80, 28});
    int clicks = 0;
    button->set_on_click([&] {
      ++clicks;
      root->set_focus(field);
      root.reset();
    });
    root->set_focus(button);
    CHECK(root->dispatch_key(key_down(kKeySpace)));
    CHECK(clicks == 1);
    CHECK(root == nullptr);
  }

  // A handler may delete the RootView on the Char that activates a
  // ToolbarButton after an unchanged-focus Space Down.
  {
    auto root = std::make_unique<RootView>();
    root->set_size({300, 200});
    auto* button = root->add_child(
        std::make_unique<ToolbarButton>(ButtonIcon::Plus, "Go"));
    button->set_bounds({10, 10, 100, 28});
    int clicks = 0;
    button->set_on_click([&] {
      ++clicks;
      root.reset();
    });
    root->set_focus(button);
    CHECK(root->dispatch_key(key_down(kKeySpace)));
    CHECK(clicks == 0 && root != nullptr);
    CHECK(root->dispatch_key(char_key(' ')));
    CHECK(clicks == 1 && root == nullptr);
  }

  // A handler may delete the window (Widget) from Space Down.
#if !defined(__APPLE__) && !defined(__HAIKU__)
  {
    WindowDesc desc;
    desc.width = 300;
    desc.height = 200;
    auto widget = Widget::create(desc);
    if (!widget) {
      printf("  no display, skipped window lifetime\n");
    } else {
      auto* field =
          widget->root().add_child(std::make_unique<TextField>());
      field->set_bounds({10, 10, 160, 28});
      auto* button = widget->root().add_child(std::make_unique<Button>("Edit"));
      button->set_bounds({10, 50, 80, 28});
      int clicks = 0;
      button->set_on_click([&] {
        ++clicks;
        widget->root().set_focus(field);
        widget.reset();
      });
      widget->root().set_focus(button);
      CHECK(widget->root().dispatch_key(key_down(kKeySpace)));
      CHECK(clicks == 1);
      CHECK(widget == nullptr);
    }
  }
#endif
}

void test_widget_close_requests() {
#if !defined(__APPLE__) && !defined(__HAIKU__)
  const auto pump = [] {
    kumiko::detail::pump_loop_for_test(std::chrono::steady_clock::now());
  };
  WindowDesc desc;
  desc.width = 300;
  desc.height = 200;
  auto make_widget = [&] { return Widget::create(desc); };

  // Without a handler the window closes as before and on_close runs once.
  {
    auto widget = make_widget();
    if (!widget) {
      printf("  no display, skipped widget close requests\n");
      return;
    }
    int closes = 0;
    widget->set_on_close([&] { ++closes; });
    CHECK(widget->on_close_requested());
    pump();
    CHECK(closes == 1);
    CHECK(widget->on_close_requested());
    pump();
    CHECK(closes == 1);
  }

  // A handler can refuse, then accept on a later request.
  {
    auto widget = make_widget();
    if (!widget) return;
    int calls = 0;
    int closes = 0;
    widget->set_on_close([&] { ++closes; });
    widget->set_on_close_request([&] {
      ++calls;
      return false;
    });
    CHECK(!widget->on_close_requested());
    pump();
    CHECK(calls == 1 && closes == 0);
    widget->set_on_close_request([&] {
      ++calls;
      return true;
    });
    CHECK(widget->on_close_requested());
    pump();
    CHECK(calls == 2 && closes == 1);
    widget->close();
    pump();
    CHECK(closes == 1);
  }

  // Replacing the handler keeps the running callback alive.
  {
    auto widget = make_widget();
    if (!widget) return;
    int original = 0;
    int replacement = 0;
    std::weak_ptr<int> weak;
    {
      auto state = std::make_shared<int>(9);
      weak = state;
      widget->set_on_close_request([&, state] {
        ++original;
        widget->set_on_close_request([&] {
          ++replacement;
          return false;
        });
        CHECK(!weak.expired() && *state == 9);
        return false;
      });
    }
    CHECK(!widget->on_close_requested());
    CHECK(original == 1 && replacement == 0);
    CHECK(!widget->on_close_requested());
    CHECK(original == 1 && replacement == 1);
  }

  // Clearing the handler makes the next request close normally.
  {
    auto widget = make_widget();
    if (!widget) return;
    int calls = 0;
    int closes = 0;
    widget->set_on_close([&] { ++closes; });
    widget->set_on_close_request([&] {
      ++calls;
      widget->set_on_close_request({});
      return false;
    });
    CHECK(!widget->on_close_requested());
    CHECK(calls == 1 && closes == 0);
    CHECK(widget->on_close_requested());
    pump();
    CHECK(calls == 1 && closes == 1);
  }

  // The handler may open a dialog; a second request while it is open is safe.
  {
    auto widget = make_widget();
    if (!widget) return;
    int calls = 0;
    int closes = 0;
    DialogLayer* dialog = nullptr;
    widget->set_on_close([&] { ++closes; });
    widget->set_on_close_request([&] {
      ++calls;
      if (!dialog) {
        dialog = widget->show_dialog(std::make_unique<View>(),
                                     DialogLayer::Options{});
      }
      return false;
    });
    CHECK(!widget->on_close_requested());
    CHECK(dialog != nullptr);
    CHECK(widget->root().focus_trap() == dialog);
    CHECK(!widget->on_close_requested());
    CHECK(calls == 2 && closes == 0);
    if (dialog) dialog->close();
    widget->set_on_close_request(nullptr);
    CHECK(widget->on_close_requested());
    pump();
    CHECK(closes == 1);
  }

  // The handler may close its own window; on_close still runs once.
  {
    auto widget = make_widget();
    if (!widget) return;
    int calls = 0;
    int closes = 0;
    widget->set_on_close([&] { ++closes; });
    widget->set_on_close_request([&] {
      ++calls;
      widget->close();
      return true;
    });
    CHECK(widget->on_close_requested());
    pump();
    CHECK(calls == 1 && closes == 1);
  }

  // The handler may delete the Widget; the call then touches no member.
  {
    auto widget = make_widget();
    if (!widget) return;
    Widget* raw = widget.get();
    int calls = 0;
    widget->set_on_close_request([&] {
      ++calls;
      widget.reset();
      return true;
    });
    CHECK(raw->on_close_requested());
    CHECK(calls == 1 && widget == nullptr);
    pump();
  }

  // Widget::close does not ask the handler.
  {
    auto widget = make_widget();
    if (!widget) return;
    int calls = 0;
    int closes = 0;
    widget->set_on_close([&] { ++closes; });
    widget->set_on_close_request([&] {
      ++calls;
      return false;
    });
    widget->close();
    pump();
    CHECK(calls == 0 && closes == 1);
  }
#endif
}

void test_widget_session_end() {
  const auto pump = [] {
    kumiko::detail::pump_loop_for_test(std::chrono::steady_clock::now());
  };

  // The delegate defaults agree and do nothing.
  {
    struct DefaultDelegate final : WindowDelegate {
      void on_paint(Canvas&) override {}
    };
    DefaultDelegate delegate;
    CHECK(delegate.on_session_end_requested());
    CHECK(delegate.session_end_block_reason().empty());
    delegate.on_session_ending();
  }

  // The block reason is stored as set; empty lets Windows use its own text.
  {
    Widget widget;
    CHECK(widget.session_end_block_reason().empty());
    widget.set_session_end_block_reason("Unsaved changes");
    CHECK(widget.session_end_block_reason() == "Unsaved changes");
    widget.set_session_end_block_reason("");
    CHECK(widget.session_end_block_reason().empty());
  }

  // Asking agrees, does not close, and does not consume on_close.
  {
    Widget widget;
    int requests = 0;
    int closes = 0;
    widget.set_on_close([&] { ++closes; });
    widget.set_on_close_request([&] {
      ++requests;
      return true;
    });
    CHECK(widget.on_session_end_requested());
    pump();
    CHECK(requests == 1 && closes == 0);
    widget.on_session_ending();
    CHECK(closes == 1);
    widget.on_session_ending();
    CHECK(closes == 1);
    widget.close();
    pump();
    CHECK(closes == 1);
  }

  // Refusing reports the answer and does not close.
  {
    Widget widget;
    int requests = 0;
    int closes = 0;
    widget.set_on_close([&] { ++closes; });
    widget.set_on_close_request([&] {
      ++requests;
      return false;
    });
    CHECK(!widget.on_session_end_requested());
    pump();
    CHECK(requests == 1 && closes == 0);
  }

  // Without a handler asking agrees and ending does not call on_close.
  {
    Widget widget;
    int closes = 0;
    widget.set_on_close([&] { ++closes; });
    CHECK(widget.on_session_end_requested());
    widget.on_session_ending();
    pump();
    CHECK(closes == 0);
  }

  // Agreeing, then a cancelled sign-out, leaves a later normal close as before.
  {
    Widget widget;
    int requests = 0;
    int closes = 0;
    widget.set_on_close([&] { ++closes; });
    widget.set_on_close_request([&] {
      ++requests;
      return true;
    });
    CHECK(widget.on_session_end_requested());
    pump();
    CHECK(requests == 1 && closes == 0);
    CHECK(widget.on_close_requested());
    pump();
    CHECK(requests == 2 && closes == 1);
  }

  // on_session_ending runs on_close directly and exactly once.
  {
    Widget widget;
    int closes = 0;
    widget.set_on_close([&] { ++closes; });
    widget.set_on_close_request([] { return true; });
    CHECK(widget.on_session_end_requested());
    CHECK(closes == 0);
    widget.on_session_ending();
    CHECK(closes == 1);
    pump();
    CHECK(closes == 1);
    widget.on_session_ending();
    pump();
    CHECK(closes == 1);
  }

  // A handler that deletes the widget counts as agreed and touches no member.
  {
    auto widget = std::make_unique<Widget>();
    Widget* raw = widget.get();
    int requests = 0;
    widget->set_on_close_request([&] {
      ++requests;
      widget.reset();
      return false;
    });
    CHECK(raw->on_session_end_requested());
    CHECK(requests == 1 && widget == nullptr);
    pump();
  }

  // The handler may delete another Widget and open a Kit dialog.
  {
    auto owner = std::make_unique<Widget>();
    owner->root().set_size({200, 100});
    auto other = std::make_unique<Widget>();
    DialogLayer* dialog = nullptr;
    int requests = 0;
    owner->set_on_close_request([&] {
      ++requests;
      other.reset();
      if (!dialog) {
        dialog = owner->show_dialog(std::make_unique<View>(),
                                    DialogLayer::Options{});
      }
      return false;
    });
    CHECK(!owner->on_session_end_requested());
    CHECK(requests == 1 && other == nullptr);
    CHECK(dialog != nullptr && owner->root().focus_trap() == dialog);
    if (dialog) dialog->close();
  }
}

void test_checkbox_radio_switch() {
  RootView root;
  root.set_size({320, 200});
  auto* check = root.add_child(std::make_unique<CheckBox>("Show hidden", false));
  check->set_bounds({10, 10, 180, 22});
  int toggles = 0;
  bool last = false;
  check->set_on_toggled([&](bool v) {
    ++toggles;
    last = v;
  });
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 20, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 20, 20, MouseButton::Left));
  CHECK(check->checked() && toggles == 1 && last);
  root.set_focus(check);
  root.dispatch_key(key_down(kKeySpace));
  CHECK(!check->checked() && toggles == 2);
  check->set_indeterminate(true);
  CHECK(check->indeterminate() && !check->checked());
  CHECK(check->a11y_value() == "mixed");
  root.dispatch_key(key_down(kKeyEnter));
  CHECK(check->checked() && !check->indeterminate());
  check->set_enabled(false);
  root.set_focus(nullptr);
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 20, MouseButton::Left));
  CHECK(check->checked());  // disabled ignores clicks

  auto* radio_a = root.add_child(std::make_unique<RadioButton>("Comfortable", true));
  auto* radio_b = root.add_child(std::make_unique<RadioButton>("Compact", false));
  radio_a->set_bounds({10, 50, 180, 22});
  radio_b->set_bounds({10, 76, 180, 22});
  int picks = 0;
  radio_b->set_on_selected([&] {
    ++picks;
    radio_a->set_selected(false);
  });
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 86, MouseButton::Left));
  CHECK(radio_b->selected() && !radio_a->selected() && picks == 1);
  radio_b->set_enabled(false);
  root.set_focus(nullptr);
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 96, MouseButton::Left));
  CHECK(radio_b->selected());

  auto* toggle = root.add_child(std::make_unique<Switch>("Advanced", false));
  toggle->set_bounds({10, 110, 220, 22});
  int switch_changes = 0;
  toggle->set_on_toggled([&](bool) { ++switch_changes; });
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 120, MouseButton::Left));
  CHECK(toggle->on() && switch_changes == 1);
  root.set_focus(toggle);
  root.dispatch_key(key_down(kKeySpace));
  CHECK(!toggle->on() && switch_changes == 2);

  NullCanvas canvas;
  check->on_paint(canvas);
  radio_b->on_paint(canvas);
  toggle->on_paint(canvas);
  CHECK(canvas.texts.size() == 3);
}

void test_combobox_popup() {
  RootView root;
  root.set_size({400, 300});
  auto* combo = root.add_child(std::make_unique<ComboBox>());
  combo->set_bounds({10, 10, 200, 28});
  combo->set_items({"Auto-detect", "UTF-8", "UTF-16"});
  combo->set_selected(0);
  int changed_index = -1;
  std::string changed_value;
  combo->set_on_changed([&](int index, const std::string& value) {
    changed_index = index;
    changed_value = value;
  });
  CHECK(combo->value() == "Auto-detect");
  root.set_focus(combo);
  root.dispatch_key(key_down(kKeyEnter));
  root.layout();
  CHECK(root.children().size() == 2);
  CHECK(root.focused() == root.children().back().get());  // popup grabs focus
  root.dispatch_key(key_down(kKeyDown));
  root.dispatch_key(key_down(kKeyEnter));
  CHECK(combo->selected() == 1);
  CHECK(changed_index == 1 && changed_value == "UTF-8");
  CHECK(root.children().size() == 1);
  CHECK(root.focused() == combo);  // restored after popup closes

  // Escape closes without changing the selection.
  combo->open();
  root.layout();
  root.dispatch_key(key_down(kKeyEscape));
  CHECK(root.children().size() == 1);
  CHECK(combo->selected() == 1);

  // Click outside dismisses; clicking an item chooses it.
  combo->open();
  root.layout();
  root.dispatch_mouse(mouse(MouseKind::Down, 360, 260, MouseButton::Left));
  CHECK(root.children().size() == 1);
  combo->open();
  root.layout();
  // Popup starts at combo origin (10, 40) with 2 px padding, 22 px rows.
  root.dispatch_mouse(mouse(MouseKind::Down, 30, 40 + 2 + 2 * 22 + 10,
                            MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 30, 40 + 2 + 2 * 22 + 10,
                            MouseButton::Left));
  CHECK(combo->selected() == 2);
  CHECK(root.children().size() == 1);

  NullCanvas canvas;
  combo->on_paint(canvas);
  CHECK(canvas.texts.size() == 1);
}

void test_combobox_arrow_width() {
  RootView root;
  root.set_size({300, 200});
  auto* combo = root.add_child(std::make_unique<ComboBox>());
  combo->set_bounds({10, 10, 110, 22});
  combo->set_items({"Auto-detect", "UTF-8"});
  CHECK(combo->arrow_width() == 22.0f);
  Rect arrow = combo->arrow_rect();
  CHECK(arrow.x == 87.0f && arrow.y == 1.0f && arrow.w == 22.0f &&
        arrow.h == 20.0f);

  auto has_arrow_rect = [](const NullCanvas& canvas, const Rect& r) {
    for (const Rect& bound : canvas.rounded_bounds)
      if (bound.x == r.x && bound.y == r.y && bound.w == r.w &&
          bound.h == r.h)
        return true;
    return false;
  };
  NullCanvas default_canvas;
  combo->on_paint(default_canvas);
  CHECK(has_arrow_rect(default_canvas, arrow));
  CHECK(default_canvas.fills == 4);  // four-row arrow glyph at width 22

  combo->set_arrow_width(16.0f);
  CHECK(combo->arrow_width() == 16.0f);
  arrow = combo->arrow_rect();
  CHECK(arrow.x == 93.0f && arrow.y == 1.0f && arrow.w == 16.0f &&
        arrow.h == 20.0f);
  NullCanvas narrow_canvas;
  combo->on_paint(narrow_canvas);
  CHECK(has_arrow_rect(narrow_canvas, arrow));
  CHECK(narrow_canvas.fills == 3);  // glyph rows scale with the arrow width

  // A narrow box column cuts the arrow button short, but the untouched
  // 22 px default keeps its four-row glyph.
  {
    RootView narrow_root;
    narrow_root.set_size({200, 120});
    auto* narrow =
        narrow_root.add_child(std::make_unique<ComboBox>());
    narrow->set_bounds({10, 10, 20, 22});
    narrow->set_items({"Auto-detect"});
    CHECK(narrow->arrow_width() == 22.0f);
    const Rect narrow_arrow = narrow->arrow_rect();
    CHECK(narrow_arrow.x == 5.0f && narrow_arrow.y == 1.0f &&
          narrow_arrow.w == 14.0f && narrow_arrow.h == 20.0f);
    NullCanvas narrow_default;
    narrow->on_paint(narrow_default);
    CHECK(has_arrow_rect(narrow_default, narrow_arrow));
    CHECK(narrow_default.fills == 4);
  }

  // Clicking the resized arrow button opens the dropdown.
  root.layout();
  const float ax = 10.0f + arrow.x + arrow.w * 0.5f;
  const float ay = 10.0f + arrow.y + arrow.h * 0.5f;
  root.dispatch_mouse(mouse(MouseKind::Down, ax, ay, MouseButton::Left));
  CHECK(combo->a11y_expanded());
  root.dispatch_key(key_down(kKeyEscape));
  CHECK(!combo->a11y_expanded());
}

void test_tabs() {
  RootView root;
  root.set_size({400, 300});
  auto* tabs = root.add_child(std::make_unique<Tabs>());
  tabs->set_bounds({10, 10, 320, 220});
  auto p1 = std::make_unique<ProbeView>();
  auto p2 = std::make_unique<ProbeView>();
  auto p3 = std::make_unique<ProbeView>();
  ProbeView* page1 = p1.get();
  ProbeView* page2 = p2.get();
  tabs->add_tab("Connection", std::move(p1));
  tabs->add_tab("Display", std::move(p2));
  tabs->add_tab("Advanced", std::move(p3));
  tabs->layout();
  CHECK(tabs->tab_count() == 3 && tabs->selected() == 0);
  CHECK(page1->visible() && !page2->visible());
  const Rect r2 = tabs->tab_rect(1);
  root.dispatch_mouse(mouse(MouseKind::Down, 10 + r2.x + 5, 10 + r2.y + 10,
                            MouseButton::Left));
  CHECK(tabs->selected() == 1);
  CHECK(!page1->visible() && page2->visible());
  CHECK(tabs->panel_rect().contains(
      Point{page2->bounds().x + 1, page2->bounds().y + 1}));
  int changed = -1;
  tabs->set_on_changed([&](int i) { changed = i; });
  tabs->set_selected(2);
  CHECK(changed == 2 && tabs->selected() == 2);
  NullCanvas canvas;
  tabs->on_paint(canvas);
  CHECK(canvas.texts.size() == 3);
}

void test_compact_metric_overrides() {
  RootView root;
  root.set_size({400, 300});

  // TextField: default 10 px inset; custom inset moves paint, caret, click
  // hit-testing and selection origin together.
  auto* field = root.add_child(std::make_unique<TextField>());
  field->set_bounds({10, 20, 160, 30});
  field->set_text("abcd");
  CHECK(field->padding() == 10.0f);
  const FontSpec font{13};
  const float ab_width = measure_ui_text("ab", font);
  const float text_width = measure_ui_text("abcd", font);
  CHECK(std::fabs(field->ime_caret_rect().x -
                  (10.0f + 10.0f + text_width)) < 0.01f);

  field->set_padding(4.0f);
  CHECK(field->padding() == 4.0f);
  CHECK(std::fabs(field->ime_caret_rect().x -
                  (10.0f + 4.0f + text_width)) < 0.01f);
  field->on_mouse(
      mouse(MouseKind::Down, 4.0f + ab_width + 0.01f, 10.0f,
            MouseButton::Left));
  CHECK(field->caret() == 2);

  root.set_focus(field);
  field->select_all();
  NullCanvas field_canvas;
  field->on_paint(field_canvas);
  bool selected_text_x = false;
  for (size_t i = 0; i < field_canvas.texts.size(); ++i) {
    if (field_canvas.texts[i] == "abcd") {
      selected_text_x = true;
      CHECK(std::fabs(field_canvas.text_positions[i].x - 4.0f) < 0.01f);
    }
  }
  CHECK(selected_text_x);
  root.set_focus(nullptr);

  // ScrollView: default strip 14 px; custom width reserves content width and
  // moves track/thumb geometry there.
  auto* sv = root.add_child(std::make_unique<ScrollView>());
  sv->set_bounds({0, 60, 200, 100});
  sv->set_contents(std::make_unique<TallView>(500));
  CHECK(sv->scrollbar_width() == 14.0f);
  CHECK(sv->contents()->size().w == 186.0f);
  const Rect default_track = sv->scrollbar_track_rect();
  CHECK(default_track.x == 186.0f && default_track.w == 14.0f);

  sv->set_scrollbar_width(24.0f);
  CHECK(sv->scrollbar_width() == 24.0f);
  CHECK(sv->contents()->size().w == 176.0f);
  const Rect custom_track = sv->scrollbar_track_rect();
  CHECK(custom_track.x == 176.0f && custom_track.w == 24.0f);
  const Rect custom_thumb = sv->scrollbar_thumb_rect();
  CHECK(custom_thumb.x == custom_track.x && custom_thumb.w == 24.0f);
  CHECK(custom_thumb.h == 24.0f);

  // Tabs: default page 12 px inset / 9 px top offset; custom metrics relayout
  // the page inside the unchanged panel.
  auto* tabs = root.add_child(std::make_unique<Tabs>());
  tabs->set_bounds({220, 10, 160, 220});
  auto page = std::make_unique<ProbeView>();
  ProbeView* page_ptr = page.get();
  tabs->add_tab("One", std::move(page));
  tabs->layout();
  CHECK(tabs->page_inset() == 12.0f);
  CHECK(tabs->page_top_offset() == 9.0f);
  const Rect panel = tabs->panel_rect();
  CHECK(page_ptr->bounds().x == 12.0f);
  CHECK(page_ptr->bounds().y == panel.y + 9.0f);
  CHECK(page_ptr->bounds().w == 160.0f - 24.0f);
  CHECK(page_ptr->bounds().h == 220.0f - (panel.y + 9.0f) - 12.0f);

  tabs->set_page_inset(4.0f);
  tabs->set_page_top_offset(2.0f);
  CHECK(tabs->page_inset() == 4.0f);
  CHECK(tabs->page_top_offset() == 2.0f);
  CHECK(page_ptr->bounds().x == 4.0f);
  CHECK(page_ptr->bounds().y == panel.y + 2.0f);
  CHECK(page_ptr->bounds().w == 160.0f - 8.0f);
  CHECK(page_ptr->bounds().h == 220.0f - (panel.y + 2.0f) - 4.0f);
}

void test_progress_slider_groupbox() {
  auto progress = std::make_unique<ProgressBar>(0.25f);
  CHECK(progress->value() == 0.25f);
  progress->set_value(2.0f);
  CHECK(progress->value() == 1.0f && progress->a11y_value() == "100%");
  progress->set_value(-1.0f);
  CHECK(progress->value() == 0.0f && progress->a11y_value() == "0%");

  RootView root;
  root.set_size({320, 200});
  auto* slider = root.add_child(std::make_unique<Slider>());
  slider->set_bounds({10, 10, 200, 24});
  slider->set_range(16, 36);
  slider->set_value(28);
  double last = -1;
  slider->set_on_changed([&](double v) { last = v; });
  // Click about 75% along the usable track.
  root.dispatch_mouse(mouse(MouseKind::Down, 10 + 7 + 0.75f * 186, 22,
                            MouseButton::Left));
  CHECK(std::abs(slider->value() - 31.0) <= 1.0);
  CHECK(std::abs(last - slider->value()) < 0.01);
  root.dispatch_mouse(mouse(MouseKind::Move, 250, 22, MouseButton::Left));
  CHECK(slider->value() == 36.0);
  root.dispatch_mouse(mouse(MouseKind::Up, 250, 22, MouseButton::Left));
  root.set_focus(slider);
  root.dispatch_key(key_down(kKeyLeft));
  CHECK(slider->value() == 35.0);
  root.dispatch_key(key_down(kKeyHome));
  CHECK(slider->value() == 16.0);
  root.dispatch_key(key_down(kKeyEnd));
  CHECK(slider->value() == 36.0);

  auto* group = root.add_child(std::make_unique<GroupBox>("Options"));
  group->set_bounds({10, 50, 200, 100});
  CHECK(group->a11y_name() == "Options");
  NullCanvas canvas;
  progress->set_bounds({0, 0, 120, 17});
  progress->on_paint(canvas);
  slider->on_paint(canvas);
  group->on_paint(canvas);
  CHECK(canvas.texts.size() == 1);  // group legend

  Tooltip tip("Refresh key list (F5)");
  const Size tip_size = tip.preferred_size();
  CHECK(tip_size.w > 80 && tip_size.h == 21.0f);
  tip.set_bounds({0, 0, tip_size.w, tip_size.h});
  CHECK(tip.hit_test({4, 4}) == nullptr);  // pointer-transparent
  NullCanvas tip_canvas;
  tip.on_paint(tip_canvas);
  CHECK(tip_canvas.texts.size() == 1 &&
        tip_canvas.texts[0] == "Refresh key list (F5)");
}

void test_root_input_block() {
  RootView root;
  root.set_size({300, 200});
  auto* button = root.add_child(std::make_unique<Button>("Click"));
  button->set_bounds({10, 10, 100, 28});
  int clicks = 0;
  button->set_on_click([&] { ++clicks; });
  root.set_focus(button);
  root.set_input_blocked(true);
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 20, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 20, 20, MouseButton::Left));
  CHECK(clicks == 0);
  CHECK(!root.dispatch_key(key_down(kKeySpace)));
  root.set_input_blocked(false);
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 20, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 20, 20, MouseButton::Left));
  CHECK(clicks == 1);
}

// --- Lifetime and state regressions ----------------------------------------

// Runs `on_event` for every mouse event, so handlers can edit the tree.
class HookView final : public View {
 public:
  std::function<void(const MouseEvent&)> on_event;
  bool on_mouse(const MouseEvent& e) override {
    const auto cb = on_event;
    if (cb) cb(e);
    return true;
  }
};

void test_text_layout_malformed_utf8() {
  text::Layout lay;
  const FontSpec mono{13, false, true};
  // A lead byte with its continuation cut off, at the end and mid-text.
  for (const char* s : {"ab\xF0", "ab\xE2\x82", "\xC3", "a\xE2\nb", "\x80\xBF"}) {
    lay.set_runs({{s, {mono, colors::kBlack, false, {}}}});
    lay.layout(10000);
    CHECK(lay.text_range(0, lay.glyph_count()) == s);
    CHECK(lay.caret_pos_for({5000, 1}) <= lay.glyph_count());
  }
  // A truncated sequence does not swallow the newline after it.
  lay.set_runs({{"a\xE2\nb", {mono, colors::kBlack, false, {}}}});
  lay.layout(10000);
  CHECK(lay.lines().size() == 2);
}

void test_text_layout_wraps_before_newline() {
  text::Layout lay;
  const FontSpec mono{13, false, true};
  const float w0 = measure_ui_text("x", mono);
  lay.set_runs({{"aaaa bbbb\ncc", {mono, colors::kBlack, false, {}}}});
  lay.layout(w0 * 6 + 1);
  CHECK(lay.lines().size() == 3);  // "aaaa ", "bbbb", "cc"
  for (const text::Fragment& f : lay.fragments())
    CHECK(f.bounds.x + f.bounds.w <= w0 * 6 + 1);
  CHECK(lay.text_range(0, lay.glyph_count()) == "aaaa bbbb\ncc");
}

void test_text_field_removed_while_focused() {
  using namespace std::chrono_literals;
  RootView root;
  root.set_size({200, 100});
  auto* field = root.add_child(std::make_unique<TextField>());
  field->set_bounds({0, 0, 100, 30});
  root.set_focus(field);
  std::unique_ptr<View> owned = root.remove_child(field);
  CHECK(root.focused() == nullptr);
  root.add_child(std::move(owned));
  root.set_focus(field);
  root.remove_child(field);  // deleted; its blink timer must go with it
  const auto t0 = std::chrono::steady_clock::now();
  CHECK(!kumiko::detail::loop_core().next_timer_delay(t0).has_value());
  kumiko::detail::pump_loop_for_test(t0 + 5000ms);
}

void test_text_field_text_replaced() {
  RootView root;
  root.set_size({200, 100});
  auto* field = root.add_child(std::make_unique<TextField>());
  field->set_bounds({0, 0, 60, 30});
  field->set_text("ab");
  field->select_all();                // caret at byte 2
  field->set_text("a\xE2\x82\xAC");
  CHECK(field->caret() == field->text().size());
  CHECK(field->selection().begin == field->text().size() &&
        field->selection().end == field->text().size());
}

void test_hidden_subtree_releases_state() {
  RootView root;
  root.set_size({200, 100});
  auto* panel = root.add_child(std::make_unique<View>());
  panel->set_bounds({0, 0, 200, 100});
  auto* button = panel->add_child(std::make_unique<Button>("Go"));
  button->set_bounds({0, 0, 80, 30});
  int clicks = 0;
  button->set_on_click([&] { ++clicks; });
  root.set_focus(button);
  root.dispatch_mouse(mouse(MouseKind::Down, 10, 10, MouseButton::Left));
  panel->set_visible(false);
  CHECK(root.focused() == nullptr);
  root.dispatch_mouse(mouse(MouseKind::Up, 10, 10, MouseButton::Left));
  CHECK(clicks == 0);
  root.set_focus(button);
  CHECK(root.focused() == nullptr);  // an ancestor is hidden
  panel->set_visible(true);
  root.set_focus(button);
  CHECK(root.focused() == button);
}

void test_handlers_may_remove_views() {
  RootView root;
  root.set_size({200, 100});
  auto* left = root.add_child(std::make_unique<HookView>());
  auto* right = root.add_child(std::make_unique<HookView>());
  left->set_bounds({0, 0, 100, 100});
  right->set_bounds({100, 0, 100, 100});
  left->on_event = [&](const MouseEvent& e) {
    if (e.kind == MouseKind::Leave && right) {
      root.remove_child(right);
      right = nullptr;
    }
  };
  root.dispatch_mouse(mouse(MouseKind::Move, 50, 50, MouseButton::None));
  root.dispatch_mouse(mouse(MouseKind::Move, 150, 50, MouseButton::None));
  CHECK(right == nullptr);

  // A click handler may delete its own button.
  auto* button = root.add_child(std::make_unique<Button>("Bye"));
  button->set_bounds({100, 0, 80, 30});
  std::string seen;
  button->set_on_click([&root, &seen, button, tag = std::string(64, 'x')] {
    root.remove_child(button);
    seen = tag;  // the captures are still alive
  });
  root.dispatch_mouse(mouse(MouseKind::Down, 110, 10, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 110, 10, MouseButton::Left));
  CHECK(seen == std::string(64, 'x'));
}

void test_input_block_cancels_press() {
  RootView root;
  root.set_size({200, 100});
  auto* button = root.add_child(std::make_unique<Button>("Go"));
  button->set_bounds({0, 0, 80, 30});
  auto* other = root.add_child(std::make_unique<HookView>());
  other->set_bounds({100, 0, 100, 100});
  int clicks = 0, moves = 0;
  button->set_on_click([&] { ++clicks; });
  other->on_event = [&](const MouseEvent& e) {
    if (e.kind == MouseKind::Move) ++moves;
  };
  root.dispatch_mouse(mouse(MouseKind::Down, 10, 10, MouseButton::Left));
  root.set_input_blocked(true);
  root.set_input_blocked(false);
  CHECK(clicks == 0);
  // The grab is gone: motion reaches the view under the pointer.
  root.dispatch_mouse(mouse(MouseKind::Move, 150, 10, MouseButton::None));
  CHECK(moves == 1);
}

// Press, hover and drags end when the views holding them are hidden or
// removed; showing them again must not resume any of it.
void test_reshown_views_start_released() {
  for (const bool remove : {false, true}) {
    RootView root;
    root.set_size({300, 200});
    auto* panel = root.add_child(std::make_unique<View>());
    panel->set_bounds({0, 0, 300, 200});
    auto* button = panel->add_child(std::make_unique<Button>("Go"));
    button->set_bounds({0, 0, 80, 30});
    auto* slider = panel->add_child(std::make_unique<Slider>());
    slider->set_bounds({0, 50, 200, 24});
    auto* hook = panel->add_child(std::make_unique<HookView>());
    hook->set_bounds({100, 0, 50, 30});
    int clicks = 0, leaves = 0;
    button->set_on_click([&] { ++clicks; });
    hook->on_event = [&](const MouseEvent& e) {
      if (e.kind == MouseKind::Leave) ++leaves;
    };
    const auto cycle = [&] {
      if (remove) {
        root.add_child(root.remove_child(panel));
      } else {
        panel->set_visible(false);
        panel->set_visible(true);
      }
    };

    root.dispatch_mouse(mouse(MouseKind::Down, 10, 10, MouseButton::Left));
    cycle();
    root.dispatch_mouse(mouse(MouseKind::Up, 10, 10, MouseButton::Left));
    CHECK(clicks == 0);

    root.dispatch_mouse(mouse(MouseKind::Down, 60, 62, MouseButton::Left));
    cycle();
    const double value = slider->value();
    root.dispatch_mouse(mouse(MouseKind::Move, 180, 62));
    CHECK(slider->value() == value);

    root.dispatch_mouse(mouse(MouseKind::Move, 110, 10));
    CHECK(leaves == 0);
    cycle();
    CHECK(leaves == 1);
  }
}

// Runs hooks on focus changes, so they can edit the tree.
class FocusHookView final : public View {
 public:
  std::function<void()> focus_hook, blur_hook;
  bool can_focus() const override { return true; }
  void on_focus() override {
    const auto cb = focus_hook;
    if (cb) cb();
  }
  void on_blur() override {
    const auto cb = blur_hook;
    if (cb) cb();
  }
};

void test_focus_callbacks_may_remove_views() {
  RootView root;
  root.set_size({200, 100});
  const auto add = [&root] {
    auto* v = root.add_child(std::make_unique<FocusHookView>());
    v->set_bounds({0, 0, 50, 50});
    return v;
  };

  auto* a = add();
  auto* b = add();
  a->blur_hook = [&root, a] { root.remove_child(a); };
  root.set_focus(a);
  root.set_focus(b);
  CHECK(root.focused() == b && root.children().size() == 1);

  auto* c = add();
  c->focus_hook = [&root, c] { root.remove_child(c); };
  root.set_focus(c);
  CHECK(root.focused() == nullptr && root.children().size() == 1);

  // The blur of the old view removes the one about to get the focus.
  auto* d = add();
  b->blur_hook = [&root, d] { root.remove_child(d); };
  root.set_focus(b);
  root.set_focus(d);
  CHECK(root.focused() == nullptr && root.children().size() == 1);

  // Hiding a view whose blur removes it.
  b->blur_hook = [&root, b] { root.remove_child(b); };
  root.set_focus(b);
  b->set_visible(false);
  CHECK(root.focused() == nullptr && root.children().empty());
}

void test_wheel_handler_may_remove_view() {
  RootView root;
  root.set_size({200, 100});
  class WheelView final : public View {
   public:
    std::function<void()> hook;
    int wheels = 0;
    bool on_mouse(const MouseEvent& e) override {
      if (e.kind != MouseKind::Wheel) return false;
      ++wheels;
      const auto cb = hook;
      if (cb) cb();
      return false;
    }
  };
  auto* outer = root.add_child(std::make_unique<WheelView>());
  outer->set_bounds({0, 0, 200, 100});
  auto* middle = outer->add_child(std::make_unique<WheelView>());
  middle->set_bounds({0, 0, 200, 100});
  auto* inner = middle->add_child(std::make_unique<WheelView>());
  inner->set_bounds({0, 0, 200, 100});
  inner->hook = [&] { outer->remove_child(middle); };  // deletes inner too
  root.dispatch_mouse({MouseKind::Wheel, {10, 10}, MouseButton::None, 1});
  CHECK(outer->children().empty());
  CHECK(outer->wheels == 1);  // still bubbles to what is left
}

// Needs a display; the platforms whose windows require a running app loop
// are left out.
void test_native_confirm_result_order() {
#if !defined(__APPLE__) && !defined(__HAIKU__)
  const auto pump = [] {
    kumiko::detail::pump_loop_for_test(std::chrono::steady_clock::now());
  };
  WindowDesc desc;
  auto owner = Widget::create(desc);
  if (!owner) {
    printf("  no display, skipped\n");
    return;
  }
  for (const bool accept : {true, false}) {
    std::string log;
    std::unique_ptr<Widget> dialog;
    ConfirmOptions opts;
    opts.cancel_label = "Cancel";
    opts.on_result = [&](bool ok) {
      log += ok ? "ok " : "cancel ";
      log += owner->root().input_blocked() ? "blocked " : "unblocked ";
    };
    dialog = show_native_confirm(*owner, "Title", "Sure?", opts, [&] {
      log += "closed";
      dialog.reset();
    });
    CHECK(dialog != nullptr);
    if (!dialog) return;
    WindowDelegate& input = *dialog;
    // Both keys before the loop runs: the first one decides.
    input.on_key(key_down(accept ? kKeySpace : kKeyEscape));
    input.on_key(key_down(accept ? kKeyEscape : kKeySpace));
    CHECK(log.empty());  // not before the dialog has closed
    for (int i = 0; i < 4; ++i) pump();
    CHECK(log == (accept ? "ok unblocked closed" : "cancel unblocked closed"));
    CHECK(dialog == nullptr);
  }
#endif
}

void test_damage_move_and_offscreen() {
  RootView root;
  root.set_size({400, 300});
  int repaints = 0;
  root.set_invalidate_callback([&] { ++repaints; });
  auto* v = root.add_child(std::make_unique<View>());
  v->set_bounds({10, 10, 20, 20});
  root.take_damage();
  v->set_bounds({200, 200, 20, 20});
  const Damage d = root.take_damage();
  CHECK(!d.full && d.rects.size() == 2);  // vacated and new areas
  repaints = 0;
  root.invalidate_rect({500, 500, 10, 10});
  CHECK(repaints == 0);
}

void test_confirm_result_order() {
  RootView root;
  root.set_bounds({0, 0, 400, 300});
  int result = -1;
  bool closed_first = false;
  const auto on_result = [&](bool ok) {
    result = ok ? 1 : 0;
    closed_first = root.focus_trap() == nullptr;
  };
  show_confirm(root, "Delete", "Sure?",
               {.cancel_label = "Keep", .on_result = on_result});
  root.dispatch_key(key_down(kKeyEscape));
  CHECK(result == 0 && closed_first);
  result = -1;
  closed_first = false;
  show_confirm(root, "Delete", "Sure?", {.on_result = on_result});
  root.dispatch_key(key_down(kKeySpace));
  CHECK(result == 1 && closed_first);
}

void test_overlay_state_outlives_views() {
  RootView root;
  root.set_bounds({0, 0, 400, 300});
  auto* button = root.add_child(std::make_unique<Button>("Under"));
  root.set_focus(button);
  DialogLayer* outer = show_confirm(root, "Outer", "1");
  root.remove_child(button);  // the focus to restore is gone
  DialogLayer* inner = show_confirm(root, "Inner", "2");
  outer->close();  // out of order
  CHECK(root.focus_trap() == inner);
  inner->close();
  CHECK(root.focus_trap() == nullptr);
  CHECK(root.focused() == nullptr);
}

void test_popup_owner_lifetime() {
  auto open_popups = [](RootView& root) {
    root.set_size({400, 300});
    auto* bar = root.add_child(std::make_unique<MenuBarView>());
    bar->set_bounds({0, 0, 400, MenuBarView::kHeight});
    bar->set_menus({Menu{"File", {MenuItem{1, "Open"}}}}, [](int) {});
    root.dispatch_mouse(mouse(MouseKind::Down, 14, 10, MouseButton::Left));
    CHECK(bar->menu_open());
    auto* combo = root.add_child(std::make_unique<ComboBox>());
    combo->set_bounds({0, 100, 100, 24});
    combo->set_items({"a", "b"});
    combo->a11y_perform(a11y::Action::Press, {}, 0);
    return std::pair<View*, View*>(bar, combo);
  };
  {
    // Owners removed while their popups are open take the popups along.
    RootView root;
    auto [bar, combo] = open_popups(root);
    root.remove_child(bar);
    root.remove_child(combo);
    CHECK(root.children().empty());
  }
  {
    // The window goes away with everything open.
    RootView root;
    open_popups(root);
  }
}

void test_containers_replace_contents() {
  RootView root;
  root.set_size({300, 200});
  auto* scroll = root.add_child(std::make_unique<ScrollView>());
  scroll->set_bounds({0, 0, 100, 10});  // shorter than the minimum thumb
  scroll->set_contents(std::make_unique<TallView>(500));
  View* second = scroll->set_contents(std::make_unique<TallView>(600));
  CHECK(scroll->children().size() == 1);
  CHECK(scroll->children()[0].get() == second);
  NullCanvas canvas;
  scroll->on_paint(canvas);

  auto* split = root.add_child(
      std::make_unique<SplitView>(SplitOrientation::Horizontal));
  split->set_first(std::make_unique<View>());
  split->set_first(std::make_unique<View>());
  split->set_second(std::make_unique<View>());
  split->set_second(std::make_unique<View>());
  CHECK(split->children().size() == 2);

  ListProbe model;
  auto* list = root.add_child(std::make_unique<ListView>());
  list->set_bounds({0, 0, 100, 100});
  list->set_row_factory([] { return std::make_unique<View>(); });
  list->set_model(&model);
  CHECK(!list->children().empty());
  list->set_row_factory([] { return std::make_unique<Label>("row"); });
  CHECK(!list->children().empty());
  for (const auto& row : list->children())
    CHECK(dynamic_cast<Label*>(row.get()) != nullptr);
  list->set_model(nullptr);
  CHECK(list->children().empty());
}

void test_slider_steps_from_minimum() {
  RootView root;
  root.set_size({300, 100});
  auto* slider = root.add_child(std::make_unique<Slider>());
  slider->set_bounds({0, 0, 200, 24});
  slider->set_range(0.5, 10.5);
  slider->set_step(2.0);
  root.dispatch_mouse(mouse(MouseKind::Down, 100, 12, MouseButton::Left));
  const double steps = (slider->value() - 0.5) / 2.0;
  CHECK(steps == std::round(steps));
  slider->set_value(0.5);
  CHECK(slider->a11y_value() == "0.5");
}

void test_loop_core_zero_period_repeat() {
  using namespace std::chrono_literals;
  core::LoopCore loop;
  int fired = 0;
  loop.set_timer(0ms, [&] { ++fired; }, true);
  const auto t0 = std::chrono::steady_clock::now();
  loop.run_due_timers(t0 + 1h);  // returns, and never bursts
  CHECK(fired == 1);
  CHECK(loop.next_timer_delay(t0 + 1h).has_value());
}

// --- ToolbarButton ----------------------------------------------------------

void test_toolbar_button_paint_and_label() {
  Theme::Scope theme(classic_modern_theme());
  const ThemeColors& tc = Theme::colors();

  RootView root;
  root.set_size({320, 160});
  int draws = 0;
  Rect drawn_rect{};
  Color drawn_color{};
  auto* connect = root.add_child(std::make_unique<ToolbarButton>(
      ToolbarButton::IconDraw([&](Canvas& canvas, const Rect& bounds,
                                  Color color) {
        ++draws;
        drawn_rect = bounds;
        drawn_color = color;
        canvas.fill_rect(bounds, color);
      }),
      "Connect"));
  connect->set_bounds({10, 10, 120, 28});
  CHECK(connect->label() == "Connect");
  CHECK(connect->accessible_name().empty());
  CHECK(connect->a11y_exposed());
  CHECK(connect->a11y_role() == a11y::Role::Button);
  CHECK(connect->a11y_name() == "Connect");
  CHECK(connect->label_placement() ==
        ToolbarButton::LabelPlacement::Beside);
  CHECK(connect->enabled());
  CHECK(!connect->checkable());
  CHECK(!connect->checked());
  CHECK(!connect->emphasized());
  CHECK(!connect->a11y_checkable());
  CHECK(!connect->a11y_checked());
  CHECK(connect->a11y_value().empty());

  root.layout();
  NullCanvas canvas;
  root.dispatch_paint(canvas);
  CHECK(draws == 1);
  CHECK(canvas.texts.size() == 1 && canvas.texts[0] == "Connect");
  CHECK(canvas.text_colors.size() == 1 && canvas.text_colors[0] == tc.text);
  CHECK(drawn_color == tc.text);
  CHECK(drawn_rect.w == 16 && drawn_rect.h == 16);
  CHECK(drawn_rect.x >= 0 && drawn_rect.right() <= 120);
  CHECK(drawn_rect.y == 6);  // (28 - 16) / 2
  CHECK(canvas.text_positions.size() == 1);
  CHECK(canvas.text_positions[0].x == drawn_rect.right() + 5);
  CHECK(std::fabs(canvas.text_positions[0].y - (14 + 12 * 0.35f)) < 0.01f);
  CHECK(canvas.rounded_rects > 0);

  // Explicit accessible name overrides the label; clearing it restores the
  // label fallback. Changing the label while overridden leaves the name.
  connect->set_accessible_name("Connect to server");
  CHECK(connect->accessible_name() == "Connect to server");
  CHECK(connect->a11y_name() == "Connect to server");
  connect->set_label("Retry");
  CHECK(connect->a11y_name() == "Connect to server");
  connect->set_accessible_name("");
  CHECK(connect->a11y_name() == "Retry");
  connect->set_accessible_name("Connect");
  connect->set_label("Connect");
  CHECK(connect->a11y_name() == "Connect");

  // Label below the icon.
  Rect below_icon{};
  auto* below = root.add_child(std::make_unique<ToolbarButton>(
      ToolbarButton::IconDraw([&](Canvas& canvas, const Rect& bounds,
                                  Color color) {
        below_icon = bounds;
        canvas.fill_rect(bounds, color);
      }),
      "Read-only"));
  below->set_label_placement(ToolbarButton::LabelPlacement::Below);
  CHECK(below->label_placement() == ToolbarButton::LabelPlacement::Below);
  below->set_bounds({150, 10, 120, 60});
  NullCanvas below_canvas;
  below->paint_tree(below_canvas);
  CHECK(below_canvas.texts.size() == 1 &&
        below_canvas.texts[0] == "Read-only");
  const float line_h = below_canvas.line_height(FontSpec{12});
  const float text_w = below_canvas.measure_text("Read-only", FontSpec{12});
  const float y0 = (60 - (16 + 5 + line_h)) / 2;
  CHECK(below_icon.w == 16 && below_icon.h == 16);
  CHECK(std::fabs(below_icon.x - (120 - 16) / 2) < 0.01f);
  CHECK(std::fabs(below_icon.y - y0) < 0.01f);
  CHECK(std::fabs(below_canvas.text_positions[0].x -
                  (120 - text_w) / 2) < 0.01f);
  CHECK(below_canvas.text_positions[0].y > below_icon.y + below_icon.h);

  // Built-in glyph icon.
  auto* glyph = root.add_child(
      std::make_unique<ToolbarButton>(ButtonIcon::Plus, "Add"));
  glyph->set_bounds({10, 80, 80, 28});
  NullCanvas glyph_canvas;
  glyph->paint_tree(glyph_canvas);
  CHECK(glyph_canvas.texts.size() == 1 && glyph_canvas.texts[0] == "Add");
  CHECK(glyph_canvas.strokes > 0);
  CHECK(has_color(glyph_canvas.line_colors, tc.text));
  CHECK(glyph_canvas.images == 0);

  // Image icon; clearing the label keeps the image and uses the explicit
  // accessible name.
  const uint8_t pixels[] = {
      255, 0,   0,   255, 10,  20,  30,  255,
      40,  50,  60,  255, 255, 255, 255, 255,
  };
  auto image = Image::from_rgba(pixels, 2, 2);
  CHECK(image != nullptr);
  if (image) {
    auto* image_btn = root.add_child(
        std::make_unique<ToolbarButton>(image, "Photo"));
    image_btn->set_bounds({10, 110, 100, 28});
    NullCanvas image_canvas;
    image_btn->paint_tree(image_canvas);
    CHECK(image_canvas.images == 1);
    CHECK(image_canvas.texts.size() == 1 &&
          image_canvas.texts[0] == "Photo");
    CHECK(image_canvas.last_image_dest.w == 16 &&
          image_canvas.last_image_dest.h == 16);
    image_btn->set_label("");
    image_btn->set_accessible_name("Photo preview");
    NullCanvas icon_only;
    image_btn->paint_tree(icon_only);
    CHECK(icon_only.images == 1 && icon_only.texts.empty());
    CHECK(image_btn->a11y_name() == "Photo preview");
    CHECK(std::fabs(icon_only.last_image_dest.x - 42) < 0.01f);
    CHECK(icon_only.last_image_dest.y == 6);
  }

  // Default-constructed button has no icon until one is set.
  ToolbarButton plain;
  plain.set_label("Plain");
  plain.set_bounds({0, 0, 80, 28});
  NullCanvas plain_canvas;
  plain.paint_tree(plain_canvas);
  CHECK(plain_canvas.texts.size() == 1 &&
        plain_canvas.texts[0] == "Plain");
  CHECK(plain_canvas.images == 0);
  CHECK(!has_color(plain_canvas.line_colors, tc.text));
  plain.set_icon(ButtonIcon::Close);
  NullCanvas close_canvas;
  plain.paint_tree(close_canvas);
  CHECK(has_color(close_canvas.line_colors, tc.text));
  if (image) {
    plain.set_icon(image);
    NullCanvas plain_image_canvas;
    plain.paint_tree(plain_image_canvas);
    CHECK(plain_image_canvas.images == 1);
  }
}

void test_toolbar_button_fractional_scale_paint() {
  Theme::Scope theme(classic_modern_theme());
  const ThemeColors tc = Theme::colors();
  const float old_scale = ui_scale();
  const Color background = Color::rgb(255, 255, 255);
  auto packed = [](Color c) {
    return (static_cast<uint32_t>(c.a) << 24) |
           (static_cast<uint32_t>(c.r) << 16) |
           (static_cast<uint32_t>(c.g) << 8) | c.b;
  };

  for (float scale : {1.0f, 1.25f}) {
    // Custom draw callback plus label, beside and below, at both scales.
    for (auto placement : {ToolbarButton::LabelPlacement::Beside,
                           ToolbarButton::LabelPlacement::Below}) {
      RootView root;
      root.set_size({200, 80});
      auto* bg = root.add_child(std::make_unique<SolidFillView>(background));
      bg->set_bounds({0, 0, 200, 80});
      Rect icon_bounds{};
      int draws = 0;
      auto* button = root.add_child(std::make_unique<ToolbarButton>(
          ToolbarButton::IconDraw([&](Canvas& canvas, const Rect& bounds,
                                      Color color) {
            ++draws;
            icon_bounds = bounds;
            canvas.fill_rect(bounds, color);
          }),
          "Go"));
      button->set_label_placement(placement);
      const Rect button_bounds{20, 16, 160, 48};
      button->set_bounds(button_bounds);

      const int pw = static_cast<int>(std::lround(200 * scale));
      const int ph = static_cast<int>(std::lround(80 * scale));
      Blend2DCanvas canvas;
      CHECK(canvas.attach(pw, ph, scale));
      root.invalidate();
      canvas.begin_frame();
      root.dispatch_paint(canvas);
      canvas.end_frame();
      CHECK(draws == 1);
      CHECK(icon_bounds.w == 16 && icon_bounds.h == 16);
      const float cx =
          button_bounds.x + icon_bounds.x + icon_bounds.w * 0.5f;
      const float cy =
          button_bounds.y + icon_bounds.y + icon_bounds.h * 0.5f;
      const int px = static_cast<int>(std::lround(cx * scale));
      const int py = static_cast<int>(std::lround(cy * scale));
      BLImageData data;
      bl_image_get_data(&canvas.image(), &data);
      CHECK(bl_pixel(data, px, py) == packed(tc.text));
      CHECK(bl_pixel(data, 1, 1) == packed(background));
    }

    // Image icon centered in the button and scaled with the canvas.
    {
      RootView root;
      root.set_size({200, 80});
      auto* bg = root.add_child(std::make_unique<SolidFillView>(background));
      bg->set_bounds({0, 0, 200, 80});
      const uint8_t red[] = {
          220, 30, 40, 255, 220, 30, 40, 255,
          220, 30, 40, 255, 220, 30, 40, 255,
      };
      auto image = Image::from_rgba(red, 2, 2);
      CHECK(image != nullptr);
      if (image) {
        auto* button = root.add_child(
            std::make_unique<ToolbarButton>(image, ""));
        button->set_accessible_name("Red icon");
        button->set_bounds({20, 16, 48, 32});
        const int pw = static_cast<int>(std::lround(200 * scale));
        const int ph = static_cast<int>(std::lround(80 * scale));
        Blend2DCanvas canvas;
        CHECK(canvas.attach(pw, ph, scale));
        root.invalidate();
        canvas.begin_frame();
        root.dispatch_paint(canvas);
        canvas.end_frame();
        BLImageData data;
        bl_image_get_data(&canvas.image(), &data);
        const int px = static_cast<int>(std::lround(44 * scale));
        const int py = static_cast<int>(std::lround(32 * scale));
        const Color red = Color::rgb(220, 30, 40);
        CHECK(bl_pixel(data, px, py) == packed(red));
        button->set_enabled(false);
        root.invalidate();
        canvas.begin_frame();
        root.dispatch_paint(canvas);
        canvas.end_frame();
        bl_image_get_data(&canvas.image(), &data);
        const uint32_t dim = bl_pixel(data, px, py);
        CHECK(dim != packed(red));
        const int dim_r = static_cast<int>((dim >> 16) & 0xFF);
        const int dim_g = static_cast<int>((dim >> 8) & 0xFF);
        const int dim_b = static_cast<int>(dim & 0xFF);
        CHECK(dim_g > 30 && dim_b > 40);
        CHECK(std::max({dim_r, dim_g, dim_b}) -
                  std::min({dim_r, dim_g, dim_b}) <
              std::max({220, 30, 40}) - std::min({220, 30, 40}));
      }
    }

    // A narrow button anchors the icon and label start inside its bounds.
    for (auto placement : {ToolbarButton::LabelPlacement::Beside,
                           ToolbarButton::LabelPlacement::Below}) {
      RootView root;
      root.set_size({120, 80});
      auto* bg = root.add_child(std::make_unique<SolidFillView>(background));
      bg->set_bounds({0, 0, 120, 80});
      Rect icon_bounds{};
      auto* button = root.add_child(std::make_unique<ToolbarButton>(
          ToolbarButton::IconDraw([&](Canvas& canvas, const Rect& bounds,
                                      Color color) {
            icon_bounds = bounds;
            canvas.fill_rect(bounds, color);
          }),
          "Server monitoring"));
      button->set_label_placement(placement);
      const Rect button_bounds{20, 16, 60, 28};
      button->set_bounds(button_bounds);
      const int pw = static_cast<int>(std::lround(120 * scale));
      const int ph = static_cast<int>(std::lround(80 * scale));
      Blend2DCanvas canvas;
      CHECK(canvas.attach(pw, ph, scale));
      root.invalidate();
      canvas.begin_frame();
      root.dispatch_paint(canvas);
      canvas.end_frame();
      CHECK(icon_bounds.w == 16 && icon_bounds.h == 16);
      CHECK(icon_bounds.x >= 0 &&
            icon_bounds.x + icon_bounds.w <= button_bounds.w);
      CHECK(icon_bounds.y >= 0 &&
            icon_bounds.y + icon_bounds.h <= button_bounds.h);
      const float cx =
          button_bounds.x + icon_bounds.x + icon_bounds.w * 0.5f;
      const float cy =
          button_bounds.y + icon_bounds.y + icon_bounds.h * 0.5f;
      const int px = static_cast<int>(std::lround(cx * scale));
      const int py = static_cast<int>(std::lround(cy * scale));
      BLImageData data;
      bl_image_get_data(&canvas.image(), &data);
      CHECK(bl_pixel(data, px, py) == packed(tc.text));
    }

    // An icon-only ToolbarButton with a built-in glyph paints the same
    // pixels as the unchanged IconButton at the same bounds.
    {
      auto render = [&](bool toolbar) {
        RootView root;
        root.set_size({80, 60});
        auto* bg = root.add_child(std::make_unique<SolidFillView>(background));
        bg->set_bounds({0, 0, 80, 60});
        if (toolbar) {
          auto* button = root.add_child(
              std::make_unique<ToolbarButton>(ButtonIcon::Search, ""));
          button->set_bounds({10, 10, 30, 28});
        } else {
          auto* button = root.add_child(
              std::make_unique<IconButton>(ButtonIcon::Search, "Search"));
          button->set_bounds({10, 10, 30, 28});
        }
        const int pw = static_cast<int>(std::lround(80 * scale));
        const int ph = static_cast<int>(std::lround(60 * scale));
        Blend2DCanvas canvas;
        CHECK(canvas.attach(pw, ph, scale));
        root.invalidate();
        canvas.begin_frame();
        root.dispatch_paint(canvas);
        canvas.end_frame();
        BLImageData data;
        bl_image_get_data(&canvas.image(), &data);
        std::vector<uint32_t> out;
        out.reserve(static_cast<size_t>(pw) * static_cast<size_t>(ph));
        for (int y = 0; y < ph; ++y)
          for (int x = 0; x < pw; ++x) out.push_back(bl_pixel(data, x, y));
        return out;
      };
      CHECK(render(false) == render(true));
    }
  }
  set_ui_scale(old_scale);
}

void test_toolbar_button_theme_and_states() {
  ThemeColors custom = classic_modern_theme();
  custom.text = Color::rgb(17, 23, 29);
  custom.text_disabled = Color::rgb(71, 79, 87);
  custom.button = Color::rgb(201, 203, 205);
  custom.button_hover = Color::rgb(211, 213, 215);
  custom.button_down = Color::rgb(221, 223, 225);
  custom.button_disabled = Color::rgb(231, 233, 235);
  custom.control_border = Color::rgb(241, 243, 245);
  custom.bevel_light = Color::rgb(251, 252, 253);
  custom.bevel_shadow = Color::rgb(101, 103, 105);
  custom.accent = Color::rgb(111, 113, 115);
  custom.accent_strong = Color::rgb(121, 123, 125);
  Theme::Scope theme(custom);

  RootView root;
  root.set_size({240, 160});
  Color icon_color{};
  auto* button = root.add_child(std::make_unique<ToolbarButton>(
      ToolbarButton::IconDraw([&](Canvas&, const Rect&, Color color) {
        icon_color = color;
      }),
      "Lock"));
  button->set_bounds({10, 10, 120, 28});

  // Emphasized state paints with the theme accent and reports the default
  // action in accessibility.
  button->set_emphasized(true);
  CHECK(button->emphasized());
  CHECK(button->a11y_default_action());
  auto tree = a11y::snapshot(root);
  CHECK(tree.children.size() == 1);
  if (tree.children.size() == 1) {
    CHECK(tree.children[0].role == a11y::Role::Button);
    CHECK(tree.children[0].name == "Lock");
    CHECK(tree.children[0].default_action);
  }
  NullCanvas emphasized;
  button->paint_tree(emphasized);
  CHECK(icon_color == custom.text);
  CHECK(has_color(emphasized.text_colors, custom.text));
  CHECK(has_color(emphasized.rounded_colors, custom.accent_strong));
  bool emphasized_face = false;
  for (const auto& [top, bottom] : emphasized.gradient_colors) {
    if (top == mix(colors::kWhite, custom.accent, 0.02f) &&
        bottom == mix(colors::kWhite, custom.accent, 0.14f))
      emphasized_face = true;
  }
  CHECK(emphasized_face);

  // Disabled state uses the theme disabled colors for the face and content.
  button->set_emphasized(false);
  button->set_enabled(false);
  CHECK(!button->enabled());
  CHECK(!button->a11y_enabled());
  NullCanvas disabled;
  button->paint_tree(disabled);
  CHECK(icon_color == custom.text_disabled);
  CHECK(has_color(disabled.text_colors, custom.text_disabled));
  CHECK(!has_color(disabled.text_colors, custom.text));
  CHECK(has_color(disabled.rounded_colors, custom.bevel_shadow));
  bool disabled_face = false;
  for (const auto& [top, bottom] : disabled.gradient_colors) {
    if (top == mix(custom.button_disabled, custom.bevel_light, 0.35f) &&
        bottom == custom.button_disabled)
      disabled_face = true;
  }
  CHECK(disabled_face);

  // Focus outline comes from the shared button style in the theme text color.
  button->set_enabled(true);
  root.set_focus(button);
  NullCanvas focused;
  button->paint_tree(focused);
  CHECK(has_color(focused.fill_colors, custom.text));
  CHECK(icon_color == custom.text);

  // Checked state paints active using the theme button_down colors.
  button->set_checkable(true);
  button->set_checked(true);
  root.set_focus(nullptr);
  NullCanvas active;
  button->paint_tree(active);
  CHECK(button->checked());
  CHECK(!button->a11y_default_action());
  CHECK(has_color(active.rounded_colors,
                  mix(custom.control_border, custom.text, 0.18f)));
  bool active_face = false;
  for (const auto& [top, bottom] : active.gradient_colors) {
    if (bottom == custom.button_down) active_face = true;
  }
  CHECK(active_face);

  // Hover and pressed faces follow the existing theme button colors.
  button->set_checked(false);
  root.dispatch_mouse(mouse(MouseKind::Move, 20, 20));
  NullCanvas hovered;
  button->paint_tree(hovered);
  bool hover_face = false;
  for (const auto& [top, bottom] : hovered.gradient_colors) {
    if (top == mix(custom.button_hover, custom.bevel_light, 0.42f) &&
        bottom == custom.button_hover)
      hover_face = true;
  }
  CHECK(hover_face);
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 20, MouseButton::Left));
  NullCanvas pressed;
  button->paint_tree(pressed);
  bool pressed_face = false;
  for (const auto& [top, bottom] : pressed.gradient_colors) {
    if (top == mix(custom.button_down, custom.bevel_light, 0.10f) &&
        bottom == custom.button_down)
      pressed_face = true;
  }
  CHECK(pressed_face);
  root.dispatch_mouse(mouse(MouseKind::Up, 20, 20, MouseButton::Left));
}

void test_toolbar_button_mouse_focus_keyboard() {
  RootView root;
  root.set_size({400, 200});
  auto* field = root.add_child(std::make_unique<TextField>());
  field->set_bounds({10, 10, 200, 30});
  auto* button = root.add_child(
      std::make_unique<ToolbarButton>(ButtonIcon::Plus, "Run"));
  button->set_bounds({10, 50, 100, 28});
  int clicks = 0;
  button->set_on_click([&] { ++clicks; });

  root.dispatch_mouse(mouse(MouseKind::Down, 20, 60, MouseButton::Left));
  CHECK(clicks == 0);
  root.dispatch_mouse(mouse(MouseKind::Move, 20, 60));
  root.dispatch_mouse(mouse(MouseKind::Up, 20, 60, MouseButton::Left));
  CHECK(clicks == 1);

  // Drag off and release outside: no click.
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 60, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Move, 380, 180));
  root.dispatch_mouse(mouse(MouseKind::Up, 380, 180, MouseButton::Left));
  CHECK(clicks == 1);

  // Non-left button ignored.
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 60, MouseButton::Right));
  root.dispatch_mouse(mouse(MouseKind::Up, 20, 60, MouseButton::Right));
  CHECK(clicks == 1);

  // Standard button focus: Tab reaches it; mouse press clears focus instead
  // of focusing the button.
  root.dispatch_key(key_down(kKeyTab));
  CHECK(root.focused() == field);
  root.dispatch_key(key_down(kKeyTab));
  CHECK(root.focused() == button);
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 60, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 20, 60, MouseButton::Left));
  CHECK(clicks == 2);
  CHECK(root.focused() == nullptr);

  // Enter activates on key-down once.
  root.set_focus(button);
  root.dispatch_key(key_down(kKeyEnter));
  CHECK(clicks == 3);
  root.dispatch_key(key_up(kKeyEnter));
  CHECK(clicks == 3);

  // Space activates on Char ' ', not on Down; Down + Char + Up is one click.
  root.dispatch_key(key_down(kKeySpace));
  CHECK(clicks == 3);
  root.dispatch_key(char_key(' '));
  CHECK(clicks == 4);
  root.dispatch_key(key_up(kKeySpace));
  CHECK(clicks == 4);
  press_key(root, kKeySpace, ' ');
  CHECK(clicks == 5);

  // A handler that moves focus must not let the Space Char leak into the
  // newly focused text widget.
  int moved = 0;
  button->set_on_click([&] {
    ++clicks;
    ++moved;
    root.set_focus(field);
  });
  root.set_focus(button);
  press_key(root, kKeySpace, ' ');
  CHECK(clicks == 6 && moved == 1);
  CHECK(root.focused() == field);
  CHECK(field->text().empty());

  // Same check with a TextArea.
  {
    RootView area_root;
    area_root.set_size({400, 200});
    auto* area = area_root.add_child(std::make_unique<TextArea>());
    area->set_bounds({10, 10, 200, 60});
    area->set_text("hello");
    auto* area_button = area_root.add_child(
        std::make_unique<ToolbarButton>(ButtonIcon::Search, "Pick"));
    area_button->set_bounds({10, 100, 100, 28});
    int count = 0;
    area_button->set_on_click([&] {
      ++count;
      area_root.set_focus(area);
    });
    area_root.set_focus(area_button);
    press_key(area_root, kKeySpace, ' ');
    CHECK(count == 1);
    CHECK(area_root.focused() == area);
    CHECK(area->text() == "hello");
  }

  // Disabled button ignores keyboard and mouse and is skipped by Tab.
  root.set_focus(button);
  button->set_enabled(false);
  CHECK(!button->enabled());
  root.dispatch_key(key_down(kKeyEnter));
  press_key(root, kKeySpace, ' ');
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 60, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 20, 60, MouseButton::Left));
  CHECK(clicks == 6 && moved == 1);
  root.set_focus(field);
  root.dispatch_key(key_down(kKeyTab));
  CHECK(root.focused() == field);
}

void test_toolbar_button_space_arming() {
  RootView root;
  root.set_size({300, 160});
  auto* button = root.add_child(
      std::make_unique<ToolbarButton>(ButtonIcon::Plus, "Act"));
  button->set_bounds({10, 10, 100, 28});
  int clicks = 0;
  button->set_on_click([&] { ++clicks; });
  root.set_focus(button);

  // Char ' ' without this button's Space Down does nothing.
  root.dispatch_key(char_key(' '));
  CHECK(clicks == 0);

  // Down, Char, Up activates once; a second Char needs a new Down.
  root.dispatch_key(key_down(kKeySpace));
  CHECK(clicks == 0);
  root.dispatch_key(char_key(' '));
  CHECK(clicks == 1);
  root.dispatch_key(char_key(' '));
  CHECK(clicks == 1);
  root.dispatch_key(key_up(kKeySpace));
  CHECK(clicks == 1);

  // Up forgets a pending Space Down.
  root.dispatch_key(key_down(kKeySpace));
  root.dispatch_key(key_up(kKeySpace));
  root.dispatch_key(char_key(' '));
  CHECK(clicks == 1);

  // Any Char forgets a pending Space Down.
  root.dispatch_key(key_down(kKeySpace));
  root.dispatch_key(char_key('a'));
  root.dispatch_key(char_key(' '));
  CHECK(clicks == 1);
  root.dispatch_key(key_up(kKeySpace));

  // Loss of focus forgets a pending Space Down.
  root.dispatch_key(key_down(kKeySpace));
  root.set_focus(nullptr);
  root.set_focus(button);
  root.dispatch_key(char_key(' '));
  CHECK(clicks == 1);
  root.dispatch_key(key_up(kKeySpace));

  // Disabling forgets a pending Space Down.
  root.dispatch_key(key_down(kKeySpace));
  button->set_enabled(false);
  button->set_enabled(true);
  root.set_focus(button);
  CHECK(root.focused() == button);
  root.dispatch_key(char_key(' '));
  CHECK(clicks == 1);
  root.dispatch_key(key_up(kKeySpace));
  press_key(root, kKeySpace, ' ');
  CHECK(clicks == 2);

  // A real dialog answered with Space must not reopen from the toolbar
  // button that opened it.
  {
    RootView dialog_root;
    dialog_root.set_size({400, 300});
    auto* open = dialog_root.add_child(
        std::make_unique<ToolbarButton>(ButtonIcon::Plus, "Open"));
    open->set_bounds({10, 10, 100, 28});
    int opened = 0;
    int results = 0;
    bool last_result = false;
    open->set_on_click([&] {
      ++opened;
      show_confirm(dialog_root, "Confirm", "Proceed?",
                   {.on_result = [&](bool ok) {
                     ++results;
                     last_result = ok;
                   }});
    });
    dialog_root.set_focus(open);
    press_key(dialog_root, kKeySpace, ' ');
    CHECK(opened == 1);
    CHECK(results == 0);
    CHECK(dialog_root.focus_trap() != nullptr);
    press_key(dialog_root, kKeySpace, ' ');
    CHECK(opened == 1);
    CHECK(results == 1 && last_result);
    CHECK(dialog_root.focus_trap() == nullptr);
    CHECK(dialog_root.focused() == open);
  }

  // A regular button that focuses the toolbar button with Space must not
  // let the trailing Char activate the toolbar button.
  {
    RootView focus_root;
    focus_root.set_size({300, 160});
    auto* focuser = focus_root.add_child(std::make_unique<Button>("Focus"));
    focuser->set_bounds({10, 10, 80, 28});
    auto* target = focus_root.add_child(
        std::make_unique<ToolbarButton>(ButtonIcon::Plus, "Run"));
    target->set_bounds({10, 60, 100, 28});
    int focuser_clicks = 0;
    int target_clicks = 0;
    focuser->set_on_click([&] {
      ++focuser_clicks;
      focus_root.set_focus(target);
    });
    target->set_on_click([&] { ++target_clicks; });
    focus_root.set_focus(focuser);
    press_key(focus_root, kKeySpace, ' ');
    CHECK(focuser_clicks == 1);
    CHECK(target_clicks == 0);
    CHECK(focus_root.focused() == target);
  }
}

void test_toolbar_button_narrow_layout() {
  RootView root;
  root.set_size({160, 100});
  Rect icon{};
  auto* beside = root.add_child(std::make_unique<ToolbarButton>(
      ToolbarButton::IconDraw(
          [&](Canvas&, const Rect& bounds, Color) { icon = bounds; }),
      "Server monitoring"));
  beside->set_bounds({10, 10, 60, 28});
  NullCanvas canvas;
  beside->paint_tree(canvas);
  CHECK(icon.w == 16 && icon.h == 16);
  CHECK(icon.x > 0 && icon.x <= 8);
  CHECK(icon.right() <= 60);
  CHECK(canvas.texts.size() == 1 && canvas.texts[0] == "Server monitoring");
  CHECK(canvas.text_positions.size() == 1);
  CHECK(canvas.text_positions[0].x > icon.right());
  CHECK(canvas.text_positions[0].x < 60);

  Rect below_icon{};
  auto* below = root.add_child(std::make_unique<ToolbarButton>(
      ToolbarButton::IconDraw(
          [&](Canvas&, const Rect& bounds, Color) { below_icon = bounds; }),
      "Server monitoring"));
  below->set_label_placement(ToolbarButton::LabelPlacement::Below);
  below->set_bounds({90, 10, 60, 24});
  NullCanvas below_canvas;
  below->paint_tree(below_canvas);
  CHECK(below_icon.w == 16 && below_icon.h == 16);
  CHECK(below_icon.x >= 0 && below_icon.right() <= 60);
  CHECK(below_icon.y > 0 && below_icon.y <= 8);
  CHECK(below_icon.bottom() <= 24);
  CHECK(below_canvas.texts.size() == 1 &&
        below_canvas.texts[0] == "Server monitoring");
  CHECK(below_canvas.text_positions.size() == 1);
  CHECK(below_canvas.text_positions[0].y > below_icon.bottom());

  auto* plain = root.add_child(std::make_unique<ToolbarButton>());
  plain->set_label("Server monitoring");
  plain->set_bounds({10, 60, 60, 28});
  NullCanvas plain_canvas;
  plain->paint_tree(plain_canvas);
  CHECK(plain_canvas.text_positions.size() == 1);
  CHECK(plain_canvas.text_positions[0].x > 0);
  CHECK(plain_canvas.text_positions[0].x < 60);
}

void test_toolbar_button_preferred_size() {
  Theme::Scope theme(classic_modern_theme());
  const float old_scale = ui_scale();
  const FontSpec font{12};
  constexpr float kPad = 4.0f;
  constexpr float kIcon = 16.0f;
  constexpr float kGap = 5.0f;
  constexpr float kBaselineFactor = 0.35f;

  class MeasuredCanvas final : public Canvas {
   public:
    using Canvas::draw_text;
    using Canvas::line_height;
    using Canvas::measure_text;
    std::vector<std::string> texts;
    std::vector<Point> text_positions;
    void fill_rect(const Rect&, Color) override {}
    void stroke_rect(const Rect&, Color, float) override {}
    void fill_rounded_rect(const Rect&, float, Color) override {}
    void stroke_line(Point, Point, Color, float) override {}
    void draw_text(std::string_view s, Point origin, const FontSpec&,
                   Color) override {
      texts.emplace_back(s);
      text_positions.push_back(origin);
    }
    float measure_text(std::string_view s, const FontSpec& f) override {
      return measure_ui_text(s, f);
    }
    float line_height(const FontSpec& f) override {
      return ui_line_height(f);
    }
    void draw_image(const Image&, const Rect&) override {}
    void push_clip(const Rect&) override {}
    void pop_clip() override {}
    void save() override {}
    void restore() override {}
    void translate(Point) override {}
  };

  const char* text = "Server monitoring";
  for (float scale : {1.0f, 1.25f}) {
    set_ui_scale(scale);
    const float tw = measure_ui_text(text, font);
    const float line_h = ui_line_height(font);
    CHECK(tw > 0.0f && line_h > 0.0f);

    // Label beside the icon.
    Rect icon_bounds{};
    auto* beside = new ToolbarButton(
        ToolbarButton::IconDraw([&](Canvas&, const Rect& bounds, Color) {
          icon_bounds = bounds;
        }),
        text);
    std::unique_ptr<ToolbarButton> beside_owner(beside);
    const Size beside_size = beside->preferred_size();
    CHECK(std::fabs(beside_size.w - (kIcon + kGap + tw + 2 * kPad)) <
          0.02f);
    CHECK(std::fabs(beside_size.h -
                    (std::max(kIcon, line_h) + 2 * kPad)) < 0.02f);
    beside->set_bounds({0, 0, beside_size.w, beside_size.h});
    MeasuredCanvas canvas;
    beside->paint_tree(canvas);
    CHECK(canvas.texts.size() == 1 && canvas.texts[0] == text);
    if (canvas.text_positions.size() == 1) {
      const Point origin = canvas.text_positions[0];
      CHECK(icon_bounds.x >= kPad - 0.02f);
      CHECK(icon_bounds.y >= kPad - 0.02f);
      CHECK(icon_bounds.right() <= beside_size.w - kPad + 0.02f);
      CHECK(icon_bounds.bottom() <= beside_size.h - kPad + 0.02f);
      CHECK(origin.x >= icon_bounds.right() + kGap - 0.02f);
      CHECK(origin.x >= kPad - 0.02f);
      CHECK(origin.x + tw <= beside_size.w - kPad + 0.02f);
      CHECK(origin.y > icon_bounds.y && origin.y < beside_size.h);
      CHECK(std::fabs(origin.x - (kPad + kIcon + kGap)) < 0.02f);
      const float line_top =
          origin.y - line_h * 0.5f - font.size * kBaselineFactor;
      CHECK(line_top >= kPad - 0.02f);
      CHECK(line_top + line_h <= beside_size.h - kPad + 0.02f);
    }

    // One pixel less width cannot hold padding on both sides.
    beside->set_bounds({0, 0, beside_size.w - 1.0f, beside_size.h});
    MeasuredCanvas tight;
    beside->paint_tree(tight);
    CHECK(tight.text_positions.size() == 1);
    if (tight.text_positions.size() == 1) {
      const float label_x = tight.text_positions[0].x;
      const float left_pad = icon_bounds.x;
      const float right_pad = (beside_size.w - 1.0f) - (label_x + tw);
      CHECK(left_pad < kPad - 0.02f);
      CHECK(right_pad < kPad - 0.02f);
    }

    // Label below the icon.
    beside->set_label_placement(ToolbarButton::LabelPlacement::Below);
    const Size below_size = beside->preferred_size();
    CHECK(std::fabs(below_size.w -
                    (std::max(kIcon, tw) + 2 * kPad)) < 0.02f);
    CHECK(std::fabs(below_size.h -
                    (kIcon + kGap + line_h + 2 * kPad)) < 0.02f);
    beside->set_bounds({0, 0, below_size.w, below_size.h});
    MeasuredCanvas below_canvas;
    beside->paint_tree(below_canvas);
    CHECK(below_canvas.texts.size() == 1 && below_canvas.texts[0] == text);
    if (below_canvas.text_positions.size() == 1) {
      const Point origin = below_canvas.text_positions[0];
      CHECK(icon_bounds.x >= kPad - 0.02f);
      CHECK(icon_bounds.right() <= below_size.w - kPad + 0.02f);
      CHECK(std::fabs(icon_bounds.y - kPad) < 0.02f);
      CHECK(origin.x >= kPad - 0.02f);
      CHECK(origin.x + tw <= below_size.w - kPad + 0.02f);
      CHECK(origin.y > icon_bounds.bottom() + kGap - 0.02f);
      CHECK(origin.y < below_size.h - kPad + 0.02f);
      CHECK(std::fabs(origin.y -
                      (kPad + kIcon + kGap + line_h * 0.5f +
                       font.size * kBaselineFactor)) < 0.02f);
      const float line_top =
          origin.y - line_h * 0.5f - font.size * kBaselineFactor;
      CHECK(std::fabs(line_top - (icon_bounds.bottom() + kGap)) < 0.02f);
      CHECK(line_top + line_h <= below_size.h - kPad + 0.02f);
    }
    beside->set_bounds({0, 0, below_size.w - 1.0f, below_size.h});
    MeasuredCanvas below_tight;
    beside->paint_tree(below_tight);
    CHECK(below_tight.text_positions.size() == 1);
    if (below_tight.text_positions.size() == 1) {
      const float x = below_tight.text_positions[0].x;
      const float right_pad = (below_size.w - 1.0f) - (x + tw);
      CHECK(x < kPad - 0.02f);
      CHECK(right_pad < kPad - 0.02f);
    }
    beside_owner.reset();

    // Label without an icon.
    {
      ToolbarButton plain;
      plain.set_label("Plain label");
      const float pw = measure_ui_text("Plain label", font);
      const Size size = plain.preferred_size();
      CHECK(std::fabs(size.w - (pw + 2 * kPad)) < 0.02f);
      CHECK(std::fabs(size.h - (line_h + 2 * kPad)) < 0.02f);
      plain.set_bounds({0, 0, size.w, size.h});
      MeasuredCanvas plain_canvas;
      plain.paint_tree(plain_canvas);
      CHECK(plain_canvas.texts.size() == 1);
      if (plain_canvas.text_positions.size() == 1) {
        const Point origin = plain_canvas.text_positions[0];
        CHECK(origin.x >= kPad - 0.02f);
        CHECK(origin.x + pw <= size.w - kPad + 0.02f);
        const float line_top =
            origin.y - line_h * 0.5f - font.size * kBaselineFactor;
        CHECK(line_top >= kPad - 0.02f);
        CHECK(line_top + line_h <= size.h - kPad + 0.02f);
      }
      plain.set_bounds({0, 0, size.w - 1.0f, size.h});
      MeasuredCanvas plain_tight;
      plain.paint_tree(plain_tight);
      CHECK(plain_tight.text_positions.size() == 1);
      if (plain_tight.text_positions.size() == 1) {
        const float x = plain_tight.text_positions[0].x;
        CHECK(x < kPad - 0.02f);
        CHECK((size.w - 1.0f) - (x + pw) < kPad - 0.02f);
      }
    }

    // Icon without a label.
    {
      Rect only_icon{};
      ToolbarButton icon_only(
          ToolbarButton::IconDraw([&](Canvas&, const Rect& bounds, Color) {
            only_icon = bounds;
          }),
          "");
      const Size size = icon_only.preferred_size();
      CHECK(std::fabs(size.w - (kIcon + 2 * kPad)) < 0.02f);
      CHECK(std::fabs(size.h - (kIcon + 2 * kPad)) < 0.02f);
      icon_only.set_bounds({0, 0, size.w, size.h});
      MeasuredCanvas icon_canvas;
      icon_only.paint_tree(icon_canvas);
      CHECK(icon_canvas.texts.empty());
      CHECK(std::fabs(only_icon.x - kPad) < 0.02f);
      CHECK(std::fabs(only_icon.y - kPad) < 0.02f);
      icon_only.set_bounds({0, 0, size.w - 1.0f, size.h});
      MeasuredCanvas icon_tight;
      icon_only.paint_tree(icon_tight);
      CHECK(only_icon.x < kPad - 0.02f);
      CHECK((size.w - 1.0f) - only_icon.right() < kPad - 0.02f);
    }
  }

  // The size follows label, icon and placement changes, and works without
  // a canvas before the first paint.
  set_ui_scale(1.0f);
  const float line_h = ui_line_height(font);
  ToolbarButton button;
  const Size empty = button.preferred_size();
  CHECK(std::fabs(empty.w - 2 * kPad) < 0.02f);
  CHECK(std::fabs(empty.h - 2 * kPad) < 0.02f);

  button.set_label("One");
  const Size short_label = button.preferred_size();
  CHECK(std::fabs(short_label.w -
                  (measure_ui_text("One", font) + 2 * kPad)) < 0.02f);
  button.set_label("A much longer label");
  const Size long_label = button.preferred_size();
  const float long_w = measure_ui_text("A much longer label", font);
  CHECK(long_label.w > short_label.w);
  CHECK(std::fabs(long_label.w - (long_w + 2 * kPad)) < 0.02f);
  CHECK(std::fabs(long_label.h - (line_h + 2 * kPad)) < 0.02f);

  button.set_icon(ButtonIcon::Plus);
  const Size beside = button.preferred_size();
  CHECK(std::fabs(beside.w - (kIcon + kGap + long_w + 2 * kPad)) < 0.02f);
  CHECK(std::fabs(beside.h -
                  (std::max(kIcon, line_h) + 2 * kPad)) < 0.02f);

  button.set_label_placement(ToolbarButton::LabelPlacement::Below);
  const Size below = button.preferred_size();
  CHECK(std::fabs(below.w - (std::max(kIcon, long_w) + 2 * kPad)) < 0.02f);
  CHECK(std::fabs(below.h -
                  (kIcon + kGap + line_h + 2 * kPad)) < 0.02f);

  button.set_icon(std::shared_ptr<const Image>{});
  const Size no_icon = button.preferred_size();
  CHECK(std::fabs(no_icon.w - (long_w + 2 * kPad)) < 0.02f);
  CHECK(std::fabs(no_icon.h - (line_h + 2 * kPad)) < 0.02f);

  set_ui_scale(old_scale);
}

void test_toolbar_button_disabled_image() {
  ThemeColors custom = classic_modern_theme();
  custom.button_disabled = Color::rgb(231, 233, 235);
  Theme::Scope theme(custom);

  RootView root;
  root.set_size({160, 80});
  const uint8_t red[] = {
      220, 30, 40, 255, 220, 30, 40, 255,
      220, 30, 40, 255, 220, 30, 40, 255,
  };
  auto image = Image::from_rgba(red, 2, 2);
  CHECK(image != nullptr);
  if (!image) return;
  auto* button = root.add_child(std::make_unique<ToolbarButton>(image, ""));
  button->set_accessible_name("Red icon");
  button->set_bounds({10, 10, 80, 32});

  NullCanvas enabled;
  button->paint_tree(enabled);
  CHECK(enabled.images == 1);
  bool enabled_wash = false;
  for (const Color& c : enabled.fill_colors) {
    if (c.r == custom.button_disabled.r &&
        c.g == custom.button_disabled.g &&
        c.b == custom.button_disabled.b && c.a < 255)
      enabled_wash = true;
  }
  CHECK(!enabled_wash);

  button->set_enabled(false);
  NullCanvas disabled;
  button->paint_tree(disabled);
  CHECK(disabled.images == 1);
  bool disabled_wash = false;
  for (size_t i = 0; i < disabled.fill_colors.size(); ++i) {
    const Color& c = disabled.fill_colors[i];
    if (c.r == custom.button_disabled.r &&
        c.g == custom.button_disabled.g &&
        c.b == custom.button_disabled.b && c.a > 0 && c.a < 255 &&
        i < disabled.fill_bounds.size()) {
      const Rect& r = disabled.fill_bounds[i];
      if (r.x == 32 && r.y == 8 && r.w == 16 && r.h == 16)
        disabled_wash = true;
    }
  }
  CHECK(disabled_wash);
}

void test_toolbar_button_lifetimes() {
  // A click handler may delete its own button.
  {
    RootView root;
    root.set_size({200, 100});
    auto* button =
        root.add_child(std::make_unique<ToolbarButton>(ButtonIcon::Plus, "Bye"));
    button->set_bounds({10, 10, 100, 28});
    std::string seen;
    button->set_on_click([&root, &seen, button, tag = std::string(64, 'x')] {
      root.remove_child(button);
      seen = tag;
    });
    root.dispatch_mouse(mouse(MouseKind::Down, 20, 20, MouseButton::Left));
    root.dispatch_mouse(mouse(MouseKind::Up, 20, 20, MouseButton::Left));
    CHECK(seen == std::string(64, 'x'));
    CHECK(root.children().empty());
  }

  // Delete on Enter and on Space Char; the remaining events must be safe.
  {
    RootView root;
    root.set_size({200, 100});
    auto* enter_button = root.add_child(
        std::make_unique<ToolbarButton>(ButtonIcon::Plus, "Enter"));
    enter_button->set_bounds({10, 10, 100, 28});
    int enters = 0;
    enter_button->set_on_click([&] {
      ++enters;
      root.remove_child(enter_button);
    });
    root.set_focus(enter_button);
    root.dispatch_key(key_down(kKeyEnter));
    root.dispatch_key(key_up(kKeyEnter));
    CHECK(enters == 1);
    CHECK(root.children().empty());
    CHECK(root.focused() == nullptr);

    auto* space_button = root.add_child(
        std::make_unique<ToolbarButton>(ButtonIcon::Search, "Space"));
    space_button->set_bounds({10, 10, 100, 28});
    int spaces = 0;
    space_button->set_on_click([&] {
      ++spaces;
      root.remove_child(space_button);
    });
    root.set_focus(space_button);
    root.dispatch_key(key_down(kKeySpace));
    CHECK(spaces == 0);
    root.dispatch_key(char_key(' '));
    root.dispatch_key(key_up(kKeySpace));
    CHECK(spaces == 1);
    CHECK(root.children().empty());
  }

  // A handler may delete the window from Enter or Space.
  {
    auto root = std::make_unique<RootView>();
    root->set_size({200, 100});
    auto* button = root->add_child(
        std::make_unique<ToolbarButton>(ButtonIcon::Plus, "Close"));
    button->set_bounds({10, 10, 100, 28});
    int clicks = 0;
    button->set_on_click([&] {
      ++clicks;
      root.reset();
    });
    root->set_focus(button);
    CHECK(root->dispatch_key(key_down(kKeyEnter)));
    CHECK(clicks == 1);
    CHECK(root == nullptr);
  }
  {
    auto root = std::make_unique<RootView>();
    root->set_size({200, 100});
    auto* button = root->add_child(
        std::make_unique<ToolbarButton>(ButtonIcon::Search, "Close"));
    button->set_bounds({10, 10, 100, 28});
    int clicks = 0;
    button->set_on_click([&] {
      ++clicks;
      root.reset();
    });
    root->set_focus(button);
    CHECK(root->dispatch_key(key_down(kKeySpace)));
    CHECK(clicks == 0);
    CHECK(root->dispatch_key(char_key(' ')));
    CHECK(clicks == 1);
    CHECK(root == nullptr);
  }
}

void test_toolbar_button_checkable_a11y() {
  class MockSink final : public a11y::ChangeSink {
   public:
    std::vector<std::vector<a11y::ChangeEvent>> batches;
    void on_changes(const std::vector<a11y::ChangeEvent>& events) override {
      batches.push_back(events);
    }
  };

  RootView root;
  root.set_size({300, 200});
  auto* button = root.add_child(
      std::make_unique<ToolbarButton>(ButtonIcon::Search, "Read-only"));
  button->set_bounds({10, 10, 140, 28});
  int clicks = 0;
  int seen_count = 0;
  bool seen_checked = false;
  button->set_on_click([&] {
    ++clicks;
    ++seen_count;
    seen_checked = button->checked();
  });

  CHECK(!button->checkable());
  CHECK(!button->checked());
  CHECK(!button->a11y_checkable());
  CHECK(!button->a11y_checked());
  CHECK(button->a11y_value().empty());
  CHECK(a11y::has_action(button->a11y_actions(), a11y::Action::Press));
  CHECK(!a11y::has_action(button->a11y_actions(), a11y::Action::Toggle));
  button->click();
  CHECK(clicks == 1 && !button->checked());
  button->set_checked(true);
  CHECK(!button->checked());

  MockSink sink;
  a11y::set_change_sink(&sink);
  auto pump = [] {
    detail::pump_loop_for_test(std::chrono::steady_clock::now());
  };

  button->set_checkable(true);
  pump();
  sink.batches.clear();
  CHECK(button->checkable());
  CHECK(!button->checked());
  CHECK(button->a11y_checkable());
  CHECK(!button->a11y_checked());
  CHECK(button->a11y_value() == "unchecked");
  CHECK(a11y::has_action(button->a11y_actions(), a11y::Action::Press));
  CHECK(a11y::has_action(button->a11y_actions(), a11y::Action::Toggle));

  // Programmatic set_checked updates state and notifies without on_click.
  button->set_checked(true);
  pump();
  CHECK(button->checked() && button->a11y_checked());
  CHECK(button->a11y_value() == "checked");
  CHECK(clicks == 1);
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    const a11y::ChangeEvent& e = sink.batches[0][0];
    CHECK(e.node_id == button->a11y_id());
    CHECK(e.changes == (a11y::Change::Checked | a11y::Change::Value));
  }
  sink.batches.clear();

  // Programmatic set_checked does not run the handler.
  button->set_checked(false);
  pump();
  CHECK(!button->checked() && clicks == 1);
  sink.batches.clear();
  button->set_checked(true);
  pump();
  CHECK(button->checked() && clicks == 1);
  sink.batches.clear();

  // click flips before the handler runs, once.
  button->click();
  pump();
  CHECK(!button->checked() && clicks == 2 && seen_count == 2 &&
        !seen_checked);
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    const a11y::ChangeEvent& e = sink.batches[0][0];
    CHECK(e.node_id == button->a11y_id());
    CHECK(e.changes == (a11y::Change::Checked | a11y::Change::Value));
  }
  sink.batches.clear();

  // Mouse click flips once on release inside.
  root.dispatch_mouse(mouse(MouseKind::Down, 20, 20, MouseButton::Left));
  CHECK(!button->checked() && clicks == 2);
  root.dispatch_mouse(mouse(MouseKind::Up, 20, 20, MouseButton::Left));
  CHECK(button->checked() && clicks == 3 && seen_checked);
  pump();
  sink.batches.clear();

  // Keyboard Enter and Space flip once each and run the handler once.
  root.set_focus(button);
  press_key(root, kKeyEnter);
  CHECK(!button->checked() && clicks == 4 && !seen_checked);
  pump();
  sink.batches.clear();
  press_key(root, kKeySpace, ' ');
  CHECK(button->checked() && clicks == 5 && seen_checked);
  pump();
  sink.batches.clear();

  a11y::Node tree = a11y::snapshot(root);
  CHECK(tree.children.size() == 1);
  if (tree.children.size() == 1) {
    const a11y::Node& node = tree.children[0];
    CHECK(node.role == a11y::Role::Button);
    CHECK(node.name == "Read-only");
    CHECK(node.checkable && node.checked);
    CHECK(node.value == "checked");
    CHECK(a11y::has_action(node.actions, a11y::Action::Press));
    CHECK(a11y::has_action(node.actions, a11y::Action::Toggle));
  }

  const uint64_t id = button->a11y_id();
  CHECK(a11y::perform(root, id, a11y::Action::Press, {}, 0.0));
  CHECK(!button->checked() && clicks == 6 && !seen_checked);
  CHECK(a11y::perform(root, id, a11y::Action::Toggle, {}, 0.0));
  CHECK(button->checked() && clicks == 7 && seen_checked);
  pump();
  sink.batches.clear();

  // Name notifications follow the effective accessible name.
  button->set_accessible_name("Read only mode");
  pump();
  CHECK(button->a11y_name() == "Read only mode");
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    const a11y::ChangeEvent& e = sink.batches[0][0];
    CHECK(e.node_id == id);
    CHECK(e.changes == a11y::Change::Name);
  }
  sink.batches.clear();
  button->set_label("Locked");
  pump();
  CHECK(button->a11y_name() == "Read only mode");
  CHECK(sink.batches.empty());
  button->set_accessible_name("");
  pump();
  CHECK(button->a11y_name() == "Locked");
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    const a11y::ChangeEvent& e = sink.batches[0][0];
    CHECK(e.node_id == id);
    CHECK(e.changes == a11y::Change::Name);
  }
  sink.batches.clear();

  // Enabled changes notify, and disabled actions/keys do nothing.
  button->set_enabled(false);
  pump();
  CHECK(sink.batches.size() == 1 && sink.batches[0].size() == 1);
  if (!sink.batches.empty() && sink.batches[0].size() == 1) {
    const a11y::ChangeEvent& e = sink.batches[0][0];
    CHECK(e.node_id == id);
    CHECK(e.changes == a11y::Change::Enabled);
  }
  sink.batches.clear();
  CHECK(!a11y::perform(root, id, a11y::Action::Press, {}, 0.0));
  CHECK(!a11y::perform(root, id, a11y::Action::Toggle, {}, 0.0));
  button->click();
  press_key(root, kKeyEnter);
  press_key(root, kKeySpace, ' ');
  CHECK(button->checked() && clicks == 7);
  pump();
  sink.batches.clear();

  // Turning checkable off clears checked and removes the Toggle action.
  button->set_enabled(true);
  button->set_checkable(false);
  pump();
  CHECK(!button->checkable() && !button->checked());
  CHECK(!button->a11y_checkable() && !button->a11y_checked());
  CHECK(button->a11y_value().empty());
  CHECK(!a11y::has_action(button->a11y_actions(), a11y::Action::Toggle));
  CHECK(clicks == 7);
  a11y::set_change_sink(nullptr);
}

// --- TabStrip ---------------------------------------------------------------

bool ends_with_ellipsis(const std::string& text) {
  constexpr std::string_view kEllipsis = "\xE2\x80\xA6";
  return text.size() >= kEllipsis.size() &&
         text.compare(text.size() - kEllipsis.size(), kEllipsis.size(),
                      kEllipsis) == 0;
}

class TabStripMarkCanvas final : public Canvas {
 public:
  using Canvas::draw_text;
  using Canvas::line_height;
  using Canvas::measure_text;
  std::vector<std::string> texts;
  std::vector<Point> text_positions;
  std::vector<Color> text_colors;
  void fill_rect(const Rect&, Color) override {}
  void stroke_rect(const Rect&, Color, float) override {}
  void fill_rounded_rect(const Rect&, float, Color) override {}
  void stroke_line(Point, Point, Color, float) override {}
  void draw_text(std::string_view s, Point origin, const FontSpec&,
                 Color c) override {
    texts.emplace_back(s);
    text_positions.push_back(origin);
    text_colors.push_back(c);
  }
  float measure_text(std::string_view s, const FontSpec& f) override {
    return measure_ui_text(s, f);
  }
  float line_height(const FontSpec& f) override {
    return ui_line_height(f);
  }
  void draw_image(const Image&, const Rect&) override {}
  void push_clip(const Rect&) override {}
  void pop_clip() override {}
  void save() override {}
  void restore() override {}
  void translate(Point) override {}
};

struct TabStripMarkCall {
  int id = -1;
  Rect bounds{};
  Color color{};
};

TabStrip::MarkDraw make_tab_strip_mark_draw(
    int id, std::vector<TabStripMarkCall>* calls) {
  return [id, calls](Canvas& canvas, const Rect& bounds, Color color) {
    calls->push_back({id, bounds, color});
    canvas.fill_rect(bounds, Color::rgb(10, 20, 30));
  };
}

const TabStripMarkCall* find_mark_call(
    const std::vector<TabStripMarkCall>& calls, int id) {
  for (const TabStripMarkCall& call : calls)
    if (call.id == id) return &call;
  return nullptr;
}

class TabStripTestSink final : public a11y::ChangeSink {
 public:
  std::vector<std::vector<a11y::ChangeEvent>> batches;
  void on_changes(const std::vector<a11y::ChangeEvent>& events) override {
    batches.push_back(events);
  }
};

void collect_a11y_nodes(const a11y::Node& node, a11y::Role role,
                        std::vector<const a11y::Node*>& out) {
  if (node.role == role) out.push_back(&node);
  for (const auto& child : node.children)
    collect_a11y_nodes(child, role, out);
}

void collect_a11y_ids(const a11y::Node& node, std::vector<uint64_t>& out) {
  if (node.id != 0) out.push_back(node.id);
  for (const auto& child : node.children)
    collect_a11y_ids(child, out);
}

const a11y::Node* find_a11y_node(const a11y::Node& node, a11y::Role role,
                                 std::string_view name) {
  if (node.role == role && node.name == name) return &node;
  for (const auto& child : node.children) {
    if (const a11y::Node* found = find_a11y_node(child, role, name))
      return found;
  }
  return nullptr;
}

int count_a11y_role(const a11y::Node& node, a11y::Role role) {
  int count = node.role == role ? 1 : 0;
  for (const auto& child : node.children)
    count += count_a11y_role(child, role);
  return count;
}

void test_tab_strip_mouse_callbacks() {
  RootView root;
  root.set_size({520, 160});
  auto* strip = root.add_child(std::make_unique<TabStrip>());
  strip->set_bounds({20, 30, 460, 30});
  strip->set_items({"Alpha", "Beta", "Gamma"});
  strip->set_on_close([](int) {});
  CHECK(strip->item_count() == 3);
  CHECK(strip->selected() == 0);
  CHECK(strip->title(0) == "Alpha");
  CHECK(strip->title(1) == "Beta");
  CHECK(strip->title(2) == "Gamma");
  CHECK(strip->title(-1).empty());
  CHECK(strip->title(3).empty());
  CHECK(strip->can_focus());
  CHECK(strip->a11y_role() == a11y::Role::TabGroup);
  CHECK(strip->a11y_name() == "Tabs");
  CHECK(strip->add_rect().is_empty());
  CHECK(strip->scroll_left_rect().is_empty());
  CHECK(strip->scroll_right_rect().is_empty());
  CHECK(strip->scroll_offset() == 0);
  CHECK(strip->max_scroll_offset() == 0);

  for (int i = 0; i < 3; ++i) {
    const Rect tr = strip->tab_rect(i);
    const Rect cr = strip->close_rect(i);
    CHECK(!tr.is_empty());
    CHECK(!cr.is_empty());
    CHECK(tr.contains(cr));
    if (i > 0) {
      const Rect prev = strip->tab_rect(i - 1);
      CHECK(!prev.intersects(tr));
      CHECK(prev.right() <= tr.x);
      CHECK(!strip->close_rect(i - 1).intersects(cr));
    }
  }
  CHECK(strip->tab_rect(-1).is_empty());
  CHECK(strip->close_rect(3).is_empty());

  int changed_calls = 0;
  int last_changed = -1;
  int close_calls = 0;
  int last_close = -1;
  int add_calls = 0;
  int context_calls = 0;
  int last_context = -1;
  Point last_context_point{};
  strip->set_on_changed([&](int i) {
    ++changed_calls;
    last_changed = i;
  });
  strip->set_on_close([&](int i) {
    ++close_calls;
    last_close = i;
  });
  strip->set_on_add([&] { ++add_calls; });
  strip->set_on_context([&](int i, Point p) {
    ++context_calls;
    last_context = i;
    last_context_point = p;
  });

  const Rect sb = strip->bounds();
  const auto root_pt = [&](Point local) {
    return Point{sb.x + local.x, sb.y + local.y};
  };
  const auto click_local = [&](Point local,
                               MouseButton button = MouseButton::Left) {
    const Point p = root_pt(local);
    root.dispatch_mouse(mouse(MouseKind::Down, p.x, p.y, button));
    root.dispatch_mouse(mouse(MouseKind::Up, p.x, p.y, button));
  };
  const auto tab_point = [&](int i) {
    const Rect tr = strip->tab_rect(i);
    return Point{tr.x + 8.0f, tr.y + tr.h * 0.5f};
  };
  const auto close_point = [&](int i) {
    const Rect cr = strip->close_rect(i);
    return Point{cr.x + cr.w * 0.5f, cr.y + cr.h * 0.5f};
  };
  const auto center_of = [](Rect r) {
    return Point{r.x + r.w * 0.5f, r.y + r.h * 0.5f};
  };

  // Clicking a tab selects it and reports once, without closing.
  click_local(tab_point(1));
  CHECK(strip->selected() == 1);
  CHECK(changed_calls == 1 && last_changed == 1);
  CHECK(close_calls == 0);
  CHECK(root.focused() == strip);

  // Clicking the selected tab again does not report.
  click_local(tab_point(1));
  CHECK(strip->selected() == 1);
  CHECK(changed_calls == 1);

  // App-driven selection does not report.
  strip->set_selected(2);
  CHECK(strip->selected() == 2);
  CHECK(changed_calls == 1);
  strip->set_selected(2);
  strip->set_selected(-1);
  strip->set_selected(3);
  CHECK(strip->selected() == 2);
  CHECK(changed_calls == 1);

  // Close click reports index only; selection and item list stay put.
  click_local(close_point(0));
  CHECK(close_calls == 1 && last_close == 0);
  CHECK(strip->selected() == 2);
  CHECK(changed_calls == 1);
  CHECK(strip->item_count() == 3);

  // Close press must release on the same close target of the same tab.
  {
    const Point c0 = root_pt(close_point(0));
    const Point other = root_pt(tab_point(1));
    root.dispatch_mouse(mouse(MouseKind::Down, c0.x, c0.y, MouseButton::Left));
    root.dispatch_mouse(mouse(MouseKind::Move, other.x, other.y));
    root.dispatch_mouse(mouse(MouseKind::Up, other.x, other.y,
                              MouseButton::Left));
    CHECK(close_calls == 1);
  }
  {
    // Moving off the close target cancels the click even if the pointer
    // returns before release.
    const Point c0 = root_pt(close_point(0));
    const Point body = root_pt(tab_point(0));
    root.dispatch_mouse(mouse(MouseKind::Down, c0.x, c0.y, MouseButton::Left));
    root.dispatch_mouse(mouse(MouseKind::Move, body.x, body.y));
    root.dispatch_mouse(mouse(MouseKind::Move, c0.x, c0.y));
    root.dispatch_mouse(mouse(MouseKind::Up, c0.x, c0.y, MouseButton::Left));
    CHECK(close_calls == 1);
  }
  {
    const Point c0 = root_pt(close_point(0));
    const Point c1 = root_pt(close_point(1));
    root.dispatch_mouse(mouse(MouseKind::Down, c0.x, c0.y, MouseButton::Left));
    root.dispatch_mouse(mouse(MouseKind::Move, c1.x, c1.y));
    root.dispatch_mouse(mouse(MouseKind::Up, c1.x, c1.y, MouseButton::Left));
    CHECK(close_calls == 1);
  }
  {
    const Point c0 = root_pt(close_point(0));
    const Point outside{2, 2};
    root.dispatch_mouse(mouse(MouseKind::Down, c0.x, c0.y, MouseButton::Left));
    root.dispatch_mouse(mouse(MouseKind::Move, outside.x, outside.y));
    root.dispatch_mouse(mouse(MouseKind::Up, outside.x, outside.y,
                              MouseButton::Left));
    CHECK(close_calls == 1);
  }
  click_local(close_point(0));
  CHECK(close_calls == 2 && last_close == 0);

  // Middle click on a tab reports close without changing selection.
  click_local(tab_point(1), MouseButton::Middle);
  CHECK(close_calls == 3 && last_close == 1);
  CHECK(strip->selected() == 2);
  CHECK(changed_calls == 1);
  {
    const Point b1 = root_pt(tab_point(1));
    const Point b2 = root_pt(tab_point(2));
    root.dispatch_mouse(
        mouse(MouseKind::Down, b1.x, b1.y, MouseButton::Middle));
    root.dispatch_mouse(mouse(MouseKind::Move, b2.x, b2.y));
    root.dispatch_mouse(mouse(MouseKind::Up, b2.x, b2.y, MouseButton::Middle));
    CHECK(close_calls == 3);
  }
  {
    // Middle press on the tab body and release on its close button are
    // different targets, so the close is cancelled.
    const Point body = root_pt(tab_point(1));
    const Point close = root_pt(close_point(1));
    root.dispatch_mouse(
        mouse(MouseKind::Down, body.x, body.y, MouseButton::Middle));
    root.dispatch_mouse(mouse(MouseKind::Move, close.x, close.y));
    root.dispatch_mouse(
        mouse(MouseKind::Up, close.x, close.y, MouseButton::Middle));
    CHECK(close_calls == 3);
  }

  // Right click reports context in root window-client coordinates and
  // neither selects nor closes.
  const Point ctx_local = tab_point(2);
  const Point ctx_root = root_pt(ctx_local);
  root.dispatch_mouse(
      mouse(MouseKind::Down, ctx_root.x, ctx_root.y, MouseButton::Right));
  root.dispatch_mouse(
      mouse(MouseKind::Up, ctx_root.x, ctx_root.y, MouseButton::Right));
  CHECK(context_calls == 1 && last_context == 2);
  CHECK(std::fabs(last_context_point.x - ctx_root.x) < 0.01f);
  CHECK(std::fabs(last_context_point.y - ctx_root.y) < 0.01f);
  CHECK(close_calls == 3);
  CHECK(changed_calls == 1);
  CHECK(strip->selected() == 2);

  // Add button exists only when on_add is set and reports on release.
  const Rect add = strip->add_rect();
  CHECK(!add.is_empty());
  const Rect strip_bounds{0, 0, 460, 30};
  CHECK(strip_bounds.contains(add));
  CHECK(strip->tab_rect(2).right() <= add.x);
  click_local(center_of(add));
  CHECK(add_calls == 1);
  CHECK(changed_calls == 1);
  CHECK(close_calls == 3);
  {
    const Point a = root_pt(center_of(strip->add_rect()));
    const Point other = root_pt(tab_point(0));
    root.dispatch_mouse(mouse(MouseKind::Down, a.x, a.y, MouseButton::Left));
    root.dispatch_mouse(mouse(MouseKind::Move, other.x, other.y));
    root.dispatch_mouse(mouse(MouseKind::Up, other.x, other.y,
                              MouseButton::Left));
    CHECK(add_calls == 1);
  }

  // A press belongs to the mouse button that started it.
  {
    RootView r;
    r.set_size({300, 100});
    auto* s = r.add_child(std::make_unique<TabStrip>());
    s->set_bounds({10, 10, 240, 30});
    s->set_items({"Alpha", "Beta"});
    int closes = 0;
    int last = -1;
    int contexts = 0;
    s->set_on_close([&](int i) {
      ++closes;
      last = i;
    });
    s->set_on_context([&](int, Point) { ++contexts; });
    const Rect cr = s->close_rect(0);
    const Point p{10 + cr.x + cr.w * 0.5f, 10 + cr.y + cr.h * 0.5f};
    r.dispatch_mouse(mouse(MouseKind::Down, p.x, p.y, MouseButton::Left));
    r.dispatch_mouse(mouse(MouseKind::Down, p.x, p.y, MouseButton::Right));
    r.dispatch_mouse(mouse(MouseKind::Up, p.x, p.y, MouseButton::Right));
    CHECK(closes == 0);
    r.dispatch_mouse(mouse(MouseKind::Up, p.x, p.y, MouseButton::Left));
    CHECK(closes == 1 && last == 0);
    (void)contexts;
  }
}

void test_tab_strip_set_items_and_lifetimes() {
  RootView root;
  root.set_size({400, 160});
  auto* strip = root.add_child(std::make_unique<TabStrip>());
  strip->set_bounds({10, 10, 300, 30});
  strip->set_items({"One", "Two", "Three"});
  int changed = 0;
  strip->set_on_changed([&](int) { ++changed; });
  strip->set_selected(2);
  CHECK(strip->selected() == 2 && changed == 0);

  strip->set_items({"One", "Two"});
  CHECK(strip->item_count() == 2);
  CHECK(strip->selected() == 1);
  CHECK(changed == 0);
  strip->set_items({"Only"});
  CHECK(strip->selected() == 0);
  CHECK(strip->title(0) == "Only");
  CHECK(changed == 0);
  strip->set_items({});
  CHECK(strip->item_count() == 0);
  CHECK(strip->selected() == -1);
  CHECK(strip->tab_rect(0).is_empty());
  CHECK(strip->a11y_value().empty());
  NullCanvas empty_canvas;
  strip->paint_tree(empty_canvas);
  CHECK(empty_canvas.texts.empty());
  strip->set_items({"Back", "Again"});
  CHECK(strip->selected() == 0 && strip->item_count() == 2);

  // Hover, selection and scroll clamp safely after the list shrinks.
  strip->set_on_add([] {});
  strip->set_on_close([](int) {});
  strip->set_bounds({10, 10, 220, 30});
  strip->set_items({"Server monitoring", "Second document", "Third document",
                    "Fourth document", "Fifth document"});
  CHECK(strip->max_scroll_offset() > 0);
  strip->set_selected(4);
  CHECK(strip->selected() == 4);
  CHECK(strip->scroll_offset() > 0);
  const Rect last_close = strip->close_rect(4);
  const Point hover_pt{10 + last_close.x + last_close.w * 0.5f,
                       10 + last_close.y + last_close.h * 0.5f};
  root.dispatch_mouse(mouse(MouseKind::Move, hover_pt.x, hover_pt.y));

  strip->set_items({"First", "Second"});
  CHECK(strip->item_count() == 2);
  CHECK(strip->selected() == 1);
  CHECK(changed == 0);
  CHECK(strip->max_scroll_offset() == 0);
  CHECK(strip->scroll_offset() == 0);
  CHECK(strip->scroll_left_rect().is_empty());
  CHECK(strip->scroll_right_rect().is_empty());
  NullCanvas shrunk_canvas;
  strip->paint_tree(shrunk_canvas);
  CHECK(!shrunk_canvas.texts.empty());

  // A pending close press is forgotten when the items are replaced.
  {
    RootView r;
    r.set_size({300, 100});
    auto* s = r.add_child(std::make_unique<TabStrip>());
    s->set_bounds({10, 10, 240, 30});
    s->set_items({"Alpha", "Beta"});
    int closes = 0;
    s->set_on_close([&](int) { ++closes; });
    const Rect cr = s->close_rect(1);
    const Point p{10 + cr.x + cr.w * 0.5f, 10 + cr.y + cr.h * 0.5f};
    r.dispatch_mouse(mouse(MouseKind::Down, p.x, p.y, MouseButton::Left));
    s->set_items({"Gamma"});
    r.dispatch_mouse(mouse(MouseKind::Up, p.x, p.y, MouseButton::Left));
    CHECK(closes == 0);
  }

  // Selection callbacks may replace items and select again.
  {
    RootView r;
    r.set_size({300, 100});
    auto* s = r.add_child(std::make_unique<TabStrip>());
    s->set_bounds({10, 10, 240, 30});
    s->set_items({"A", "B", "C"});
    int calls = 0;
    int seen = -1;
    s->set_on_changed([&](int i) {
      ++calls;
      seen = i;
      s->set_items({"X", "Y"});
      s->set_selected(1);
    });
    const Rect tr = s->tab_rect(1);
    const Point p{10 + tr.x + 8.0f, 10 + tr.h * 0.5f};
    r.dispatch_mouse(mouse(MouseKind::Down, p.x, p.y, MouseButton::Left));
    CHECK(calls == 1 && seen == 1);
    CHECK(s->item_count() == 2 && s->selected() == 1);
    CHECK(s->title(1) == "Y");
    r.dispatch_mouse(mouse(MouseKind::Up, p.x, p.y, MouseButton::Left));
  }

  // Mouse callbacks may delete the strip.
  {
    RootView r;
    r.set_size({300, 100});
    auto* s = r.add_child(std::make_unique<TabStrip>());
    s->set_bounds({10, 10, 240, 30});
    s->set_items({"A", "B"});
    s->set_on_changed([&](int) { r.remove_child(s); });
    const Rect tr = s->tab_rect(1);
    const Point p{10 + tr.x + 8.0f, 10 + tr.h * 0.5f};
    r.dispatch_mouse(mouse(MouseKind::Down, p.x, p.y, MouseButton::Left));
    r.dispatch_mouse(mouse(MouseKind::Up, p.x, p.y, MouseButton::Left));
    CHECK(r.children().empty());
  }
  {
    RootView r;
    r.set_size({300, 100});
    auto* s = r.add_child(std::make_unique<TabStrip>());
    s->set_bounds({10, 10, 240, 30});
    s->set_items({"A", "B"});
    s->set_on_close([&](int) { r.remove_child(s); });
    const Rect cr = s->close_rect(0);
    const Point p{10 + cr.x + cr.w * 0.5f, 10 + cr.y + cr.h * 0.5f};
    r.dispatch_mouse(mouse(MouseKind::Down, p.x, p.y, MouseButton::Left));
    r.dispatch_mouse(mouse(MouseKind::Up, p.x, p.y, MouseButton::Left));
    CHECK(r.children().empty());
  }
  {
    RootView r;
    r.set_size({300, 100});
    auto* s = r.add_child(std::make_unique<TabStrip>());
    s->set_bounds({10, 10, 240, 30});
    s->set_items({"A"});
    s->set_on_add([&] { r.remove_child(s); });
    const Rect ar = s->add_rect();
    const Point p{10 + ar.x + ar.w * 0.5f, 10 + ar.y + ar.h * 0.5f};
    r.dispatch_mouse(mouse(MouseKind::Down, p.x, p.y, MouseButton::Left));
    r.dispatch_mouse(mouse(MouseKind::Up, p.x, p.y, MouseButton::Left));
    CHECK(r.children().empty());
  }
  {
    RootView r;
    r.set_size({300, 100});
    auto* s = r.add_child(std::make_unique<TabStrip>());
    s->set_bounds({10, 10, 240, 30});
    s->set_items({"A", "B"});
    s->set_on_context([&](int, Point) { r.remove_child(s); });
    const Rect tr = s->tab_rect(1);
    const Point p{10 + tr.x + 8.0f, 10 + tr.h * 0.5f};
    r.dispatch_mouse(mouse(MouseKind::Down, p.x, p.y, MouseButton::Right));
    CHECK(r.children().empty());
  }

  // Keyboard callbacks may delete the window.
  {
    auto r = std::make_unique<RootView>();
    r->set_size({300, 100});
    auto* s = r->add_child(std::make_unique<TabStrip>());
    s->set_bounds({10, 10, 200, 30});
    s->set_items({"A"});
    int closes = 0;
    s->set_on_close([&](int) {
      ++closes;
      r.reset();
    });
    r->set_focus(s);
    CHECK(r->dispatch_key(key_down(kKeyDelete)));
    CHECK(closes == 1);
    CHECK(r == nullptr);
  }
  {
    auto r = std::make_unique<RootView>();
    r->set_size({300, 100});
    auto* s = r->add_child(std::make_unique<TabStrip>());
    s->set_bounds({10, 10, 200, 30});
    s->set_items({"A", "B"});
    int calls = 0;
    s->set_on_changed([&](int) {
      ++calls;
      r.reset();
    });
    r->set_focus(s);
    CHECK(r->dispatch_key(key_down(kKeyRight)));
    CHECK(calls == 1);
    CHECK(r == nullptr);
  }
  {
    auto r = std::make_unique<RootView>();
    r->set_size({300, 100});
    auto* s = r->add_child(std::make_unique<TabStrip>());
    s->set_bounds({10, 10, 200, 30});
    s->set_items({"A"});
    s->set_on_add([&] { r.reset(); });
    a11y::Node snap = a11y::snapshot(*r);
    const a11y::Node* add =
        find_a11y_node(snap, a11y::Role::Button, "Add tab");
    CHECK(add != nullptr);
    if (add) {
      const uint64_t id = add->id;
      CHECK(a11y::perform(*r, id, a11y::Action::Press));
    }
    CHECK(r == nullptr);
  }
}

void test_tab_strip_overflow_scroll() {
  const float old_scale = ui_scale();
  for (float scale : {1.0f, 1.25f}) {
    set_ui_scale(scale);

    // Long titles shrink toward minimum width before scrolling starts.
    {
      RootView root;
      root.set_size({500, 120});
      auto* strip = root.add_child(std::make_unique<TabStrip>());
      strip->set_bounds({20, 20, 300, 30});
      strip->set_items({"A very long document title",
                        "Another very long document title",
                        "A third very long document title"});
      CHECK(strip->max_scroll_offset() == 0);
      CHECK(strip->scroll_offset() == 0);
      CHECK(strip->scroll_left_rect().is_empty());
      CHECK(strip->scroll_right_rect().is_empty());
      const Rect vp = strip->viewport_rect();
      for (int i = 0; i < 3; ++i) {
        const Rect tr = strip->tab_rect(i);
        CHECK(tr.w >= 71.5f);
        CHECK(tr.w < 200.0f);
        CHECK(tr.x >= vp.x - 0.5f);
        CHECK(tr.right() <= vp.right() + 0.5f);
        if (i > 0) CHECK(!strip->tab_rect(i - 1).intersects(tr));
      }
      CHECK(std::fabs(strip->tab_rect(2).right() - vp.right()) < 0.6f);
    }

    // Overflow: minimum width tabs scroll by wheel/end buttons, selected
    // stays in view, titles ellipsize and add stays reachable.
    {
      RootView root;
      root.set_size({400, 160});
      auto* strip = root.add_child(std::make_unique<TabStrip>());
      strip->set_on_close([](int) {});
      strip->set_bounds({20, 30, 260, 30});
      strip->set_items({"Server monitoring", "Second document",
                        "Third document", "Fourth document",
                        "Fifth document", "Sixth document"});
      CHECK(strip->max_scroll_offset() > 0);
      const Rect local_bounds{0, 0, 260, 30};
      CHECK(!strip->scroll_left_rect().is_empty());
      CHECK(!strip->scroll_right_rect().is_empty());
      CHECK(local_bounds.contains(strip->scroll_left_rect()));
      CHECK(local_bounds.contains(strip->scroll_right_rect()));
      CHECK(!strip->scroll_left_rect().intersects(strip->scroll_right_rect()));
      CHECK(!strip->scroll_left_rect().intersects(strip->viewport_rect()));
      CHECK(!strip->scroll_right_rect().intersects(strip->viewport_rect()));
      CHECK(std::fabs(strip->tab_rect(0).w - 72.0f) < 0.01f);

      int adds = 0;
      strip->set_on_add([&] { ++adds; });
      const Rect add = strip->add_rect();
      CHECK(!add.is_empty());
      CHECK(local_bounds.contains(add));
      CHECK(add.x >= strip->scroll_right_rect().right());
      CHECK(!add.intersects(strip->scroll_right_rect()));

      NullCanvas canvas;
      strip->paint_tree(canvas);
      CHECK(!canvas.texts.empty());
      CHECK(ends_with_ellipsis(canvas.texts[0]));
      CHECK(canvas.texts[0] != "Server monitoring");
      a11y::Node snap = a11y::snapshot(root);
      CHECK(snap.children.size() == 1);
      const a11y::Node* first =
          find_a11y_node(snap, a11y::Role::Tab, "Server monitoring");
      CHECK(first != nullptr);

      const auto root_pt = [&](Point local) {
        return Point{20 + local.x, 30 + local.y};
      };
      const auto click_local = [&](Point local,
                                   MouseButton button = MouseButton::Left) {
        const Point p = root_pt(local);
        root.dispatch_mouse(mouse(MouseKind::Down, p.x, p.y, button));
        root.dispatch_mouse(mouse(MouseKind::Up, p.x, p.y, button));
      };
      const Rect vp = strip->viewport_rect();
      const Point wheel_root{
          20 + vp.x + 20.0f, 30 + vp.y + vp.h * 0.5f};
      root.dispatch_mouse(
          {MouseKind::Wheel, wheel_root, MouseButton::None, -1.0f});
      const float after_down = strip->scroll_offset();
      CHECK(after_down > 0);
      root.dispatch_mouse(
          {MouseKind::Wheel, wheel_root, MouseButton::None, 1.0f});
      CHECK(strip->scroll_offset() < after_down);
      root.dispatch_mouse(
          {MouseKind::Wheel, wheel_root, MouseButton::None, 100.0f});
      CHECK(strip->scroll_offset() == 0);

      const auto center_of = [](Rect r) {
        return Point{r.x + r.w * 0.5f, r.y + r.h * 0.5f};
      };
      click_local(center_of(strip->scroll_right_rect()));
      CHECK(strip->scroll_offset() > 0);
      CHECK(strip->scroll_offset() <= strip->max_scroll_offset());
      for (int i = 0; i < 30; ++i)
        click_local(center_of(strip->scroll_right_rect()));
      CHECK(strip->scroll_offset() == strip->max_scroll_offset());
      click_local(center_of(strip->scroll_left_rect()));
      CHECK(strip->scroll_offset() < strip->max_scroll_offset());

      click_local(center_of(strip->add_rect()));
      CHECK(adds == 1);

      const auto selected_visible = [&] {
        const Rect tr = strip->tab_rect(strip->selected());
        const Rect view = strip->viewport_rect();
        return tr.x >= view.x - 0.6f &&
               tr.right() <= view.right() + 0.6f;
      };
      strip->set_selected(5);
      CHECK(strip->selected() == 5);
      CHECK(selected_visible());
      CHECK(strip->scroll_offset() > 0);

      int changed = 0;
      int last_changed = -1;
      strip->set_on_changed([&](int i) {
        ++changed;
        last_changed = i;
      });
      root.set_focus(strip);
      press_key(root, kKeyHome);
      CHECK(strip->selected() == 0 && changed == 1 && last_changed == 0);
      CHECK(selected_visible());
      press_key(root, kKeyEnd);
      CHECK(strip->selected() == 5 && changed == 2 && last_changed == 5);
      CHECK(selected_visible());

      // Many tabs keep close hit targets separate and inside their tabs.
      strip->set_items(std::vector<std::string>(24, "Document title"));
      CHECK(strip->max_scroll_offset() > 0);
      for (int i = 0; i < 24; ++i) {
        const Rect tr = strip->tab_rect(i);
        const Rect cr = strip->close_rect(i);
        CHECK(!tr.is_empty());
        CHECK(!cr.is_empty());
        CHECK(tr.contains(cr));
        if (i > 0) {
          CHECK(!tr.intersects(strip->tab_rect(i - 1)));
          CHECK(!cr.intersects(strip->close_rect(i - 1)));
        }
      }

      // Shrinking the list keeps selection, scroll and hover valid.
      strip->set_selected(23);
      CHECK(strip->scroll_offset() > 0);
      const Rect last_close = strip->close_rect(23);
      const Point hover_root{
          20 + last_close.x + last_close.w * 0.5f,
          30 + last_close.y + last_close.h * 0.5f};
      root.dispatch_mouse(
          mouse(MouseKind::Move, hover_root.x, hover_root.y));
      const int before_shrink = changed;
      strip->set_items({"One", "Two"});
      CHECK(strip->item_count() == 2);
      CHECK(strip->selected() == 1);
      CHECK(changed == before_shrink);
      CHECK(strip->max_scroll_offset() == 0);
      CHECK(strip->scroll_offset() == 0);
      CHECK(strip->scroll_left_rect().is_empty());
      CHECK(strip->scroll_right_rect().is_empty());
      NullCanvas shrunk;
      strip->paint_tree(shrunk);
      CHECK(!shrunk.texts.empty());
      a11y::Node after = a11y::snapshot(root);
      CHECK(count_a11y_role(after, a11y::Role::Tab) == 2);
      CHECK(find_a11y_node(after, a11y::Role::Tab, "One") != nullptr);
    }
  }
  set_ui_scale(old_scale);
}

void test_tab_strip_keyboard_and_focus() {
  RootView root;
  root.set_size({640, 200});
  auto* field1 = root.add_child(std::make_unique<TextField>());
  field1->set_bounds({10, 10, 120, 28});
  auto* strip = root.add_child(std::make_unique<TabStrip>());
  strip->set_bounds({10, 50, 360, 30});
  strip->set_items({"One", "Two", "Three"});
  int adds = 0;
  strip->set_on_add([&] { ++adds; });
  auto* field2 = root.add_child(std::make_unique<TextField>());
  field2->set_bounds({10, 90, 120, 28});
  root.layout();

  // One Tab stop; virtual close/add controls are not focus stops.
  root.set_focus(field1);
  root.dispatch_key(key_down(kKeyTab));
  CHECK(root.focused() == strip);
  root.dispatch_key(key_down(kKeyTab, false, true));
  CHECK(root.focused() == field1);
  root.dispatch_key(key_down(kKeyTab));
  CHECK(root.focused() == strip);
  root.dispatch_key(key_down(kKeyTab));
  CHECK(root.focused() == field2);
  root.set_focus(strip);

  int changed = 0;
  int last_changed = -1;
  strip->set_on_changed([&](int i) {
    ++changed;
    last_changed = i;
  });
  // Char and Up alone do not move selection.
  root.dispatch_key(char_key(' '));
  root.dispatch_key(key_up(kKeyRight));
  CHECK(strip->selected() == 0 && changed == 0);

  press_key(root, kKeyRight);
  CHECK(strip->selected() == 1 && changed == 1 && last_changed == 1);
  root.dispatch_key(char_key('x'));
  root.dispatch_key(key_up(kKeyRight));
  CHECK(changed == 1);
  press_key(root, kKeyRight);
  CHECK(strip->selected() == 2 && changed == 2);
  press_key(root, kKeyRight);
  CHECK(strip->selected() == 0 && changed == 3);  // wraps
  press_key(root, kKeyLeft);
  CHECK(strip->selected() == 2 && changed == 4);  // wraps
  press_key(root, kKeyHome);
  CHECK(strip->selected() == 0 && changed == 5);
  press_key(root, kKeyHome);
  CHECK(changed == 5);
  press_key(root, kKeyEnd);
  CHECK(strip->selected() == 2 && changed == 6);
  press_key(root, kKeyEnd);
  CHECK(changed == 6);

  // Delete asks to close the selected tab; Char 0x7F and Up do not repeat.
  int close_calls = 0;
  int last_close = -1;
  strip->set_on_close([&](int i) {
    ++close_calls;
    last_close = i;
    strip->set_items({"One", "Three"});
  });
  strip->set_selected(1);
  CHECK(strip->selected() == 1 && changed == 6);
  press_key(root, kKeyDelete, 0x7F);
  CHECK(close_calls == 1 && last_close == 1);
  CHECK(strip->item_count() == 2);
  CHECK(strip->selected() >= 0 && strip->selected() < 2);
  CHECK(changed == 6);
  press_key(root, kKeyHome);
  CHECK(strip->selected() == 0 && changed == 7);

  // Context menu is mouse only here.
  int context_calls = 0;
  strip->set_on_context([&](int, Point) { ++context_calls; });
  press_key(root, kKeyF10);
  press_key(root, kKeyEnter, '\r');
  CHECK(context_calls == 0);

  // Selection callback may replace items; further keys see valid state.
  {
    RootView r;
    r.set_size({300, 100});
    auto* s = r.add_child(std::make_unique<TabStrip>());
    s->set_bounds({10, 10, 240, 30});
    s->set_items({"A", "B", "C"});
    s->set_selected(0);
    int calls = 0;
    s->set_on_changed([&](int) {
      ++calls;
      s->set_items({"X", "Y"});
      s->set_selected(0);
    });
    r.set_focus(s);
    press_key(r, kKeyRight);
    CHECK(calls == 1);
    CHECK(s->item_count() == 2 && s->selected() == 0);
    CHECK(s->title(0) == "X");
  }
}

void test_tab_strip_a11y() {
  class MockSink final : public a11y::ChangeSink {
   public:
    std::vector<std::vector<a11y::ChangeEvent>> batches;
    void on_changes(const std::vector<a11y::ChangeEvent>& events) override {
      batches.push_back(events);
    }
  };

  RootView root;
  root.set_size({500, 160});
  auto* strip = root.add_child(std::make_unique<TabStrip>());
  strip->set_bounds({20, 30, 400, 30});
  strip->set_accessible_name("Document tabs");
  strip->set_items({"Alpha", "Beta", "Gamma"});
  strip->set_selected(1);
  int changed = 0;
  int last_changed = -1;
  int closed = 0;
  int last_closed = -1;
  int adds = 0;
  strip->set_on_changed([&](int i) {
    ++changed;
    last_changed = i;
  });
  strip->set_on_close([&](int i) {
    ++closed;
    last_closed = i;
  });
  strip->set_on_add([&] { ++adds; });

  CHECK(strip->a11y_exposed());
  CHECK(strip->a11y_role() == a11y::Role::TabGroup);
  CHECK(strip->a11y_name() == "Document tabs");
  CHECK(strip->a11y_value() == "Beta");
  CHECK(a11y::has_action(strip->a11y_actions(), a11y::Action::Increment));
  CHECK(a11y::has_action(strip->a11y_actions(), a11y::Action::Decrement));

  a11y::Node snap = a11y::snapshot(root);
  CHECK(snap.children.size() == 1);
  const a11y::Node& group = snap.children[0];
  CHECK(group.role == a11y::Role::TabGroup);
  CHECK(group.name == "Document tabs");
  CHECK(group.value == "Beta");
  CHECK(a11y::has_action(group.actions, a11y::Action::Increment));
  CHECK(a11y::has_action(group.actions, a11y::Action::Decrement));
  CHECK(a11y::has_action(group.actions, a11y::Action::Focus));
  CHECK(count_a11y_role(group, a11y::Role::Tab) == 3);
  CHECK(count_a11y_role(group, a11y::Role::Button) == 4);

  const char* titles[] = {"Alpha", "Beta", "Gamma"};
  for (int i = 0; i < 3; ++i) {
    const a11y::Node* tab = find_a11y_node(group, a11y::Role::Tab, titles[i]);
    CHECK(tab != nullptr);
    if (!tab) continue;
    CHECK(tab->selected == (i == 1));
    CHECK(!tab->focused);
    CHECK(tab->index_in_set == static_cast<size_t>(i));
    CHECK(tab->item_count == 3);
    CHECK(a11y::has_action(tab->actions, a11y::Action::Select));
    CHECK(a11y::has_action(tab->actions, a11y::Action::Press));
    const Rect tr = strip->tab_rect(i);
    CHECK(std::fabs(tab->bounds.x - (20 + tr.x)) < 0.01f);
    CHECK(std::fabs(tab->bounds.y - (30 + tr.y)) < 0.01f);
    CHECK(std::fabs(tab->bounds.w - tr.w) < 0.01f);
    CHECK(std::fabs(tab->bounds.h - tr.h) < 0.01f);

    const std::string close_name = std::string("Close ") + titles[i];
    const a11y::Node* close =
        find_a11y_node(group, a11y::Role::Button, close_name);
    CHECK(close != nullptr);
    if (close) {
      CHECK(a11y::has_action(close->actions, a11y::Action::Press));
      const Rect cr = strip->close_rect(i);
      CHECK(std::fabs(close->bounds.x - (20 + cr.x)) < 0.01f);
      CHECK(std::fabs(close->bounds.w - cr.w) < 0.01f);
    }
  }
  const a11y::Node* add = find_a11y_node(group, a11y::Role::Button, "Add tab");
  CHECK(add != nullptr);
  if (add) {
    CHECK(a11y::has_action(add->actions, a11y::Action::Press));
    const Rect ar = strip->add_rect();
    CHECK(std::fabs(add->bounds.x - (20 + ar.x)) < 0.01f);
  }
  CHECK(find_a11y_node(group, a11y::Role::Button, "Scroll tabs left") ==
        nullptr);
  CHECK(find_a11y_node(group, a11y::Role::Button, "Scroll tabs right") ==
        nullptr);

  MockSink sink;
  a11y::set_change_sink(&sink);
  auto pump = [] {
    detail::pump_loop_for_test(std::chrono::steady_clock::now());
  };
  auto has_event = [&](uint64_t id, a11y::Change bit) {
    for (const auto& batch : sink.batches) {
      for (const a11y::ChangeEvent& event : batch) {
        if (event.node_id == id && a11y::has_change(event.changes, bit))
          return true;
      }
    }
    return false;
  };

  const a11y::Node* beta =
      find_a11y_node(snap, a11y::Role::Tab, "Beta");
  const a11y::Node* gamma =
      find_a11y_node(snap, a11y::Role::Tab, "Gamma");
  const a11y::Node* alpha =
      find_a11y_node(snap, a11y::Role::Tab, "Alpha");
  CHECK(beta && gamma && alpha);
  const uint64_t beta_id = beta ? beta->id : 0;
  const uint64_t gamma_id = gamma ? gamma->id : 0;
  const uint64_t alpha_id = alpha ? alpha->id : 0;
  sink.batches.clear();

  // Focus on the strip reports the selected tab as focused.
  root.set_focus(strip);
  pump();
  CHECK(has_event(beta_id, a11y::Change::Focused));
  snap = a11y::snapshot(root);
  CHECK(snap.children.size() == 1 && !snap.children[0].focused);
  const a11y::Node* beta_focused =
      find_a11y_node(snap, a11y::Role::Tab, "Beta");
  const a11y::Node* alpha_after =
      find_a11y_node(snap, a11y::Role::Tab, "Alpha");
  CHECK(beta_focused && beta_focused->focused);
  CHECK(alpha_after && !alpha_after->focused);
  sink.batches.clear();

  // App selection notifies tabs and group but not on_changed.
  strip->set_selected(2);
  pump();
  CHECK(strip->selected() == 2 && changed == 0);
  CHECK(has_event(beta_id, a11y::Change::Selected));
  CHECK(has_event(beta_id, a11y::Change::Focused));
  CHECK(has_event(gamma_id, a11y::Change::Selected));
  CHECK(has_event(gamma_id, a11y::Change::Focused));
  CHECK(has_event(strip->a11y_id(), a11y::Change::Selection));
  snap = a11y::snapshot(root);
  CHECK(snap.children[0].value == "Gamma");
  const a11y::Node* gamma_now =
      find_a11y_node(snap, a11y::Role::Tab, "Gamma");
  const a11y::Node* beta_now =
      find_a11y_node(snap, a11y::Role::Tab, "Beta");
  CHECK(gamma_now && gamma_now->focused && gamma_now->selected);
  CHECK(beta_now && !beta_now->focused && !beta_now->selected);
  sink.batches.clear();

  // Keyboard selection reports once and updates accessibility.
  press_key(root, kKeyHome);
  pump();
  CHECK(strip->selected() == 0 && changed == 1 && last_changed == 0);
  CHECK(has_event(alpha_id, a11y::Change::Selected));
  snap = a11y::snapshot(root);
  const a11y::Node* alpha_now =
      find_a11y_node(snap, a11y::Role::Tab, "Alpha");
  CHECK(alpha_now && alpha_now->focused && alpha_now->selected);
  sink.batches.clear();

  // Virtual actions select, close and add; the strip does not mutate its list.
  const a11y::Node* beta_tab =
      find_a11y_node(snap, a11y::Role::Tab, "Beta");
  CHECK(beta_tab != nullptr);
  if (beta_tab) {
    CHECK(a11y::perform(root, beta_tab->id, a11y::Action::Select));
    CHECK(strip->selected() == 1 && changed == 2 && last_changed == 1);
    CHECK(a11y::perform(root, beta_tab->id, a11y::Action::Press));
    CHECK(changed == 2);
  }
  const a11y::Node* close_beta =
      find_a11y_node(snap, a11y::Role::Button, "Close Beta");
  CHECK(close_beta != nullptr);
  if (close_beta) {
    CHECK(a11y::perform(root, close_beta->id, a11y::Action::Press));
    CHECK(closed == 1 && last_closed == 1);
    CHECK(strip->item_count() == 3 && strip->selected() == 1);
  }
  const a11y::Node* add_btn =
      find_a11y_node(snap, a11y::Role::Button, "Add tab");
  CHECK(add_btn != nullptr);
  if (add_btn) {
    CHECK(a11y::perform(root, add_btn->id, a11y::Action::Press));
    CHECK(adds == 1);
  }
  CHECK(a11y::perform(root, strip->a11y_id(), a11y::Action::Increment));
  CHECK(strip->selected() == 2 && changed == 3);
  CHECK(a11y::perform(root, strip->a11y_id(), a11y::Action::Decrement));
  CHECK(strip->selected() == 1 && changed == 4);
  pump();
  sink.batches.clear();

  // Fewer items refresh structure and keep the reduced tab focused.
  strip->set_items({"Only"});
  pump();
  CHECK(has_event(strip->a11y_id(), a11y::Change::Structure));
  snap = a11y::snapshot(root);
  CHECK(snap.children.size() == 1);
  CHECK(count_a11y_role(snap.children[0], a11y::Role::Tab) == 1);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Only") != nullptr);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Beta") == nullptr);
  CHECK(find_a11y_node(snap, a11y::Role::Button, "Close Only") != nullptr);
  CHECK(count_a11y_role(snap.children[0], a11y::Role::Button) == 2);
  const a11y::Node* only =
      find_a11y_node(snap, a11y::Role::Tab, "Only");
  CHECK(only && only->selected && only->focused);
  CHECK(only && only->index_in_set == 0 && only->item_count == 1);
  sink.batches.clear();

  // Clearing on_add removes the add element and notifies structure.
  strip->set_on_add({});
  pump();
  CHECK(has_event(strip->a11y_id(), a11y::Change::Structure));
  CHECK(strip->add_rect().is_empty());
  snap = a11y::snapshot(root);
  CHECK(find_a11y_node(snap, a11y::Role::Button, "Add tab") == nullptr);
  CHECK(count_a11y_role(snap.children[0], a11y::Role::Button) == 1);
  sink.batches.clear();

  // Overflow exposes scroll buttons as enabled/disabled press actions.
  strip->set_on_add([] {});
  strip->set_bounds({20, 30, 180, 30});
  strip->set_items({"One", "Two", "Three", "Four", "Five"});
  CHECK(strip->max_scroll_offset() > 0);
  snap = a11y::snapshot(root);
  const a11y::Node* scroll_left =
      find_a11y_node(snap, a11y::Role::Button, "Scroll tabs left");
  const a11y::Node* scroll_right =
      find_a11y_node(snap, a11y::Role::Button, "Scroll tabs right");
  CHECK(scroll_left && scroll_right);
  if (scroll_left && scroll_right) {
    CHECK(!scroll_left->enabled);
    CHECK(scroll_right->enabled);
    CHECK(!a11y::perform(root, scroll_left->id, a11y::Action::Press));
    CHECK(strip->scroll_offset() == 0);
    CHECK(a11y::perform(root, scroll_right->id, a11y::Action::Press));
    CHECK(strip->scroll_offset() > 0);
    pump();
    snap = a11y::snapshot(root);
    const a11y::Node* scroll_left_now =
        find_a11y_node(snap, a11y::Role::Button, "Scroll tabs left");
    CHECK(scroll_left_now && scroll_left_now->enabled);
  }
  pump();
  sink.batches.clear();

  // Focus loss clears the selected tab's focused state and notifies it.
  snap = a11y::snapshot(root);
  const a11y::Node* one_before =
      find_a11y_node(snap, a11y::Role::Tab, "One");
  CHECK(one_before && one_before->focused);
  const uint64_t one_id = one_before ? one_before->id : 0;
  sink.batches.clear();
  root.set_focus(nullptr);
  pump();
  CHECK(has_event(one_id, a11y::Change::Focused));
  snap = a11y::snapshot(root);
  CHECK(!snap.children[0].focused);
  const a11y::Node* one = find_a11y_node(snap, a11y::Role::Tab, "One");
  CHECK(one && !one->focused);
  a11y::set_change_sink(nullptr);
}

void test_tab_strip_title_bold_and_no_close() {
  RootView root;
  root.set_size({700, 120});
  auto* strip = root.add_child(std::make_unique<TabStrip>());
  strip->set_bounds({10, 10, 560, 30});
  strip->set_items({"Connection", "Display", "Server monitoring", "Read-only"});
  int changed = 0;
  strip->set_on_changed([&](int) { ++changed; });
  CHECK(strip->close_rect(0).is_empty());
  CHECK(strip->close_rect(3).is_empty());
  a11y::Node snap = a11y::snapshot(root);
  CHECK(count_a11y_role(snap, a11y::Role::Button) == 0);
  const float no_close_w = strip->tab_rect(0).w;

  // No close target: clicking where the close button would be selects.
  const Rect tab1 = strip->tab_rect(1);
  const Point p{10 + tab1.right() - 8.0f, 10 + tab1.y + tab1.h * 0.5f};
  root.dispatch_mouse(mouse(MouseKind::Down, p.x, p.y, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, p.x, p.y, MouseButton::Left));
  CHECK(strip->selected() == 1 && changed == 1);

  strip->set_on_close([](int) {});
  CHECK(!strip->close_rect(0).is_empty());
  CHECK(std::fabs((strip->tab_rect(0).w - no_close_w) - 16.0f) < 0.1f);
  snap = a11y::snapshot(root);
  CHECK(count_a11y_role(snap, a11y::Role::Button) == 4);

  // Every tab reserves the bold title width; selection does not move tabs.
  for (int i = 0; i < 4; ++i) {
    const float bold =
        measure_ui_text(strip->title(i), FontSpec{12.0f, true});
    CHECK(strip->tab_rect(i).w - 32.0f >= bold - 0.01f);
  }
  strip->set_selected(0);
  const Rect before = strip->tab_rect(1);
  strip->set_selected(1);
  CHECK(strip->tab_rect(1).w == before.w);
  CHECK(strip->tab_rect(1).x == before.x);

  strip->set_on_close({});
  CHECK(strip->close_rect(0).is_empty());
  CHECK(std::fabs(strip->tab_rect(0).w - no_close_w) < 0.01f);
  snap = a11y::snapshot(root);
  CHECK(count_a11y_role(snap, a11y::Role::Button) == 0);
}

void test_tab_strip_set_items_selection_and_notifications() {
  {
    RootView root;
    root.set_size({420, 120});
    auto* strip = root.add_child(std::make_unique<TabStrip>());
    strip->set_bounds({10, 10, 360, 30});
    strip->set_on_close([](int) {});
    strip->set_items({"One", "Two", "Three"});
    strip->set_selected(1);
    int changed = 0;
    strip->set_on_changed([&](int) { ++changed; });

    strip->set_items({"Two", "Three"}, 0);
    CHECK(strip->selected() == 0);
    CHECK(strip->title(0) == "Two");
    CHECK(strip->item_count() == 2);
    CHECK(changed == 0);
    strip->set_items({"Two", "Three"}, 1);
    CHECK(strip->selected() == 1 && changed == 0);
    strip->set_items({"A", "B"}, 99);
    CHECK(strip->selected() == 1 && strip->title(1) == "B");
    strip->set_items({"A", "B"}, -5);
    CHECK(strip->selected() == 0 && strip->title(0) == "A");
    strip->set_items({}, 0);
    CHECK(strip->selected() == -1 && strip->item_count() == 0);
    strip->set_items({"One", "Two", "Three"});
    CHECK(strip->selected() == 0);
    strip->set_selected(2);
    strip->set_items({"Alpha", "Beta", "Gamma"});
    CHECK(strip->selected() == 2 && strip->title(2) == "Gamma");
    strip->set_items({"X", "Y"});
    CHECK(strip->selected() == 1 && strip->title(1) == "Y");
    CHECK(changed == 0);
  }

  class MockSink final : public a11y::ChangeSink {
   public:
    std::vector<std::vector<a11y::ChangeEvent>> batches;
    void on_changes(const std::vector<a11y::ChangeEvent>& events) override {
      batches.push_back(events);
    }
  };
  RootView root;
  root.set_size({420, 140});
  auto* strip = root.add_child(std::make_unique<TabStrip>());
  strip->set_bounds({10, 10, 360, 30});
  strip->set_on_close([](int) {});
  strip->set_items({"One", "Two", "Three"});
  strip->set_selected(1);
  root.set_focus(strip);
  MockSink sink;
  a11y::set_change_sink(&sink);
  auto pump = [] {
    detail::pump_loop_for_test(std::chrono::steady_clock::now());
  };
  auto has_event = [&](uint64_t id, a11y::Change bit) {
    for (const auto& batch : sink.batches) {
      for (const a11y::ChangeEvent& event : batch) {
        if (event.node_id == id && a11y::has_change(event.changes, bit))
          return true;
      }
    }
    return false;
  };
  pump();
  sink.batches.clear();
  const uint64_t one_id = a11y::make_virtual_id(strip->a11y_id(), 0);
  const uint64_t two_id = a11y::make_virtual_id(strip->a11y_id(), 1);
  const uint64_t three_id = a11y::make_virtual_id(strip->a11y_id(), 2);

  // Removing Two keeps Three's identity and moves it into the selected
  // index; it becomes the focused tab with its existing id.
  strip->set_items({"One", "Three"}, 1);
  pump();
  CHECK(!has_event(one_id, a11y::Change::Name));
  CHECK(has_event(three_id, a11y::Change::Focused));
  CHECK(has_event(three_id, a11y::Change::Selected));
  CHECK(has_event(strip->a11y_id(), a11y::Change::Structure));
  CHECK(has_event(strip->a11y_id(), a11y::Change::Selection));
  a11y::Node snap = a11y::snapshot(root);
  const a11y::Node* three =
      find_a11y_node(snap, a11y::Role::Tab, "Three");
  CHECK(three && three->selected && three->focused);
  CHECK(three && three->id == three_id);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Two") == nullptr);
  sink.batches.clear();

  // Inserting new titles gives only the new tabs Name events; Three keeps
  // its id and focus.
  strip->set_items({"First", "Three", "Four"}, 1);
  pump();
  snap = a11y::snapshot(root);
  const a11y::Node* first =
      find_a11y_node(snap, a11y::Role::Tab, "First");
  const a11y::Node* four =
      find_a11y_node(snap, a11y::Role::Tab, "Four");
  CHECK(first && four);
  const uint64_t first_id = first ? first->id : 0;
  const uint64_t four_id = four ? four->id : 0;
  CHECK(first_id != 0 && four_id != 0);
  CHECK(has_event(first_id, a11y::Change::Name));
  CHECK(has_event(four_id, a11y::Change::Name));
  CHECK(!has_event(three_id, a11y::Change::Name));
  CHECK(has_event(three_id, a11y::Change::Focused));
  CHECK(!has_event(two_id, a11y::Change::Name));
  sink.batches.clear();

  // With the strip unfocused, an in-place title change at the selected
  // position keeps the old identity and reports a name change without a
  // selection change or Focused.
  root.set_focus(nullptr);
  pump();
  sink.batches.clear();
  strip->set_items({"First", "Second", "Four"}, 1);
  pump();
  snap = a11y::snapshot(root);
  const a11y::Node* second =
      find_a11y_node(snap, a11y::Role::Tab, "Second");
  CHECK(second != nullptr);
  CHECK(second && second->id == three_id);
  CHECK(second && second->selected && !second->focused);
  CHECK(has_event(three_id, a11y::Change::Name));
  CHECK(!has_event(three_id, a11y::Change::Selected));
  CHECK(!has_event(three_id, a11y::Change::Focused));
  CHECK(!has_event(strip->a11y_id(), a11y::Change::Selection));
  a11y::set_change_sink(nullptr);
}

void test_tab_strip_visibility_and_empty_focus() {
  class MockSink final : public a11y::ChangeSink {
   public:
    std::vector<std::vector<a11y::ChangeEvent>> batches;
    void on_changes(const std::vector<a11y::ChangeEvent>& events) override {
      batches.push_back(events);
    }
  };

  {
    RootView root;
    root.set_size({640, 160});
    auto* field1 = root.add_child(std::make_unique<TextField>());
    field1->set_bounds({10, 10, 120, 28});
    auto* strip = root.add_child(std::make_unique<TabStrip>());
    strip->set_bounds({10, 50, 360, 30});
    auto* field2 = root.add_child(std::make_unique<TextField>());
    field2->set_bounds({10, 90, 120, 28});
    root.layout();
    CHECK(!strip->can_focus());

    root.set_focus(field1);
    root.dispatch_key(key_down(kKeyTab));
    CHECK(root.focused() == field2);
    root.dispatch_key(key_down(kKeyTab, false, true));
    CHECK(root.focused() == field1);

    strip->set_items({"A", "B"});
    CHECK(strip->can_focus());
    root.layout();
    root.set_focus(field1);
    root.dispatch_key(key_down(kKeyTab));
    CHECK(root.focused() == strip);

    MockSink sink;
    a11y::set_change_sink(&sink);
    auto pump = [] {
      detail::pump_loop_for_test(std::chrono::steady_clock::now());
    };
    auto has_event = [&](uint64_t id, a11y::Change bit) {
      for (const auto& batch : sink.batches) {
        for (const a11y::ChangeEvent& event : batch) {
          if (event.node_id == id && a11y::has_change(event.changes, bit))
            return true;
        }
      }
      return false;
    };
    pump();
    sink.batches.clear();

    strip->set_items({});
    pump();
    CHECK(root.focused() == strip);
    CHECK(!strip->can_focus());
    CHECK(has_event(strip->a11y_id(), a11y::Change::Focused));
    a11y::Node snap = a11y::snapshot(root);
    const a11y::Node* group =
        find_a11y_node(snap, a11y::Role::TabGroup, "Tabs");
    CHECK(group != nullptr);
    if (group) CHECK(group->focused);
    CHECK(count_a11y_role(snap, a11y::Role::Tab) == 0);
    NullCanvas canvas;
    strip->paint_tree(canvas);
    CHECK(has_color(canvas.fill_colors, Theme::colors().text));

    root.dispatch_key(key_down(kKeyTab));
    CHECK(root.focused() == field1);
    strip->set_items({"Back"});
    root.set_focus(strip);
    snap = a11y::snapshot(root);
    group = find_a11y_node(snap, a11y::Role::TabGroup, "Tabs");
    CHECK(group != nullptr && !group->focused);
    const a11y::Node* back =
        find_a11y_node(snap, a11y::Role::Tab, "Back");
    CHECK(back && back->focused && back->selected);
    a11y::set_change_sink(nullptr);
  }

  {
    RootView root;
    root.set_size({1000, 160});
    auto* strip = root.add_child(std::make_unique<TabStrip>());
    strip->set_on_close([](int) {});
    strip->set_bounds({10, 10, 900, 30});
    strip->set_items({"Document 1", "Document 2", "Document 3",
                      "Document 4", "Document 5", "Document 6",
                      "Document 7", "Document 8"});
    strip->set_selected(7);
    const auto selected_visible = [&](int index) {
      const Rect tr = strip->tab_rect(index);
      const Rect view = strip->viewport_rect();
      return tr.x >= view.x - 0.6f &&
             tr.right() <= view.right() + 0.6f;
    };
    CHECK(selected_visible(7));
    strip->set_bounds({10, 10, 400, 30});
    CHECK(selected_visible(7));
    CHECK(strip->scroll_offset() > 0);

    strip->set_selected(0);
    strip->set_scroll_offset(strip->max_scroll_offset());
    CHECK(strip->scroll_offset() > 0);
    CHECK(!selected_visible(0));
    const float scrolled = strip->scroll_offset();
    strip->set_bounds({10, 10, 380, 30});
    CHECK(std::fabs(strip->scroll_offset() - scrolled) < 0.6f);
    CHECK(!selected_visible(0));
  }

  {
    RootView root;
    root.set_size({500, 140});
    auto* strip = root.add_child(std::make_unique<TabStrip>());
    strip->set_bounds({10, 10, 400, 30});
    strip->set_on_close([](int) {});
    std::vector<std::string> titles = {
        "First document title", "Second document title",
        "Third document title", "Fourth document title",
        "Fifth document title"};
    strip->set_items(titles);
    strip->set_selected(4);
    const auto selected_visible = [&](int index) {
      const Rect tr = strip->tab_rect(index);
      const Rect view = strip->viewport_rect();
      return tr.x >= view.x - 0.6f &&
             tr.right() <= view.right() + 0.6f;
    };
    CHECK(selected_visible(4));
    titles.push_back("Sixth document title");
    titles.push_back("Seventh document title");
    titles.push_back("Eighth document title");
    strip->set_items(titles);
    CHECK(strip->selected() == 4);
    CHECK(selected_visible(4));

    strip->set_selected(0);
    strip->set_scroll_offset(strip->max_scroll_offset());
    CHECK(!selected_visible(0));
    const float scrolled = strip->scroll_offset();
    titles.push_back("Ninth document title");
    strip->set_items(titles);
    CHECK(std::fabs(strip->scroll_offset() - scrolled) < 0.6f);
    CHECK(!selected_visible(0));
  }
}

void test_tab_strip_theme_and_scale() {
  ThemeColors custom = classic_modern_theme();
  custom.chrome = Color::rgb(30, 40, 50);
  custom.bevel_shadow = Color::rgb(60, 70, 80);
  custom.card_border = Color::rgb(90, 100, 110);
  custom.control_border = Color::rgb(120, 130, 140);
  custom.card = Color::rgb(210, 220, 230);
  custom.button = Color::rgb(150, 160, 170);
  custom.panel = Color::rgb(60, 70, 80);
  custom.button_hover = Color::rgb(170, 180, 190);
  custom.text = Color::rgb(11, 22, 33);
  custom.text_dim = Color::rgb(44, 55, 66);
  custom.accent = Color::rgb(77, 88, 99);
  custom.accent_strong = Color::rgb(88, 99, 110);
  custom.danger = Color::rgb(200, 30, 40);
  custom.button_disabled = Color::rgb(200, 202, 204);
  custom.bevel_light = Color::rgb(240, 242, 244);
  Theme::Scope theme(custom);

  RootView root;
  root.set_size({500, 140});
  auto* strip = root.add_child(std::make_unique<TabStrip>());
  strip->set_on_close([](int) {});
  strip->set_bounds({20, 30, 400, 30});
  strip->set_items({"Alpha", "Beta"});
  strip->set_selected(0);
  strip->set_on_add([] {});
  root.layout();
  root.set_focus(strip);

  NullCanvas canvas;
  strip->paint_tree(canvas);
  CHECK(!canvas.texts.empty());
  CHECK(has_color(canvas.fill_colors,
                  mix(custom.chrome, custom.bevel_shadow, 0.16f)));
  CHECK(has_color(canvas.rounded_colors, custom.card));
  CHECK(has_color(canvas.rounded_colors,
                  mix(custom.button, custom.panel, 0.55f)));
  CHECK(has_color(canvas.text_colors, custom.text));
  CHECK(has_color(canvas.text_colors, custom.text_dim));
  CHECK(has_color(canvas.fill_colors, custom.text));  // dotted focus outline

  const Rect close_beta = strip->close_rect(1);
  root.dispatch_mouse(mouse(MouseKind::Move,
                            20 + close_beta.x + close_beta.w * 0.5f,
                            30 + close_beta.y + close_beta.h * 0.5f));
  NullCanvas hot_canvas;
  strip->paint_tree(hot_canvas);
  CHECK(has_color(hot_canvas.rounded_colors,
                  mix(custom.button_hover, custom.danger, 0.18f)));
  CHECK(has_color(hot_canvas.line_colors, custom.danger));

  const float old_scale = ui_scale();
  const Color background = Color::rgb(255, 255, 255);
  auto packed = [](Color c) {
    return (static_cast<uint32_t>(c.a) << 24) |
           (static_cast<uint32_t>(c.r) << 16) |
           (static_cast<uint32_t>(c.g) << 8) | c.b;
  };
  for (float scale : {1.0f, 1.25f}) {
    RootView r;
    r.set_size({300, 100});
    auto* bg = r.add_child(std::make_unique<SolidFillView>(background));
    bg->set_bounds({0, 0, 300, 100});
    auto* s = r.add_child(std::make_unique<TabStrip>());
    s->set_bounds({20, 16, 220, 30});
    s->set_items({"Alpha", "Beta"});
    s->set_selected(0);
    s->set_on_add([] {});
    const int pw = static_cast<int>(std::lround(300 * scale));
    const int ph = static_cast<int>(std::lround(100 * scale));
    Blend2DCanvas blend;
    CHECK(blend.attach(pw, ph, scale));
    r.invalidate();
    blend.begin_frame();
    r.dispatch_paint(blend);
    blend.end_frame();
    BLImageData data;
    bl_image_get_data(&blend.image(), &data);
    const auto pixel_at = [&](float lx, float ly) {
      const int px = static_cast<int>(std::lround((20 + lx) * scale));
      const int py = static_cast<int>(std::lround((16 + ly) * scale));
      return bl_pixel(data, px, py);
    };
    const Rect t0 = s->tab_rect(0);
    const Rect t1 = s->tab_rect(1);
    CHECK(pixel_at(1, 1) ==
          packed(mix(custom.chrome, custom.bevel_shadow, 0.16f)));
    CHECK(pixel_at(t0.x + 6, t0.h - 4) == packed(custom.card));
    CHECK(pixel_at(t1.x + 6, t1.h - 4) ==
          packed(mix(custom.button, custom.panel, 0.55f)));
  }
  set_ui_scale(old_scale);
}

void test_tab_strip_marks() {
  Theme::Scope theme(classic_modern_theme());
  const float old_scale = ui_scale();
  constexpr float kPadLeft = 8.0f;
  constexpr float kMarkSize = 12.0f;
  constexpr float kMarkGap = 5.0f;
  constexpr float kMarkSpace = kMarkSize + kMarkGap;
  constexpr float kCloseSize = 16.0f;
  constexpr float kCloseMargin = 4.0f;

  set_ui_scale(1.0f);
  {
    RootView root;
    root.set_size({760, 120});
    auto* strip = root.add_child(std::make_unique<TabStrip>());
    strip->set_bounds({20, 20, 680, 30});
    strip->set_items({"Server monitoring", "Read-only", "Logs"});
    strip->set_on_close([](int) {});
    strip->set_on_add([] {});
    strip->set_selected(0);
    std::vector<TabStripMarkCall> calls;
    strip->set_mark(0, make_tab_strip_mark_draw(0, &calls), "connecting");
    strip->set_mark(2, make_tab_strip_mark_draw(2, &calls), "error");

    RootView plain_root;
    plain_root.set_size({760, 120});
    auto* plain = plain_root.add_child(std::make_unique<TabStrip>());
    plain->set_bounds({20, 20, 680, 30});
    plain->set_items({"Server monitoring", "Read-only", "Logs"});
    plain->set_on_close([](int) {});
    plain->set_on_add([] {});
    plain->set_selected(0);
    for (int i = 0; i < 3; ++i) {
      const float delta = strip->tab_rect(i).w - plain->tab_rect(i).w;
      if (i == 1) {
        CHECK(std::fabs(delta) < 0.01f);
      } else {
        CHECK(std::fabs(delta - kMarkSpace) < 0.01f);
      }
    }

    const Rect t0 = strip->tab_rect(0);
    const Rect t1 = strip->tab_rect(1);
    const Rect t2 = strip->tab_rect(2);
    TabStripMarkCanvas canvas;
    strip->paint_tree(canvas);
    CHECK(calls.size() == 2);
    const TabStripMarkCall* m0 = find_mark_call(calls, 0);
    const TabStripMarkCall* m2 = find_mark_call(calls, 2);
    CHECK(m0 != nullptr);
    CHECK(m2 != nullptr);
    if (m0) {
      CHECK(std::fabs(m0->bounds.x - (t0.x + kPadLeft)) < 0.01f);
      CHECK(std::fabs(m0->bounds.y -
                      ((t0.h - kMarkSize) * 0.5f)) < 0.01f);
      CHECK(std::fabs(m0->bounds.w - kMarkSize) < 0.01f);
      CHECK(std::fabs(m0->bounds.h - kMarkSize) < 0.01f);
      CHECK(t0.contains(m0->bounds));
      CHECK(m0->color == Theme::colors().text);
      CHECK(m0->bounds.right() <= strip->close_rect(0).x + 0.01f);
    }
    if (m2) {
      CHECK(std::fabs(m2->bounds.x - (t2.x + kPadLeft)) < 0.01f);
      CHECK(std::fabs(m2->bounds.y -
                      ((t2.h - kMarkSize) * 0.5f)) < 0.01f);
      CHECK(std::fabs(m2->bounds.w - kMarkSize) < 0.01f);
      CHECK(std::fabs(m2->bounds.h - kMarkSize) < 0.01f);
      CHECK(t2.contains(m2->bounds));
      CHECK(m2->color == Theme::colors().text_dim);
      CHECK(m2->bounds.right() <= strip->close_rect(2).x + 0.01f);
    }
    CHECK(canvas.texts.size() == 3);
    if (canvas.texts.size() == 3 && m0 && m2) {
      CHECK(std::fabs(canvas.text_positions[0].x -
                      (t0.x + kPadLeft + kMarkSpace)) < 0.01f);
      CHECK(std::fabs(canvas.text_positions[1].x - (t1.x + kPadLeft)) <
            0.01f);
      CHECK(std::fabs(canvas.text_positions[2].x -
                      (t2.x + kPadLeft + kMarkSpace)) < 0.01f);
      CHECK(std::fabs(canvas.text_positions[0].x -
                      (m0->bounds.right() + kMarkGap)) < 0.01f);
    }
    for (int i = 0; i < 3; ++i) {
      const Rect tr = strip->tab_rect(i);
      const Rect cr = strip->close_rect(i);
      CHECK(std::fabs(cr.x -
                      (tr.right() - kCloseMargin - kCloseSize)) < 0.01f);
      CHECK(std::fabs(cr.y - ((tr.h - kCloseSize) * 0.5f)) < 0.01f);
      CHECK(std::fabs(cr.w - kCloseSize) < 0.01f);
      CHECK(std::fabs(cr.h - kCloseSize) < 0.01f);
      CHECK(tr.contains(cr));
    }

    a11y::Node snap = a11y::snapshot(root);
    const a11y::Node* marked0 =
        find_a11y_node(snap, a11y::Role::Tab,
                       "Server monitoring, connecting");
    const a11y::Node* plain1 =
        find_a11y_node(snap, a11y::Role::Tab, "Read-only");
    const a11y::Node* marked2 =
        find_a11y_node(snap, a11y::Role::Tab, "Logs, error");
    CHECK(marked0 != nullptr);
    CHECK(plain1 != nullptr);
    CHECK(marked2 != nullptr);
    if (marked0) CHECK(marked0->selected);
    if (plain1) CHECK(!plain1->selected);
    if (marked2) CHECK(!marked2->selected);
    CHECK(find_a11y_node(snap, a11y::Role::Button,
                         "Close Server monitoring") != nullptr);
    CHECK(find_a11y_node(snap, a11y::Role::Button, "Close Read-only") !=
          nullptr);
    CHECK(find_a11y_node(snap, a11y::Role::Button, "Close Logs") != nullptr);

    int changed = 0;
    int closed = -1;
    int contexts = 0;
    int last_context = -1;
    strip->set_on_changed([&](int) { ++changed; });
    strip->set_on_close([&](int i) { closed = i; });
    strip->set_on_context([&](int i, Point) {
      ++contexts;
      last_context = i;
    });
    const auto root_pt = [&](Point local) {
      return Point{20.0f + local.x, 20.0f + local.y};
    };
    const auto center = [](const Rect& r) {
      return Point{r.x + r.w * 0.5f, r.y + r.h * 0.5f};
    };
    strip->set_selected(1);
    if (m0) {
      const Point p = root_pt(center(m0->bounds));
      root.dispatch_mouse(mouse(MouseKind::Down, p.x, p.y,
                                MouseButton::Left));
      root.dispatch_mouse(mouse(MouseKind::Up, p.x, p.y, MouseButton::Left));
    }
    CHECK(strip->selected() == 0 && changed == 1 && closed == -1);

    const Point c2 = root_pt(center(strip->close_rect(2)));
    root.dispatch_mouse(
        mouse(MouseKind::Down, c2.x, c2.y, MouseButton::Left));
    root.dispatch_mouse(mouse(MouseKind::Up, c2.x, c2.y, MouseButton::Left));
    CHECK(closed == 2 && strip->selected() == 0);

    closed = -1;
    const Point c1 = root_pt(center(strip->close_rect(1)));
    if (m0) {
      const Point m0p = root_pt(center(m0->bounds));
      root.dispatch_mouse(
          mouse(MouseKind::Down, c1.x, c1.y, MouseButton::Left));
      root.dispatch_mouse(mouse(MouseKind::Move, m0p.x, m0p.y));
      root.dispatch_mouse(
          mouse(MouseKind::Up, m0p.x, m0p.y, MouseButton::Left));
    }
    CHECK(closed == -1 && strip->selected() == 0);

    if (m2) {
      const Point m2p = root_pt(center(m2->bounds));
      root.dispatch_mouse(
          mouse(MouseKind::Down, m2p.x, m2p.y, MouseButton::Right));
      root.dispatch_mouse(
          mouse(MouseKind::Up, m2p.x, m2p.y, MouseButton::Right));
      CHECK(contexts == 1 && last_context == 2 && strip->selected() == 0);
      root.dispatch_mouse(
          mouse(MouseKind::Down, m2p.x, m2p.y, MouseButton::Middle));
      root.dispatch_mouse(
          mouse(MouseKind::Up, m2p.x, m2p.y, MouseButton::Middle));
      CHECK(closed == 2 && strip->selected() == 0);
    }

    strip->set_mark(-1, make_tab_strip_mark_draw(9, &calls), "ignored");
    strip->set_mark(3, make_tab_strip_mark_draw(9, &calls), "ignored");
    snap = a11y::snapshot(root);
    CHECK(find_a11y_node(snap, a11y::Role::Tab,
                         "Server monitoring, connecting") != nullptr);
    CHECK(find_a11y_node(snap, a11y::Role::Tab, "Read-only") != nullptr);
    CHECK(find_a11y_node(snap, a11y::Role::Tab, "Logs, error") != nullptr);
  }

  // Narrow tabs keep the mark space and shorten the title inside the
  // remaining area at each scale.
  for (float scale : {1.0f, 1.25f, 2.0f}) {
    set_ui_scale(scale);
    RootView root;
    root.set_size({380, 120});
    auto* strip = root.add_child(std::make_unique<TabStrip>());
    strip->set_bounds({10, 10, 300, 30});
    strip->set_on_close([](int) {});
    strip->set_items({"First document title", "Second document title",
                      "Third document title"});
    strip->set_selected(0);
    std::vector<TabStripMarkCall> calls;
    for (int i = 0; i < 3; ++i)
      strip->set_mark(i, make_tab_strip_mark_draw(i, &calls), "busy");
    CHECK(strip->max_scroll_offset() == 0);
    TabStripMarkCanvas canvas;
    strip->paint_tree(canvas);
    CHECK(calls.size() == 3);
    CHECK(canvas.texts.size() == 3);
    for (int i = 0; i < 3; ++i) {
      const Rect tr = strip->tab_rect(i);
      CHECK(tr.w >= 72.0f + kMarkSpace - 0.01f);
      const TabStripMarkCall* call = find_mark_call(calls, i);
      CHECK(call != nullptr);
      if (call) {
        CHECK(std::fabs(call->bounds.x - (tr.x + kPadLeft)) < 0.01f);
        CHECK(std::fabs(call->bounds.y -
                        ((tr.h - kMarkSize) * 0.5f)) < 0.01f);
        CHECK(std::fabs(call->bounds.w - kMarkSize) < 0.01f);
        CHECK(std::fabs(call->bounds.h - kMarkSize) < 0.01f);
        CHECK(tr.contains(call->bounds));
      }
      const Rect cr = strip->close_rect(i);
      CHECK(std::fabs(cr.x -
                      (tr.right() - kCloseMargin - kCloseSize)) < 0.01f);
      CHECK(std::fabs(cr.y - ((tr.h - kCloseSize) * 0.5f)) < 0.01f);
      CHECK(std::fabs(cr.w - kCloseSize) < 0.01f);
      CHECK(std::fabs(cr.h - kCloseSize) < 0.01f);
      CHECK(tr.contains(cr));
      if (i < static_cast<int>(canvas.texts.size())) {
        CHECK(ends_with_ellipsis(canvas.texts[i]));
        CHECK(std::fabs(canvas.text_positions[i].x -
                        (tr.x + kPadLeft + kMarkSpace)) < 0.01f);
        const float drawn_w = canvas.measure_text(
            canvas.texts[i], FontSpec{12.0f, i == 0, false});
        CHECK(drawn_w <= tr.w - (32.0f + kMarkSpace) + 0.05f);
        CHECK(canvas.text_positions[i].x + drawn_w <= cr.x - 4.0f + 0.05f);
      }
      if (call) CHECK(call->bounds.right() <= canvas.text_positions[i].x -
                                                 kMarkGap + 0.01f);
    }

    int closed = -1;
    strip->set_on_close([&](int i) { closed = i; });
    const auto root_pt = [&](Point local) {
      return Point{10.0f + local.x, 10.0f + local.y};
    };
    const auto center = [](const Rect& r) {
      return Point{r.x + r.w * 0.5f, r.y + r.h * 0.5f};
    };
    const Rect cr1 = strip->close_rect(1);
    const Point p1 = root_pt(
        {cr1.x + cr1.w * 0.5f, cr1.y + cr1.h * 0.5f});
    root.dispatch_mouse(
        mouse(MouseKind::Down, p1.x, p1.y, MouseButton::Left));
    root.dispatch_mouse(mouse(MouseKind::Up, p1.x, p1.y, MouseButton::Left));
    CHECK(closed == 1 && strip->selected() == 0);
    const TabStripMarkCall* m2 = find_mark_call(calls, 2);
    CHECK(m2 != nullptr);
    if (m2) {
      const Point p2 = root_pt(center(m2->bounds));
      root.dispatch_mouse(
          mouse(MouseKind::Down, p2.x, p2.y, MouseButton::Left));
      root.dispatch_mouse(
          mouse(MouseKind::Up, p2.x, p2.y, MouseButton::Left));
      CHECK(strip->selected() == 2);
    }
  }

  // Overflowing marked strips keep scroll controls, hit targets and marks
  // in their areas at 1 and 1.25.
  for (float scale : {1.0f, 1.25f}) {
    set_ui_scale(scale);
    RootView root;
    root.set_size({400, 120});
    auto* strip = root.add_child(std::make_unique<TabStrip>());
    strip->set_bounds({20, 20, 220, 30});
    strip->set_on_close([](int) {});
    strip->set_on_add([] {});
    strip->set_items({"Server monitoring", "Second document",
                      "Third document", "Fourth document",
                      "Fifth document"});
    strip->set_selected(0);
    std::vector<TabStripMarkCall> calls;
    strip->set_mark(0, make_tab_strip_mark_draw(0, &calls), "ready");
    strip->set_mark(2, make_tab_strip_mark_draw(2, &calls), "error");
    strip->set_mark(4, make_tab_strip_mark_draw(4, &calls), "connecting");
    CHECK(strip->max_scroll_offset() > 0);
    const Rect sl = strip->scroll_left_rect();
    const Rect sr = strip->scroll_right_rect();
    const Rect add = strip->add_rect();
    const Rect vp = strip->viewport_rect();
    CHECK(!sl.is_empty() && !sr.is_empty() && !add.is_empty());
    CHECK(!sl.intersects(sr) && !sl.intersects(vp) && !sr.intersects(vp));
    CHECK(add.x >= sr.right());
    CHECK(strip->tab_rect(0).w >= 72.0f + kMarkSpace - 0.01f);

    const Point wheel{20.0f + vp.x + 20.0f,
                      20.0f + vp.y + vp.h * 0.5f};
    root.dispatch_mouse(
        {MouseKind::Wheel, wheel, MouseButton::None, -1.0f});
    CHECK(strip->scroll_offset() > 0);

    TabStripMarkCanvas canvas;
    calls.clear();
    strip->paint_tree(canvas);
    CHECK(!calls.empty());
    for (const TabStripMarkCall& call : calls) {
      const Rect tr = strip->tab_rect(call.id);
      CHECK(std::fabs(call.bounds.w - kMarkSize) < 0.01f);
      CHECK(std::fabs(call.bounds.h - kMarkSize) < 0.01f);
      CHECK(tr.contains(call.bounds));
      CHECK(std::fabs(call.bounds.x - (tr.x + kPadLeft)) < 0.01f);
    }

    // Adding a mark keeps the selected tab visible when it was visible
    // before, without changing selection, focus or callbacks.
    const auto selected_visible = [&] {
      const Rect tr = strip->tab_rect(strip->selected());
      const Rect view = strip->viewport_rect();
      return tr.x >= view.x - 0.6f && tr.right() <= view.right() + 0.6f;
    };
    int changed = 0;
    strip->set_on_changed([&](int) { ++changed; });
    root.set_focus(strip);
    const float before_mark = strip->scroll_offset();
    strip->set_mark(1, make_tab_strip_mark_draw(1, &calls), "connecting");
    CHECK(selected_visible());
    CHECK(strip->scroll_offset() < before_mark);
    CHECK(strip->selected() == 0);
    CHECK(root.focused() == strip);
    CHECK(changed == 0);

    const Point sr_center{20.0f + sr.x + sr.w * 0.5f,
                          20.0f + sr.y + sr.h * 0.5f};
    const float before_button = strip->scroll_offset();
    root.dispatch_mouse(mouse(MouseKind::Down, sr_center.x, sr_center.y,
                              MouseButton::Left));
    root.dispatch_mouse(mouse(MouseKind::Up, sr_center.x, sr_center.y,
                              MouseButton::Left));
    CHECK(strip->scroll_offset() > before_button);
    const Rect sr_now = strip->scroll_right_rect();
    CHECK(std::fabs(sr_now.x - sr.x) < 0.01f);
    CHECK(std::fabs(strip->add_rect().x - add.x) < 0.01f);
    CHECK(std::fabs(strip->viewport_rect().x - vp.x) < 0.01f);
    CHECK(std::fabs(strip->viewport_rect().w - vp.w) < 0.01f);
  }
  set_ui_scale(old_scale);
}

void test_tab_strip_mark_visibility() {
  Theme::Scope theme(classic_modern_theme());
  const float old_scale = ui_scale();
  set_ui_scale(1.0f);
  const auto selected_visible = [](const TabStrip* strip) {
    if (strip->selected() < 0) return false;
    const Rect tr = strip->tab_rect(strip->selected());
    const Rect view = strip->viewport_rect();
    return tr.x >= view.x - 0.6f && tr.right() <= view.right() + 0.6f;
  };

  // Adding a tab to an overflowing marked strip clears its marks and
  // scrolls to the selected tab; re-applying marks keeps that tab visible.
  {
    RootView root;
    root.set_size({480, 120});
    auto* strip = root.add_child(std::make_unique<TabStrip>());
    strip->set_bounds({20, 20, 400, 30});
    strip->set_on_close([](int) {});
    strip->set_on_add([] {});
    strip->set_items({"One", "Two", "Three", "Four", "Five", "Six",
                      "Seven", "Eight"});
    strip->set_selected(0);
    std::vector<TabStripMarkCall> calls;
    for (int i = 0; i < 8; ++i)
      strip->set_mark(i, make_tab_strip_mark_draw(i, &calls), "ready");
    CHECK(strip->max_scroll_offset() > 0);
    strip->set_items({"One", "Two", "Three", "Four", "Five", "Six",
                      "Seven", "Eight", "Nine"},
                     8);
    CHECK(strip->item_count() == 9 && strip->selected() == 8);
    CHECK(strip->max_scroll_offset() > 0);
    CHECK(selected_visible(strip));
    for (int i = 0; i < 9; ++i) {
      strip->set_mark(i, make_tab_strip_mark_draw(i, &calls), "ready");
      CHECK(selected_visible(strip));
    }
  }

  // A selected tab scrolled out of view stays out of view, and the scroll
  // offset stays put when marks are added or removed.
  {
    RootView root;
    root.set_size({420, 120});
    auto* strip = root.add_child(std::make_unique<TabStrip>());
    strip->set_bounds({20, 20, 220, 30});
    strip->set_on_close([](int) {});
    strip->set_on_add([] {});
    strip->set_items({"One", "Two", "Three", "Four", "Five", "Six",
                      "Seven", "Eight"});
    strip->set_selected(0);
    std::vector<TabStripMarkCall> calls;
    for (int i = 0; i < 8; ++i)
      strip->set_mark(i, make_tab_strip_mark_draw(i, &calls), "ready");
    CHECK(strip->max_scroll_offset() > 120.0f);
    strip->set_scroll_offset(120.0f);
    CHECK(strip->scroll_offset() == 120.0f);
    CHECK(strip->tab_rect(0).right() <= strip->viewport_rect().x + 0.01f);
    CHECK(!selected_visible(strip));

    strip->set_mark(0, {}, {});
    CHECK(strip->scroll_offset() == 120.0f);
    CHECK(strip->tab_rect(0).right() <= strip->viewport_rect().x + 0.01f);
    CHECK(!selected_visible(strip));
    strip->set_mark(0, make_tab_strip_mark_draw(0, &calls), "ready");
    CHECK(strip->scroll_offset() == 120.0f);
    CHECK(strip->tab_rect(0).right() <= strip->viewport_rect().x + 0.01f);
    CHECK(!selected_visible(strip));
    strip->set_mark(1, {}, {});
    CHECK(strip->scroll_offset() == 120.0f);
    strip->set_mark(1, make_tab_strip_mark_draw(1, &calls), "ready");
    CHECK(strip->scroll_offset() == 120.0f);
    CHECK(strip->tab_rect(0).right() <= strip->viewport_rect().x + 0.01f);
  }

  // Removing marks keeps a visible selected tab visible, even when
  // shrinking earlier tabs would otherwise move it out of view.
  {
    RootView root;
    root.set_size({420, 120});
    auto* strip = root.add_child(std::make_unique<TabStrip>());
    strip->set_bounds({20, 20, 260, 30});
    strip->set_on_close([](int) {});
    strip->set_on_add([] {});
    strip->set_items({"One", "Two", "Three", "Four", "Five", "Six",
                      "Seven", "Eight"});
    strip->set_selected(4);
    std::vector<TabStripMarkCall> calls;
    for (int i = 0; i < 8; ++i) {
      strip->set_mark(i, make_tab_strip_mark_draw(i, &calls), "ready");
      CHECK(selected_visible(strip));
    }
    const Rect before = strip->tab_rect(strip->selected());
    const float target_x = strip->viewport_rect().x + 1.0f;
    strip->set_scroll_offset(strip->scroll_offset() + (before.x - target_x));
    CHECK(std::fabs(strip->tab_rect(strip->selected()).x - target_x) < 0.1f);
    CHECK(selected_visible(strip));
    for (int i = 0; i < 4; ++i) {
      strip->set_mark(i, {}, {});
      CHECK(selected_visible(strip));
    }
    strip->set_mark(4, {}, {});
    CHECK(selected_visible(strip));
  }
  set_ui_scale(old_scale);
}

void test_tab_strip_mark_a11y() {
  Theme::Scope theme(classic_modern_theme());
  const float old_scale = ui_scale();
  set_ui_scale(1.0f);

  class MockSink final : public a11y::ChangeSink {
   public:
    std::vector<std::vector<a11y::ChangeEvent>> batches;
    void on_changes(const std::vector<a11y::ChangeEvent>& events) override {
      batches.push_back(events);
    }
  };

  RootView root;
  root.set_size({520, 120});
  auto* strip = root.add_child(std::make_unique<TabStrip>());
  strip->set_bounds({10, 10, 420, 30});
  strip->set_items({"Alpha", "Beta", "Gamma"});
  strip->set_selected(1);
  int changed = 0;
  strip->set_on_changed([&](int) { ++changed; });
  std::vector<TabStripMarkCall> calls;
  strip->set_mark(0, make_tab_strip_mark_draw(0, &calls), "ready");
  auto connecting = make_tab_strip_mark_draw(1, &calls);
  strip->set_mark(1, connecting, "connecting");

  MockSink sink;
  a11y::set_change_sink(&sink);
  auto pump = [] {
    detail::pump_loop_for_test(std::chrono::steady_clock::now());
  };
  const auto has_event = [&](uint64_t id, a11y::Change bit) {
    for (const auto& batch : sink.batches)
      for (const a11y::ChangeEvent& event : batch)
        if (event.node_id == id && a11y::has_change(event.changes, bit))
          return true;
    return false;
  };
  root.set_focus(strip);
  pump();
  sink.batches.clear();

  const uint64_t tab0_id = a11y::make_virtual_id(strip->a11y_id(), 0);
  const uint64_t tab1_id = a11y::make_virtual_id(strip->a11y_id(), 1);
  const uint64_t tab2_id = a11y::make_virtual_id(strip->a11y_id(), 2);
  const Rect beta_before = strip->tab_rect(1);
  const float scroll_before = strip->scroll_offset();

  a11y::Node snap = a11y::snapshot(root);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Alpha, ready") != nullptr);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Beta, connecting") !=
        nullptr);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Gamma") != nullptr);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Beta") == nullptr);

  // Changing the selected focused tab's mark text announces once.
  auto error_draw = make_tab_strip_mark_draw(11, &calls);
  strip->set_mark(1, error_draw, "error");
  pump();
  CHECK(sink.batches.size() == 1);
  if (sink.batches.size() == 1) {
    CHECK(sink.batches[0].size() == 1);
    if (sink.batches[0].size() == 1) {
      CHECK(sink.batches[0][0].node_id == tab1_id);
      CHECK(sink.batches[0][0].changes == a11y::Change::Name);
    }
  }
  CHECK(changed == 0);
  CHECK(strip->selected() == 1 && root.focused() == strip);
  CHECK(strip->item_count() == 3 && strip->title(1) == "Beta");
  CHECK(std::fabs(strip->tab_rect(1).x - beta_before.x) < 0.01f);
  CHECK(std::fabs(strip->tab_rect(1).w - beta_before.w) < 0.01f);
  CHECK(strip->scroll_offset() == scroll_before);
  snap = a11y::snapshot(root);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Beta, error") != nullptr);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Beta, connecting") ==
        nullptr);
  calls.clear();
  {
    TabStripMarkCanvas canvas;
    strip->paint_tree(canvas);
  }
  CHECK(find_mark_call(calls, 1) == nullptr);
  CHECK(find_mark_call(calls, 11) != nullptr);

  // Setting the same mark again announces nothing.
  sink.batches.clear();
  strip->set_mark(1, error_draw, "error");
  pump();
  CHECK(sink.batches.empty());

  // Changing another tab's mark reports its accessible name change once.
  strip->set_mark(2, make_tab_strip_mark_draw(2, &calls), "idle");
  pump();
  CHECK(sink.batches.size() == 1);
  if (sink.batches.size() == 1) {
    CHECK(sink.batches[0].size() == 1);
    if (sink.batches[0].size() == 1) {
      CHECK(sink.batches[0][0].node_id == tab2_id);
      CHECK(sink.batches[0][0].changes == a11y::Change::Name);
    }
  }
  snap = a11y::snapshot(root);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Gamma, idle") != nullptr);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Beta, error") != nullptr);
  CHECK(strip->selected() == 1 && root.focused() == strip);
  CHECK(changed == 0);
  sink.batches.clear();
  strip->set_mark(2, make_tab_strip_mark_draw(2, &calls), "idle");
  pump();
  CHECK(sink.batches.empty());

  // A mark text change on the selected tab while the strip is not focused
  // still reports the name change once.
  root.set_focus(nullptr);
  pump();
  sink.batches.clear();
  strip->set_mark(1, make_tab_strip_mark_draw(12, &calls), "retry");
  pump();
  CHECK(sink.batches.size() == 1);
  if (sink.batches.size() == 1) {
    CHECK(sink.batches[0].size() == 1);
    if (sink.batches[0].size() == 1) {
      CHECK(sink.batches[0][0].node_id == tab1_id);
      CHECK(sink.batches[0][0].changes == a11y::Change::Name);
    }
  }
  snap = a11y::snapshot(root);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Beta, retry") != nullptr);
  root.set_focus(strip);
  pump();
  sink.batches.clear();
  strip->set_mark(1, make_tab_strip_mark_draw(13, &calls), "ready");
  pump();
  CHECK(has_event(tab1_id, a11y::Change::Name));
  CHECK(sink.batches.size() == 1);
  if (sink.batches.size() == 1) CHECK(sink.batches[0].size() == 1);

  // Clearing the selected mark announces the title-only name and gives the
  // space back without changing selection, focus or callbacks.
  sink.batches.clear();
  const float width_with_mark = strip->tab_rect(1).w;
  strip->set_mark(1, {}, {});
  pump();
  CHECK(has_event(tab1_id, a11y::Change::Name));
  CHECK(sink.batches.size() == 1);
  if (sink.batches.size() == 1) CHECK(sink.batches[0].size() == 1);
  snap = a11y::snapshot(root);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Beta") != nullptr);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Beta, ready") == nullptr);
  CHECK(strip->tab_rect(1).w < width_with_mark);
  CHECK(changed == 0 && strip->selected() == 1 && root.focused() == strip);

  // set_items with the same titles keeps marks, including selection-only
  // updates. Replacing titles by title keeps the matched tab's mark; new
  // titles get fresh ids and no mark.
  strip->set_items({"Alpha", "Beta", "Gamma"}, 1);
  snap = a11y::snapshot(root);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Alpha, ready") != nullptr);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Gamma, idle") != nullptr);
  strip->set_items({"Alpha", "Beta", "Gamma"}, 2);
  snap = a11y::snapshot(root);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Alpha, ready") != nullptr);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Gamma, idle") != nullptr);
  CHECK(strip->selected() == 2);

  root.set_focus(strip);
  pump();
  sink.batches.clear();
  strip->set_items({"Alpha", "Delta"});
  pump();
  snap = a11y::snapshot(root);
  const a11y::Node* delta =
      find_a11y_node(snap, a11y::Role::Tab, "Delta");
  CHECK(delta != nullptr);
  const uint64_t delta_id = delta ? delta->id : 0;
  CHECK(!has_event(tab0_id, a11y::Change::Name));
  CHECK(has_event(delta_id, a11y::Change::Name));
  CHECK(has_event(delta_id, a11y::Change::Focused));
  CHECK(has_event(delta_id, a11y::Change::Selected));
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Alpha, ready") != nullptr);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Delta") != nullptr);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Gamma, idle") == nullptr);
  calls.clear();
  {
    TabStripMarkCanvas canvas;
    strip->paint_tree(canvas);
  }
  CHECK(find_mark_call(calls, 0) != nullptr);
  CHECK(calls.size() == 1);

  strip->set_mark(-1, make_tab_strip_mark_draw(20, &calls), "bad");
  strip->set_mark(2, make_tab_strip_mark_draw(21, &calls), "bad");
  calls.clear();
  {
    TabStripMarkCanvas canvas;
    strip->paint_tree(canvas);
  }
  CHECK(find_mark_call(calls, 0) != nullptr);
  CHECK(calls.size() == 1);
  strip->set_mark(0, make_tab_strip_mark_draw(22, &calls), "new");
  snap = a11y::snapshot(root);
  CHECK(find_a11y_node(snap, a11y::Role::Tab, "Alpha, new") != nullptr);

  a11y::set_change_sink(nullptr);
  set_ui_scale(old_scale);
}

void test_tab_strip_ids_and_marks() {
  Theme::Scope theme(classic_modern_theme());
  const float old_scale = ui_scale();
  set_ui_scale(1.0f);

  RootView root;
  root.set_size({760, 140});
  auto* strip = root.add_child(std::make_unique<TabStrip>());
  strip->set_bounds({10, 10, 650, 30});
  strip->set_on_close([](int) {});
  strip->set_on_add([] {});
  using Item = TabStrip::Item;
  strip->set_tabs({{"a", "Alpha"}, {"b", "Beta"}, {"c", "Gamma"},
                   {"d", "Delta"}},
                  1);
  CHECK(strip->item_count() == 4);
  CHECK(strip->item_id(0) == "a");
  CHECK(strip->item_id(1) == "b");
  CHECK(strip->item_id(2) == "c");
  CHECK(strip->item_id(3) == "d");
  CHECK(strip->item_id(-1).empty());
  CHECK(strip->item_id(4).empty());
  CHECK(strip->index_of("c") == 2);
  CHECK(strip->index_of("missing") == -1);
  CHECK(strip->index_of("") == -1);

  const auto snapshot_tabs = [&] {
    const a11y::Node snap = a11y::snapshot(root);
    std::vector<const a11y::Node*> nodes;
    collect_a11y_nodes(snap, a11y::Role::Tab, nodes);
    std::vector<std::pair<std::string, uint64_t>> out;
    for (const a11y::Node* node : nodes)
      out.emplace_back(node->name, node->id);
    return out;
  };
  const auto snapshot_closes = [&] {
    const a11y::Node snap = a11y::snapshot(root);
    std::vector<const a11y::Node*> nodes;
    collect_a11y_nodes(snap, a11y::Role::Button, nodes);
    std::map<std::string, uint64_t> out;
    for (const a11y::Node* node : nodes)
      if (node->name.rfind("Close ", 0) == 0)
        out[node->name] = node->id;
    return out;
  };
  const auto id_for = [](const std::vector<std::pair<std::string, uint64_t>>&
                             tabs,
                         const char* name) -> uint64_t {
    for (const auto& entry : tabs)
      if (entry.first == name) return entry.second;
    return 0;
  };

  auto tabs = snapshot_tabs();
  CHECK(tabs.size() == 4);
  if (tabs.size() != 4) {
    set_ui_scale(old_scale);
    return;
  }
  CHECK(tabs[0].first == "Alpha" && tabs[1].first == "Beta");
  CHECK(tabs[2].first == "Gamma" && tabs[3].first == "Delta");
  const uint64_t alpha_id = id_for(tabs, "Alpha");
  const uint64_t beta_id = id_for(tabs, "Beta");
  const uint64_t gamma_id = id_for(tabs, "Gamma");
  const uint64_t delta_id = id_for(tabs, "Delta");
  CHECK(alpha_id != 0 && beta_id != 0 && gamma_id != 0 &&
        delta_id != 0);
  CHECK(alpha_id != beta_id && alpha_id != gamma_id &&
        alpha_id != delta_id && beta_id != gamma_id &&
        beta_id != delta_id && gamma_id != delta_id);
  const auto closes = snapshot_closes();
  CHECK(closes.count("Close Alpha") == 1);
  CHECK(closes.count("Close Beta") == 1);
  CHECK(closes.count("Close Gamma") == 1);
  CHECK(closes.count("Close Delta") == 1);
  const uint64_t close_alpha_id =
      closes.count("Close Alpha") ? closes.at("Close Alpha") : 0;
  const uint64_t close_beta_id =
      closes.count("Close Beta") ? closes.at("Close Beta") : 0;
  const uint64_t close_gamma_id =
      closes.count("Close Gamma") ? closes.at("Close Gamma") : 0;
  const uint64_t close_delta_id =
      closes.count("Close Delta") ? closes.at("Close Delta") : 0;
  CHECK(close_alpha_id != alpha_id && close_alpha_id != beta_id);
  CHECK(close_alpha_id != close_beta_id &&
        close_alpha_id != close_gamma_id &&
        close_alpha_id != close_delta_id);

  std::vector<TabStripMarkCall> calls;
  strip->set_mark("a", make_tab_strip_mark_draw(1, &calls), "ready");
  strip->set_mark("c", make_tab_strip_mark_draw(3, &calls), "busy");
  strip->set_mark("missing", make_tab_strip_mark_draw(90, &calls), "bad");
  strip->set_mark("", make_tab_strip_mark_draw(91, &calls), "bad");
  calls.clear();
  {
    TabStripMarkCanvas canvas;
    strip->paint_tree(canvas);
  }
  CHECK(calls.size() == 2);
  CHECK(find_mark_call(calls, 1) != nullptr);
  CHECK(find_mark_call(calls, 3) != nullptr);
  CHECK(find_mark_call(calls, 90) == nullptr);
  CHECK(find_mark_call(calls, 91) == nullptr);

  TabStripTestSink sink;
  a11y::set_change_sink(&sink);
  const auto pump = [] {
    detail::pump_loop_for_test(std::chrono::steady_clock::now());
  };
  const auto has_event = [&](uint64_t id, a11y::Change bit) {
    for (const auto& batch : sink.batches)
      for (const a11y::ChangeEvent& event : batch)
        if (event.node_id == id && a11y::has_change(event.changes, bit))
          return true;
    return false;
  };
  root.set_focus(strip);
  pump();
  sink.batches.clear();

  // A title change under a stable id keeps the tab and its mark and reports
  // the name change for both the tab and its close button.
  strip->set_tabs({{"a", "Alpha renamed"}, {"b", "Beta"}, {"c", "Gamma"},
                   {"d", "Delta"}},
                  1);
  pump();
  tabs = snapshot_tabs();
  CHECK(tabs.size() == 4);
  CHECK(id_for(tabs, "Alpha renamed, ready") == alpha_id);
  CHECK(id_for(tabs, "Beta") == beta_id);
  CHECK(id_for(tabs, "Gamma, busy") == gamma_id);
  CHECK(id_for(tabs, "Delta") == delta_id);
  CHECK(has_event(alpha_id, a11y::Change::Name));
  CHECK(has_event(close_alpha_id, a11y::Change::Name));
  CHECK(!has_event(beta_id, a11y::Change::Name));
  const auto closes_after_rename = snapshot_closes();
  CHECK(closes_after_rename.count("Close Alpha renamed") == 1);
  if (closes_after_rename.count("Close Alpha renamed"))
    CHECK(closes_after_rename.at("Close Alpha renamed") == close_alpha_id);
  sink.batches.clear();

  // Close the selected middle tab. The next tab becomes selected at the same
  // index, with a different accessibility id and Focused/Selected events.
  strip->set_selected(2);
  pump();
  sink.batches.clear();
  strip->set_tabs({{"a", "Alpha renamed"}, {"b", "Beta"}, {"d", "Delta"}},
                  2);
  pump();
  CHECK(strip->selected() == 2);
  CHECK(strip->item_count() == 3);
  tabs = snapshot_tabs();
  CHECK(tabs.size() == 3);
  CHECK(tabs.size() == 3 && tabs[0].first == "Alpha renamed, ready" &&
        tabs[0].second == alpha_id);
  CHECK(tabs.size() == 3 && tabs[1].first == "Beta" &&
        tabs[1].second == beta_id);
  CHECK(tabs.size() == 3 && id_for(tabs, "Delta") == delta_id);
  CHECK(gamma_id != delta_id);
  CHECK(has_event(delta_id, a11y::Change::Focused));
  CHECK(has_event(delta_id, a11y::Change::Selected));
  CHECK(has_event(strip->a11y_id(), a11y::Change::Structure));
  CHECK(has_event(strip->a11y_id(), a11y::Change::Selection));
  CHECK(!has_event(gamma_id, a11y::Change::Focused));
  CHECK(root.focused() == strip);
  {
    const a11y::Node snap = a11y::snapshot(root);
    const a11y::Node* delta =
        find_a11y_node(snap, a11y::Role::Tab, "Delta");
    CHECK(delta != nullptr);
    if (delta) {
      CHECK(delta->id == delta_id);
      CHECK(delta->selected && delta->focused);
      CHECK(delta->index_in_set == 2 && delta->item_count == 3);
    }
    CHECK(find_a11y_node(snap, a11y::Role::Tab, "Gamma, busy") == nullptr);
    CHECK(find_a11y_node(snap, a11y::Role::Button, "Close Gamma") == nullptr);
  }
  const auto closes_after_close = snapshot_closes();
  CHECK(closes_after_close.count("Close Delta") == 1);
  if (closes_after_close.count("Close Delta"))
    CHECK(closes_after_close.at("Close Delta") == close_delta_id);
  CHECK(closes_after_close.count("Close Gamma") == 0);
  sink.batches.clear();

  // Insert a new tab at the front; existing ids and marks stay with their
  // tabs and the new tab gets an id that was never used before.
  std::set<uint64_t> seen_ids = {alpha_id, beta_id, gamma_id, delta_id,
                                 close_alpha_id, close_beta_id,
                                 close_gamma_id, close_delta_id};
  strip->set_tabs({{"e", "Epsilon"}, {"a", "Alpha renamed"}, {"b", "Beta"},
                   {"d", "Delta"}},
                  3);
  pump();
  tabs = snapshot_tabs();
  CHECK(tabs.size() == 4);
  const uint64_t new_epsilon_id = id_for(tabs, "Epsilon");
  CHECK(new_epsilon_id != 0);
  CHECK(seen_ids.insert(new_epsilon_id).second);
  CHECK(seen_ids.find(new_epsilon_id) != seen_ids.end());
  CHECK(strip->index_of("e") == 0);
  CHECK(strip->index_of("a") == 1);
  CHECK(id_for(tabs, "Alpha renamed, ready") == alpha_id);
  CHECK(id_for(tabs, "Beta") == beta_id);
  CHECK(id_for(tabs, "Delta") == delta_id);
  CHECK(find_a11y_node(a11y::snapshot(root), a11y::Role::Tab,
                       "Epsilon") != nullptr);

  // Reorder: ids, marks and close buttons follow their tabs.
  strip->set_tabs({{"d", "Delta"}, {"a", "Alpha renamed"}, {"e", "Epsilon"},
                   {"b", "Beta"}},
                  1);
  pump();
  tabs = snapshot_tabs();
  CHECK(tabs.size() == 4 && tabs[0].first == "Delta" &&
        tabs[0].second == delta_id);
  CHECK(tabs.size() == 4 && tabs[1].first == "Alpha renamed, ready" &&
        tabs[1].second == alpha_id);
  CHECK(tabs.size() == 4 && tabs[2].first == "Epsilon" &&
        tabs[2].second == new_epsilon_id);
  CHECK(tabs.size() == 4 && tabs[3].first == "Beta" &&
        tabs[3].second == beta_id);
  const auto closes_after_reorder = snapshot_closes();
  CHECK(closes_after_reorder.count("Close Alpha renamed") == 1);
  if (closes_after_reorder.count("Close Alpha renamed"))
    CHECK(closes_after_reorder.at("Close Alpha renamed") == close_alpha_id);
  CHECK(closes_after_reorder.count("Close Beta") == 1);
  if (closes_after_reorder.count("Close Beta"))
    CHECK(closes_after_reorder.at("Close Beta") == close_beta_id);

  // set_mark by id still addresses the renamed and moved tab.
  sink.batches.clear();
  strip->set_mark("a", make_tab_strip_mark_draw(2, &calls), "ready2");
  pump();
  CHECK(has_event(alpha_id, a11y::Change::Name));
  CHECK(has_event(close_alpha_id, a11y::Change::Name) == false);
  tabs = snapshot_tabs();
  CHECK(id_for(tabs, "Alpha renamed, ready2") == alpha_id);
  calls.clear();
  strip->set_mark("missing", make_tab_strip_mark_draw(92, &calls), "bad");
  {
    TabStripMarkCanvas canvas;
    strip->paint_tree(canvas);
  }
  CHECK(find_mark_call(calls, 92) == nullptr);
  CHECK(find_mark_call(calls, 2) != nullptr);

  // Duplicate app ids: the first owns the id, later duplicates are unnamed
  // new tabs that cannot be addressed by the duplicate id.
  strip->set_tabs({{"dup", "First"}, {"dup", "Second"}, {"x", "Third"}}, 0);
  CHECK(strip->item_id(0) == "dup");
  CHECK(strip->item_id(1).empty());
  CHECK(strip->item_id(2) == "x");
  CHECK(strip->index_of("dup") == 0);
  CHECK(strip->index_of("Second") == -1);
  tabs = snapshot_tabs();
  CHECK(tabs.size() == 3);
  CHECK(id_for(tabs, "First") != 0 && id_for(tabs, "Second") != 0 &&
        id_for(tabs, "Third") != 0);
  CHECK(id_for(tabs, "First") != id_for(tabs, "Second"));
  calls.clear();
  strip->set_mark("dup", make_tab_strip_mark_draw(40, &calls), "dupmark");
  {
    TabStripMarkCanvas canvas;
    strip->paint_tree(canvas);
  }
  CHECK(calls.size() == 1);
  if (calls.size() == 1) CHECK(calls[0].id == 40);
  const a11y::Node dup_snap = a11y::snapshot(root);
  CHECK(find_a11y_node(dup_snap, a11y::Role::Tab, "First, dupmark") !=
        nullptr);
  CHECK(find_a11y_node(dup_snap, a11y::Role::Tab, "Second") != nullptr);

  // Reusing an app id after close always mints a fresh accessibility id.
  strip->set_tabs({}, -1);
  for (int i = 0; i < 64; ++i) {
    strip->set_tabs({{"loop", "Loop"}}, 0);
    tabs = snapshot_tabs();
    CHECK(tabs.size() == 1);
    if (tabs.size() == 1) {
      CHECK(tabs[0].first == "Loop");
      CHECK(seen_ids.insert(tabs[0].second).second);
    }
    const auto loop_closes = snapshot_closes();
    CHECK(loop_closes.count("Close Loop") == 1);
    if (loop_closes.count("Close Loop"))
      CHECK(seen_ids.insert(loop_closes.at("Close Loop")).second);
    strip->set_tabs({}, -1);
  }
  CHECK(strip->item_count() == 0);
  CHECK(strip->selected() == -1);

  // Tab slots, close buttons and the fixed add/scroll buttons share the
  // 32-bit virtual payload range without collisions.
  strip->set_bounds({10, 10, 160, 30});
  strip->set_tabs({{"one", "Long document one"},
                   {"two", "Long document two"},
                   {"three", "Long document three"}},
                  0);
  CHECK(strip->max_scroll_offset() > 0);
  const a11y::Node range_snap = a11y::snapshot(root);
  const auto low32 = [](uint64_t id) {
    return static_cast<uint32_t>(id & 0xffffffffull);
  };
  const a11y::Node* add_node =
      find_a11y_node(range_snap, a11y::Role::Button, "Add tab");
  const a11y::Node* scroll_left =
      find_a11y_node(range_snap, a11y::Role::Button, "Scroll tabs left");
  const a11y::Node* scroll_right =
      find_a11y_node(range_snap, a11y::Role::Button, "Scroll tabs right");
  CHECK(add_node && low32(add_node->id) == 0x80000000u);
  CHECK(scroll_left && low32(scroll_left->id) == 0x80000001u);
  CHECK(scroll_right && low32(scroll_right->id) == 0x80000002u);
  const char* range_titles[] = {"Long document one", "Long document two",
                                "Long document three"};
  const char* range_closes[] = {"Close Long document one",
                                "Close Long document two",
                                "Close Long document three"};
  for (int i = 0; i < 3; ++i) {
    const a11y::Node* tab =
        find_a11y_node(range_snap, a11y::Role::Tab, range_titles[i]);
    const a11y::Node* close =
        find_a11y_node(range_snap, a11y::Role::Button, range_closes[i]);
    CHECK(tab != nullptr && close != nullptr);
    if (tab && close) {
      const uint32_t slot = low32(tab->id);
      CHECK(slot <= 0x7ffffffcu);
      CHECK(low32(close->id) == 0x80000003u + slot);
    }
  }
  std::vector<uint64_t> range_ids;
  collect_a11y_ids(range_snap, range_ids);
  const std::set<uint64_t> unique_range_ids(range_ids.begin(),
                                            range_ids.end());
  CHECK(unique_range_ids.size() == range_ids.size());

  a11y::set_change_sink(nullptr);
  set_ui_scale(old_scale);
}

void test_tab_strip_title_matching_and_marks() {
  Theme::Scope theme(classic_modern_theme());
  const float old_scale = ui_scale();
  set_ui_scale(1.0f);

  RootView root;
  root.set_size({620, 120});
  auto* strip = root.add_child(std::make_unique<TabStrip>());
  strip->set_bounds({10, 10, 560, 30});
  strip->set_on_close([](int) {});
  const auto snapshot_tabs = [&] {
    const a11y::Node snap = a11y::snapshot(root);
    std::vector<const a11y::Node*> nodes;
    collect_a11y_nodes(snap, a11y::Role::Tab, nodes);
    std::vector<std::pair<std::string, uint64_t>> out;
    for (const a11y::Node* node : nodes)
      out.emplace_back(node->name, node->id);
    return out;
  };
  const auto id_for = [](const std::vector<std::pair<std::string, uint64_t>>&
                             tabs,
                         const char* name) -> uint64_t {
    for (const auto& entry : tabs)
      if (entry.first == name) return entry.second;
    return 0;
  };

  strip->set_items({"One", "Two", "Two", "Three"});
  auto tabs = snapshot_tabs();
  CHECK(tabs.size() == 4);
  if (tabs.size() != 4) {
    set_ui_scale(old_scale);
    return;
  }
  const uint64_t one_id = tabs[0].second;
  const uint64_t first_two_id = tabs[1].second;
  const uint64_t second_two_id = tabs[2].second;
  const uint64_t three_id = tabs[3].second;
  CHECK(one_id != first_two_id && first_two_id != second_two_id &&
        second_two_id != three_id);
  std::vector<TabStripMarkCall> calls;
  strip->set_mark(0, make_tab_strip_mark_draw(1, &calls), "one-ready");
  strip->set_mark(2, make_tab_strip_mark_draw(2, &calls), "two-second");
  strip->set_mark(3, make_tab_strip_mark_draw(3, &calls), "three-ready");

  // Closing one of two equal titles matches occurrences in old order: the
  // first Two stays and the second Two (with its mark) is removed.
  strip->set_items({"One", "Two", "Three"});
  tabs = snapshot_tabs();
  CHECK(tabs.size() == 3);
  CHECK(tabs.size() == 3 && tabs[0].first == "One, one-ready" &&
        tabs[0].second == one_id);
  CHECK(tabs.size() == 3 && tabs[1].first == "Two" &&
        tabs[1].second == first_two_id);
  CHECK(tabs.size() == 3 && tabs[2].first == "Three, three-ready" &&
        tabs[2].second == three_id);
  CHECK(find_a11y_node(a11y::snapshot(root), a11y::Role::Tab,
                       "Two, two-second") == nullptr);
  calls.clear();
  {
    TabStripMarkCanvas canvas;
    strip->paint_tree(canvas);
  }
  CHECK(find_mark_call(calls, 1) != nullptr);
  CHECK(find_mark_call(calls, 2) == nullptr);
  CHECK(find_mark_call(calls, 3) != nullptr);

  // Inserting a new title keeps every remaining tab's id and mark; the new
  // tab gets a new id and no mark.
  strip->set_items({"Zero", "One", "Two", "Three"});
  tabs = snapshot_tabs();
  CHECK(tabs.size() == 4);
  const uint64_t zero_id = id_for(tabs, "Zero");
  CHECK(zero_id != 0 && zero_id != one_id && zero_id != first_two_id &&
        zero_id != second_two_id && zero_id != three_id);
  CHECK(id_for(tabs, "One, one-ready") == one_id);
  CHECK(id_for(tabs, "Two") == first_two_id);
  CHECK(id_for(tabs, "Three, three-ready") == three_id);

  // Reorder: identities and marks follow titles.
  strip->set_items({"Three", "Zero", "One", "Two"});
  tabs = snapshot_tabs();
  CHECK(tabs.size() == 4 && tabs[0].second == three_id &&
        tabs[0].first == "Three, three-ready");
  CHECK(tabs.size() == 4 && tabs[1].second == zero_id &&
        tabs[1].first == "Zero");
  CHECK(tabs.size() == 4 && tabs[2].second == one_id &&
        tabs[2].first == "One, one-ready");
  CHECK(tabs.size() == 4 && tabs[3].second == first_two_id);

  // A titles-only in-place title change with equal counts keeps the old
  // identity at that position, clears its mark and keeps the other tabs.
  strip->set_mark(1, make_tab_strip_mark_draw(4, &calls), "zero-ready");
  tabs = snapshot_tabs();
  CHECK(id_for(tabs, "Zero, zero-ready") == zero_id);
  strip->set_items({"Three", "Renamed", "One", "Two"});
  tabs = snapshot_tabs();
  CHECK(tabs.size() == 4);
  CHECK(id_for(tabs, "Renamed") == zero_id);
  CHECK(id_for(tabs, "Renamed, zero-ready") == 0);
  CHECK(id_for(tabs, "Three, three-ready") == three_id);
  CHECK(id_for(tabs, "One, one-ready") == one_id);
  CHECK(id_for(tabs, "Two") == first_two_id);

  // Equal new titles get fresh identities; closing and recreating the
  // second occurrence does not reuse its id.
  strip->set_items({"Two", "Two"});
  tabs = snapshot_tabs();
  CHECK(tabs.size() == 2);
  const uint64_t kept_two_id = tabs.size() == 2 ? tabs[0].second : 0;
  const uint64_t new_two_id = tabs.size() == 2 ? tabs[1].second : 0;
  CHECK(kept_two_id == first_two_id);
  CHECK(new_two_id != 0 && new_two_id != first_two_id &&
        new_two_id != second_two_id && new_two_id != zero_id);
  strip->set_mark(0, make_tab_strip_mark_draw(5, &calls), "two-ready");
  strip->set_items({"Two"});
  tabs = snapshot_tabs();
  CHECK(tabs.size() == 1 && tabs[0].second == kept_two_id &&
        tabs[0].first == "Two, two-ready");
  strip->set_items({"Two", "Two"});
  tabs = snapshot_tabs();
  CHECK(tabs.size() == 2 && tabs[0].second == kept_two_id &&
        tabs[0].first == "Two, two-ready");
  CHECK(tabs.size() == 2 && tabs[1].second != new_two_id);

  // Titles-only updates match by title even after set_tabs, clear the app
  // id, and a later set_tabs with ids starts fresh because no old id
  // matches.
  strip->set_tabs({{"app", "Title"}, {"", "Other"}}, 0);
  const auto mixed_tabs = snapshot_tabs();
  CHECK(mixed_tabs.size() == 2);
  const uint64_t title_id = mixed_tabs.size() == 2 ? mixed_tabs[0].second : 0;
  const uint64_t other_id = mixed_tabs.size() == 2 ? mixed_tabs[1].second : 0;
  strip->set_mark("app", make_tab_strip_mark_draw(6, &calls), "ready");
  strip->set_items({"Title", "Other"});
  CHECK(strip->item_id(0).empty());
  CHECK(strip->item_id(1).empty());
  tabs = snapshot_tabs();
  CHECK(tabs.size() == 2 && tabs[0].second == title_id &&
        tabs[0].first == "Title, ready");
  CHECK(tabs.size() == 2 && tabs[1].second == other_id);
  strip->set_tabs({{"app", "Title"}, {"other", "Other"}}, 0);
  tabs = snapshot_tabs();
  CHECK(tabs.size() == 2);
  CHECK(id_for(tabs, "Title, ready") == 0);
  CHECK(id_for(tabs, "Title") != 0 && id_for(tabs, "Title") != title_id);
  CHECK(id_for(tabs, "Other") != 0 && id_for(tabs, "Other") != other_id);

  set_ui_scale(old_scale);
}

void test_tab_strip_state_follows_ids() {
  RootView root;
  root.set_size({420, 100});
  auto* strip = root.add_child(std::make_unique<TabStrip>());
  strip->set_bounds({10, 10, 340, 30});
  int closed = -1;
  strip->set_on_close([&](int index) { closed = index; });
  strip->set_tabs({{"a", "Alpha"}, {"b", "Beta"}, {"c", "Gamma"}}, 0);
  const auto root_point = [&](Point local) {
    return Point{10.0f + local.x, 10.0f + local.y};
  };
  const auto tab_center = [&](int index) {
    const Rect tr = strip->tab_rect(index);
    return root_point({tr.x + tr.w * 0.5f, tr.y + tr.h * 0.5f});
  };
  const auto close_center = [&](int index) {
    const Rect cr = strip->close_rect(index);
    return root_point({cr.x + cr.w * 0.5f, cr.y + cr.h * 0.5f});
  };

  // A middle-click press belongs to the tab id and resolves its current
  // index after a reorder.
  {
    const Point p = tab_center(2);
    root.dispatch_mouse(mouse(MouseKind::Down, p.x, p.y, MouseButton::Middle));
    strip->set_tabs({{"c", "Gamma"}, {"a", "Alpha"}, {"b", "Beta"}}, 0);
    const Point moved = tab_center(0);
    root.dispatch_mouse(mouse(MouseKind::Up, moved.x, moved.y,
                              MouseButton::Middle));
    CHECK(closed == 0);
  }

  // If the pressed tab disappears, releasing over the tab now at that
  // position does not close it.
  closed = -1;
  {
    strip->set_tabs({{"a", "Alpha"}, {"b", "Beta"}, {"c", "Gamma"}}, 0);
    const Point p = tab_center(1);
    root.dispatch_mouse(mouse(MouseKind::Down, p.x, p.y, MouseButton::Middle));
    strip->set_tabs({{"a", "Alpha"}, {"c", "Gamma"}}, 0);
    const Point at_same = tab_center(1);
    root.dispatch_mouse(mouse(MouseKind::Up, at_same.x, at_same.y,
                              MouseButton::Middle));
    CHECK(closed == -1);
  }

  // A left press on a close button follows its tab through a reorder and
  // the close button keeps the same accessibility id.
  closed = -1;
  {
    strip->set_tabs({{"a", "Alpha"}, {"b", "Beta"}, {"c", "Gamma"}}, 0);
    const a11y::Node before = a11y::snapshot(root);
    const a11y::Node* close_beta =
        find_a11y_node(before, a11y::Role::Button, "Close Beta");
    CHECK(close_beta != nullptr);
    const uint64_t close_beta_id = close_beta ? close_beta->id : 0;
    const Point p = close_center(1);
    root.dispatch_mouse(mouse(MouseKind::Down, p.x, p.y, MouseButton::Left));
    strip->set_tabs({{"a", "Alpha"}, {"c", "Gamma"}, {"b", "Beta"}}, 0);
    const Point moved = close_center(2);
    root.dispatch_mouse(mouse(MouseKind::Up, moved.x, moved.y,
                              MouseButton::Left));
    CHECK(closed == 2);
    const a11y::Node after = a11y::snapshot(root);
    const a11y::Node* close_beta_after =
        find_a11y_node(after, a11y::Role::Button, "Close Beta");
    CHECK(close_beta_after != nullptr && close_beta_after->id == close_beta_id);
  }

}

void test_tab_strip_hover_pointer() {
  Theme::Scope theme(classic_modern_theme());
  using Item = TabStrip::Item;
  const ThemeColors& t = Theme::colors();
  const Color hover_fill = mix(t.button_hover, t.panel, 0.55f);
  const Color plain_fill = mix(t.button, t.panel, 0.55f);
  const Color hot_close_fill = mix(t.button_hover, t.danger, 0.18f);

  const auto fill_at = [](TabStrip* strip, Point p) {
    NullCanvas canvas;
    strip->paint_tree(canvas);
    for (int i = static_cast<int>(canvas.fill_bounds.size()) - 1; i >= 0;
         --i) {
      if (canvas.fill_bounds[static_cast<size_t>(i)].contains(p))
        return canvas.fill_colors[static_cast<size_t>(i)];
    }
    return Color::rgba(0, 0, 0, 0);
  };
  const auto has_hot_close_at = [&](TabStrip* strip, Point p) {
    NullCanvas canvas;
    strip->paint_tree(canvas);
    for (size_t i = 0; i < canvas.rounded_bounds.size(); ++i) {
      if (canvas.rounded_bounds[i].contains(p) &&
          canvas.rounded_colors[i] == hot_close_fill)
        return true;
    }
    return false;
  };

  // Closing with the close button recomputes the hover from the pointer,
  // so the close button that moves under it keeps the highlight. Leave
  // forgets the pointer and later list changes do not restore it.
  {
    RootView root;
    root.set_size({520, 120});
    auto* strip = root.add_child(std::make_unique<TabStrip>());
    strip->set_bounds({10, 10, 460, 30});
    std::vector<Item> items = {{"a", "Tab A"}, {"b", "Tab B"},
                               {"c", "Tab C"}, {"d", "Tab D"}};
    strip->set_on_close([&](int index) {
      if (index < 0 || index >= static_cast<int>(items.size())) return;
      items.erase(items.begin() + index);
      strip->set_tabs(items);
    });
    strip->set_tabs(items, 0);
    const Rect cr = strip->close_rect(1);
    const Point local{cr.x + cr.w * 0.5f, cr.y + cr.h * 0.5f};
    const Point p{10.0f + local.x, 10.0f + local.y};
    root.dispatch_mouse(mouse(MouseKind::Down, p.x, p.y, MouseButton::Left));
    root.dispatch_mouse(mouse(MouseKind::Up, p.x, p.y, MouseButton::Left));
    CHECK(strip->item_count() == 3);
    CHECK(strip->title(1) == "Tab C");
    CHECK(has_hot_close_at(strip, local));

    root.dispatch_mouse(mouse(MouseKind::Move, p.x, p.y));
    CHECK(has_hot_close_at(strip, local));
    root.dispatch_mouse({MouseKind::Leave, {}, MouseButton::None, 0});
    CHECK(!has_hot_close_at(strip, local));
    strip->set_tabs({{"x", "Tab X"}, {"a", "Tab A"}, {"c", "Tab C"}}, 0);
    CHECK(!has_hot_close_at(strip, local));
  }

  // The Up position is remembered too: a press that follows its tab and
  // closes it at its new position leaves the hover at that release point.
  {
    RootView root;
    root.set_size({520, 120});
    auto* strip = root.add_child(std::make_unique<TabStrip>());
    strip->set_bounds({10, 10, 460, 30});
    std::vector<Item> items = {{"a", "Tab A"}, {"b", "Tab B"},
                               {"c", "Tab C"}};
    int closed = -1;
    strip->set_on_close([&](int index) {
      closed = index;
      if (index < 0 || index >= static_cast<int>(items.size())) return;
      items.erase(items.begin() + index);
      strip->set_tabs(items);
    });
    strip->set_tabs(items, 0);
    const Rect old_close = strip->close_rect(1);
    const Point old_local{old_close.x + old_close.w * 0.5f,
                          old_close.y + old_close.h * 0.5f};
    const Point down{10.0f + old_local.x, 10.0f + old_local.y};
    root.dispatch_mouse(mouse(MouseKind::Down, down.x, down.y,
                              MouseButton::Left));
    items = {{"z", "Tab Z"}, {"a", "Tab A"}, {"c", "Tab C"},
             {"b", "Tab B"}};
    strip->set_tabs(items, 0);
    const Rect moved_close = strip->close_rect(3);
    const Point moved{10.0f + moved_close.x + moved_close.w * 0.5f,
                      10.0f + moved_close.y + moved_close.h * 0.5f};
    root.dispatch_mouse(mouse(MouseKind::Up, moved.x, moved.y,
                              MouseButton::Left));
    CHECK(closed == 3);
    CHECK(strip->item_count() == 3);
    CHECK(strip->title(2) == "Tab C");
    CHECK(!has_hot_close_at(strip, old_local));
  }

  // Inserting in front keeps the highlight under the pointer rather than
  // moving it with the old tab.
  {
    RootView root;
    root.set_size({420, 100});
    auto* strip = root.add_child(std::make_unique<TabStrip>());
    strip->set_bounds({10, 10, 340, 30});
    strip->set_tabs({{"a", "Tab A"}, {"b", "Tab B"}, {"c", "Tab C"}}, 0);
    const Rect tr = strip->tab_rect(1);
    const Point local{tr.x + tr.w * 0.5f, tr.y + tr.h * 0.5f};
    const Point root_pt{10.0f + local.x, 10.0f + local.y};
    root.dispatch_mouse(mouse(MouseKind::Move, root_pt.x, root_pt.y));
    CHECK(fill_at(strip, local) == hover_fill);
    strip->set_tabs({{"z", "Tab Z"}, {"a", "Tab A"}, {"b", "Tab B"},
                     {"c", "Tab C"}},
                    0);
    CHECK(fill_at(strip, local) == hover_fill);
    const Rect old_b = strip->tab_rect(2);
    const Point old_b_center{old_b.x + old_b.w * 0.5f,
                             old_b.y + old_b.h * 0.5f};
    CHECK(fill_at(strip, old_b_center) == plain_fill);
    root.dispatch_mouse({MouseKind::Leave, {}, MouseButton::None, 0});
    CHECK(fill_at(strip, local) == plain_fill);
    strip->set_tabs({{"z", "Tab Z"}, {"a", "Tab A"}, {"b", "Tab B"}}, 0);
    CHECK(fill_at(strip, local) == plain_fill);
  }

  // Adding a mark before the hovered tab shifts it under the pointer.
  {
    RootView root;
    root.set_size({420, 100});
    auto* strip = root.add_child(std::make_unique<TabStrip>());
    strip->set_bounds({10, 10, 340, 30});
    strip->set_on_close([](int) {});
    strip->set_tabs({{"a", "Tab A"}, {"b", "Tab B"}, {"c", "Tab C"}}, 0);
    const Rect cr = strip->close_rect(1);
    const Point local{cr.x + cr.w * 0.5f, cr.y + cr.h * 0.5f};
    const Point root_pt{10.0f + local.x, 10.0f + local.y};
    root.dispatch_mouse(mouse(MouseKind::Move, root_pt.x, root_pt.y));
    CHECK(has_hot_close_at(strip, local));
    CHECK(fill_at(strip, local) == plain_fill);
    std::vector<TabStripMarkCall> calls;
    strip->set_mark("a", make_tab_strip_mark_draw(1, &calls), "m");
    CHECK(fill_at(strip, local) == hover_fill);
    CHECK(!has_hot_close_at(strip, local));
    const Rect new_cr = strip->close_rect(1);
    const Point new_close{new_cr.x + new_cr.w * 0.5f,
                          new_cr.y + new_cr.h * 0.5f};
    CHECK(!has_hot_close_at(strip, new_close));
  }

  // Scrolling moves a different tab under the pointer.
  {
    RootView root;
    root.set_size({420, 100});
    auto* strip = root.add_child(std::make_unique<TabStrip>());
    strip->set_bounds({10, 10, 160, 30});
    strip->set_tabs({{"a", "Long document one"},
                     {"b", "Long document two"},
                     {"c", "Long document three"}},
                    0);
    CHECK(strip->max_scroll_offset() > 80.0f);
    const Point local{102.0f, 15.0f};
    const Point root_pt{10.0f + local.x, 10.0f + local.y};
    root.dispatch_mouse(mouse(MouseKind::Move, root_pt.x, root_pt.y));
    CHECK(fill_at(strip, local) == hover_fill);
    root.dispatch_mouse(
        {MouseKind::Wheel, root_pt, MouseButton::None, -1.5f});
    CHECK(strip->scroll_offset() > 60.0f);
    CHECK(fill_at(strip, local) == hover_fill);
  }

  // Resizing reflows the tabs; the tab under the pointer changes.
  {
    RootView root;
    root.set_size({600, 100});
    auto* strip = root.add_child(std::make_unique<TabStrip>());
    strip->set_bounds({10, 10, 500, 30});
    strip->set_tabs({{"a", "Tab A"}, {"b", "Tab B"}, {"c", "Tab C"}}, 0);
    const Point local{160.0f, 15.0f};
    const Point root_pt{10.0f + local.x, 10.0f + local.y};
    root.dispatch_mouse(mouse(MouseKind::Move, root_pt.x, root_pt.y));
    CHECK(fill_at(strip, local) == hover_fill);
    strip->set_bounds({10, 10, 200, 30});
    CHECK(strip->max_scroll_offset() > 0.0f);
    CHECK(strip->scroll_offset() == 0.0f);
    CHECK(fill_at(strip, local) == hover_fill);
  }
}

void test_tab_strip_title_rename_in_place() {
  Theme::Scope theme(classic_modern_theme());
  const float old_scale = ui_scale();
  set_ui_scale(1.0f);

  RootView root;
  root.set_size({520, 120});
  auto* strip = root.add_child(std::make_unique<TabStrip>());
  strip->set_bounds({10, 10, 460, 30});
  strip->set_on_close([](int) {});
  strip->set_items({"notes", "other", "third"}, 0);
  const auto node_id = [&](a11y::Role role, std::string_view name) {
    const a11y::Node snap = a11y::snapshot(root);
    const a11y::Node* node = find_a11y_node(snap, role, name);
    return node ? node->id : uint64_t{0};
  };
  const uint64_t notes_id = node_id(a11y::Role::Tab, "notes");
  const uint64_t other_id = node_id(a11y::Role::Tab, "other");
  const uint64_t third_id = node_id(a11y::Role::Tab, "third");
  const uint64_t close_notes_id =
      node_id(a11y::Role::Button, "Close notes");
  const uint64_t close_other_id =
      node_id(a11y::Role::Button, "Close other");
  CHECK(notes_id != 0 && other_id != 0 && third_id != 0);
  CHECK(close_notes_id != 0 && close_other_id != 0);

  std::vector<TabStripMarkCall> calls;
  strip->set_mark(0, make_tab_strip_mark_draw(1, &calls), "dirty");
  strip->set_mark(1, make_tab_strip_mark_draw(2, &calls), "busy");

  TabStripTestSink sink;
  a11y::set_change_sink(&sink);
  const auto pump = [] {
    detail::pump_loop_for_test(std::chrono::steady_clock::now());
  };
  const auto has_event = [&](uint64_t id, a11y::Change bit) {
    for (const auto& batch : sink.batches)
      for (const a11y::ChangeEvent& event : batch)
        if (event.node_id == id && a11y::has_change(event.changes, bit))
          return true;
    return false;
  };
  root.set_focus(strip);
  pump();
  sink.batches.clear();

  // A selected focused tab renamed in place keeps its element, clears its
  // mark and reports a name change instead of a selection or focus change.
  strip->set_items({"notes *", "other", "third"});
  pump();
  CHECK(node_id(a11y::Role::Tab, "notes *") == notes_id);
  CHECK(node_id(a11y::Role::Tab, "notes *, dirty") == 0);
  CHECK(node_id(a11y::Role::Button, "Close notes *") == close_notes_id);
  CHECK(node_id(a11y::Role::Tab, "other, busy") == other_id);
  CHECK(node_id(a11y::Role::Tab, "third") == third_id);
  CHECK(has_event(notes_id, a11y::Change::Name));
  CHECK(has_event(close_notes_id, a11y::Change::Name));
  CHECK(!has_event(notes_id, a11y::Change::Selected));
  CHECK(!has_event(strip->a11y_id(), a11y::Change::Selection));
  CHECK(has_event(strip->a11y_id(), a11y::Change::Structure));
  const a11y::Node focused_snap = a11y::snapshot(root);
  const a11y::Node* notes =
      find_a11y_node(focused_snap, a11y::Role::Tab, "notes *");
  CHECK(notes && notes->id == notes_id && notes->selected && notes->focused);
  CHECK(root.focused() == strip);
  calls.clear();
  {
    TabStripMarkCanvas canvas;
    strip->paint_tree(canvas);
  }
  CHECK(find_mark_call(calls, 1) == nullptr);
  CHECK(find_mark_call(calls, 2) != nullptr);
  sink.batches.clear();

  // Several in-place renames in one call each keep their identity and clear
  // their mark; a title-matched tab keeps its mark.
  strip->set_mark(0, make_tab_strip_mark_draw(3, &calls), "dirty2");
  strip->set_mark(2, make_tab_strip_mark_draw(4, &calls), "third-mark");
  pump();
  sink.batches.clear();
  strip->set_items({"final", "other *", "third"});
  pump();
  CHECK(node_id(a11y::Role::Tab, "final") == notes_id);
  CHECK(node_id(a11y::Role::Tab, "other *") == other_id);
  CHECK(node_id(a11y::Role::Tab, "third, third-mark") == third_id);
  CHECK(node_id(a11y::Role::Button, "Close final") == close_notes_id);
  CHECK(node_id(a11y::Role::Button, "Close other *") == close_other_id);
  CHECK(has_event(notes_id, a11y::Change::Name));
  CHECK(has_event(other_id, a11y::Change::Name));
  CHECK(has_event(close_notes_id, a11y::Change::Name));
  CHECK(has_event(close_other_id, a11y::Change::Name));
  CHECK(!has_event(strip->a11y_id(), a11y::Change::Selection));
  calls.clear();
  {
    TabStripMarkCanvas canvas;
    strip->paint_tree(canvas);
  }
  CHECK(find_mark_call(calls, 3) == nullptr);
  CHECK(find_mark_call(calls, 4) != nullptr);

  // An item with an id never takes part in positional matching.
  strip->set_tabs({{"new-id", "final *"}, {"", "other *"}, {"", "third"}},
                  0);
  CHECK(strip->item_id(0) == "new-id");
  CHECK(strip->item_id(1).empty());
  CHECK(node_id(a11y::Role::Tab, "final *") != 0);
  CHECK(node_id(a11y::Role::Tab, "final *") != notes_id);
  CHECK(node_id(a11y::Role::Tab, "other *") == other_id);
  CHECK(node_id(a11y::Role::Tab, "third, third-mark") == third_id);

  // An old tab that had an app id also does not take part in positional
  // matching when a titles-only call changes its title.
  strip->set_tabs({{"keep-a", "Alpha"}, {"keep-b", "Beta"}}, 0);
  const uint64_t alpha_id = node_id(a11y::Role::Tab, "Alpha");
  const uint64_t beta_id = node_id(a11y::Role::Tab, "Beta");
  strip->set_mark("keep-a", make_tab_strip_mark_draw(5, &calls), "a-mark");
  strip->set_items({"Alpha *", "Beta"});
  CHECK(strip->item_id(0).empty());
  CHECK(strip->item_id(1).empty());
  CHECK(node_id(a11y::Role::Tab, "Beta") == beta_id);
  CHECK(node_id(a11y::Role::Tab, "Alpha *") != 0);
  CHECK(node_id(a11y::Role::Tab, "Alpha *") != alpha_id);
  CHECK(node_id(a11y::Role::Tab, "Alpha *, a-mark") == 0);
  calls.clear();
  {
    TabStripMarkCanvas canvas;
    strip->paint_tree(canvas);
  }
  CHECK(find_mark_call(calls, 5) == nullptr);

  a11y::set_change_sink(nullptr);
  set_ui_scale(old_scale);
}

int main() {
#ifdef _WIN32
  // No WER dialog on crash: let the process die so CI/ssh runs see it.
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#endif
  // Fire-and-forget, no-op-safe without a window or daemon. On desktop
  // checkouts this also lands one visible notification as a live check.
  kumiko::notify("Kumiko Kit", "widgets_test notify smoke");
  CHECK(true);  // notify smoke: survived the call
  RUN(test_view_tree);
  RUN(test_focus_traversal);
  RUN(test_focus_click_rules);
  RUN(test_button_mouse);
  RUN(test_button_keyboard);
  RUN(test_button_preferred_size);
  RUN(test_icon_button);
  RUN(test_toolbar_button_paint_and_label);
  RUN(test_toolbar_button_fractional_scale_paint);
  RUN(test_toolbar_button_theme_and_states);
  RUN(test_toolbar_button_mouse_focus_keyboard);
  RUN(test_toolbar_button_space_arming);
  RUN(test_toolbar_button_narrow_layout);
  RUN(test_toolbar_button_preferred_size);
  RUN(test_toolbar_button_disabled_image);
  RUN(test_toolbar_button_lifetimes);
  RUN(test_toolbar_button_checkable_a11y);
  RUN(test_tab_strip_mouse_callbacks);
  RUN(test_tab_strip_set_items_and_lifetimes);
  RUN(test_tab_strip_overflow_scroll);
  RUN(test_tab_strip_keyboard_and_focus);
  RUN(test_tab_strip_a11y);
  RUN(test_tab_strip_title_bold_and_no_close);
  RUN(test_tab_strip_set_items_selection_and_notifications);
  RUN(test_tab_strip_visibility_and_empty_focus);
  RUN(test_tab_strip_theme_and_scale);
  RUN(test_tab_strip_marks);
  RUN(test_tab_strip_mark_visibility);
  RUN(test_tab_strip_mark_a11y);
  RUN(test_tab_strip_ids_and_marks);
  RUN(test_tab_strip_title_matching_and_marks);
  RUN(test_tab_strip_state_follows_ids);
  RUN(test_tab_strip_hover_pointer);
  RUN(test_tab_strip_title_rename_in_place);
  RUN(test_textfield_editing);
  RUN(test_private_use_chars_type_in_text_widgets);
  RUN(test_textfield_selection_clipboard);
  RUN(test_textfield_password_masking);
  RUN(test_textfield_mouse_selection);
  RUN(test_text_edit_model);
  RUN(test_text_area_editing_and_history);
  RUN(test_text_area_replace_and_set_caret);
  RUN(test_text_field_replace_set_caret_and_set_text_caret);
  RUN(test_text_area_utf8_and_navigation);
  RUN(test_click_counter);
  RUN(test_root_click_count_reset);
  RUN(test_other_widgets_ignore_click_count);
  RUN(test_text_area_mouse_selection_and_scroll);
  RUN(test_text_area_highlights_draw);
  RUN(test_text_area_highlights_shape_and_style);
  RUN(test_text_area_highlights_clear_on_text_changes);
  RUN(test_text_highlights_unused_draw_unchanged);
  RUN(test_text_area_highlights_composition_and_disabled);
  RUN(test_text_area_highlights_visible_cost);
  RUN(test_text_area_highlight_work_cost);
  RUN(test_text_area_click_counts);
  RUN(test_text_area_click_reset_is_per_view);
  RUN(test_text_area_click_widgets_and_popup);
  RUN(test_text_area_growth_wrap_ime_and_cost);
  RUN(test_text_area_base_style);
  RUN(test_text_layout_move_copy);
  RUN(test_text_edit_efficiency_and_word_range);
  RUN(test_text_edit_grapheme_boundaries_match_layout);
  RUN(test_text_edit_grapheme_word_cost);
  RUN(test_text_edit_midcluster_backspace);
  RUN(test_text_area_wrap_caret_side);
  RUN(test_text_area_wheel_relayout_and_growth);
  RUN(test_text_area_composition_layout);
  RUN(test_text_area_callback_lifetimes);
  RUN(test_text_area_paint_culling);
  RUN(test_text_area_random_matches_fresh);
  RUN(test_view_removal_clears_focus);
  RUN(test_theme_override);
  RUN(test_a11y_snapshot);
  RUN(test_a11y_actions);
  RUN(test_a11y_dialogs);
  RUN(test_a11y_password_and_names);
  RUN(test_a11y_change_notifications);
  RUN(test_ime_composition);
  RUN(test_loop_core_one_shot_ordering);
  RUN(test_loop_core_cancel);
  RUN(test_loop_core_self_cancelling_repeat);
  RUN(test_loop_core_posts_fifo_and_threads);
  RUN(test_loop_core_hooks);
  RUN(test_loop_core_post_wake_exception);
  RUN(test_loop_core_nested_one_shot);
  RUN(test_loop_core_nested_repeating);
  RUN(test_loop_core_repeating_second_timer);
  RUN(test_loop_core_repeating_cancel_and_throw);
  RUN(test_loop_core_running_timer_rearm);
  RUN(test_loop_core_nested_batch);
  RUN(test_loop_core_nested_cancel);
  RUN(test_loop_core_timer_add_and_throw);
  RUN(test_caret_blink);
#ifdef _WIN32
  RUN(test_embed_surface_win32);
  RUN(test_win32_hmenu_builder);
  RUN(test_win32_embed_view);
#endif
  RUN(test_scroll_view);
  RUN(test_scroll_view_bubbling);
  RUN(test_scroll_view_not_scrollable_bubbles);
  RUN(test_list_view_virtualization);
  RUN(test_list_a11y);
  RUN(test_list_view_append_is_incremental);
  RUN(test_list_view_insert_keeps_prefix);
  RUN(test_list_view_factory_change_remeasures);
  RUN(test_list_view_inconsistent_increment_reloads);
  RUN(test_list_view_incremental_matches_reload);
  RUN(test_list_view_recycling);
  RUN(test_list_view_reload);
  RUN(test_list_view_row_lookup);
  RUN(test_list_view_rows_changed);
  RUN(test_list_view_rows_removed);
  RUN(test_list_view_invalid_row_updates_reload);
  RUN(test_list_view_scripted_matches_reload);
  RUN(test_list_view_scroll_anchoring);
  RUN(test_list_view_rows_changed_from_row_handler);
  RUN(test_list_view_lazy_heights_counters);
  RUN(test_list_view_lazy_random_against_reference);
  RUN(test_list_view_lazy_wheel_walk);
  RUN(test_list_view_lazy_thumb_ends);
  RUN(test_list_view_lazy_scroll_to_row);
  RUN(test_list_view_lazy_wheel_walk_both_ways);
  RUN(test_list_view_lazy_tall_anchor_fraction);
  RUN(test_list_view_growing_row_stays);
  RUN(test_list_view_growing_row_context);
  RUN(test_list_view_growing_row_bottom);
  RUN(test_list_view_growing_row_estimates);
  RUN(test_list_view_growing_row_viewport_width);
  RUN(test_list_view_shrinking_row_matches_eager);
  RUN(test_list_view_lazy_offset_writes);
  RUN(test_list_view_lazy_scroll_callback_budget);
  RUN(test_scroll_view_content_width_settles);
  RUN(test_listview_viewport_height_changes);
  RUN(test_list_view_combined_viewport_resize);
  RUN(test_list_view_viewport_crosses_fit);
  RUN(test_list_view_height_query_keeps_scroll_and_anchor);
  RUN(test_text_layout_wrap);
  RUN(test_text_layout_word_wrap);
  RUN(test_text_layout_styles);
  RUN(test_font_italic_styles);
  RUN(test_text_layout_caret);
  RUN(test_text_layout_line_breaks);
  RUN(test_text_layout_byte_glyph_conversion);
  RUN(test_text_layout_emoji_clusters);
  RUN(test_text_view_selection);
  RUN(test_text_view_links);
  RUN(test_text_view_click_callback);
  RUN(test_text_view_empty_line_clicks);
  RUN(test_text_view_set_selection);
  RUN(test_text_view_highlights_draw);
  RUN(test_text_view_highlights_shape_and_style);
  RUN(test_text_view_highlights_visible_cost);
  RUN(test_text_view_highlight_work_cost);
  RUN(test_highlight_measure_work_one_line);
  RUN(test_text_view_preferred_height);
  RUN(test_code_view);
  RUN(test_theme_scope);
  RUN(test_text_highlight_theme_contrast);
  RUN(test_code_view_widget_colors);
  RUN(test_scroll_view_scrollbar_colors);
  RUN(test_list_view_background);
  RUN(test_label);
  RUN(test_damage_accumulate);
  RUN(test_damage_paint_clips);
  RUN(test_menu_bar_open_dismiss);
  RUN(test_menu_dispatch_and_escape);
  RUN(test_menu_submenu_cascade);
  RUN(test_context_menu_layer);
  RUN(test_menu_a11y);
  RUN(test_menu_keyboard_navigation);
  RUN(test_menu_keyboard_submenus);
  RUN(test_menu_space_preserves_text);
  RUN(test_menu_keyboard_handler_lifetime);
  RUN(test_menu_bar_handler_lifetime);
  RUN(test_menu_bar_keyboard);
  RUN(test_menu_keyboard_highlight_paint);
  RUN(test_menu_a11y_focus_notifications);
  RUN(test_split_view);
  RUN(test_split_cursor);
  RUN(test_split_view_vertical);
  RUN(test_split_view_small_geometry);
  RUN(test_split_view_small_ratio);
  RUN(test_split_view_small_nested);
  RUN(test_split_view_small_paint_mouse);
  RUN(test_split_view_fixed_layout);
  RUN(test_split_view_fixed_drag);
  RUN(test_split_view_drag_rules);
  RUN(test_split_view_drag_callback_lifetimes);
  RUN(test_split_view_drag_tolerance);
  RUN(test_split_view_drag_mid_set);
  RUN(test_split_view_drag_random);
  RUN(test_split_view_paint);
  RUN(test_fractional_repaint_all_edges);
  RUN(test_fractional_textarea_blur_repaint);
  RUN(test_fractional_clip_edges);
  RUN(test_full_repaint_baseline);
  RUN(test_damage_maps_view_rounding);
  RUN(test_damage_scale_is_per_paint);
  RUN(test_image_decode);
  RUN(test_image_from_rgba);
  RUN(test_native_folder_icon_loader);
  RUN(test_xsettings_icon_theme_parser);
  RUN(test_xsettings_double_click_parser);
  RUN(test_image_view);
  RUN(test_dialog_modal);
  RUN(test_confirm_dialog);
  RUN(test_space_focus_change_dialogs_and_button);
  RUN(test_space_focus_change_press_lifetime);
  RUN(test_space_focus_change_ime_state);
  RUN(test_space_focus_change_lifetimes);
  RUN(test_widget_close_requests);
  RUN(test_widget_session_end);
  RUN(test_tree_row_style);
  RUN(test_native_tree_icon_provider);
  RUN(test_checkbox_radio_switch);
  RUN(test_combobox_popup);
  RUN(test_combobox_arrow_width);
  RUN(test_tabs);
  RUN(test_compact_metric_overrides);
  RUN(test_progress_slider_groupbox);
  RUN(test_root_input_block);
  RUN(test_text_layout_malformed_utf8);
  RUN(test_text_layout_wraps_before_newline);
  RUN(test_text_field_removed_while_focused);
  RUN(test_text_field_text_replaced);
  RUN(test_hidden_subtree_releases_state);
  RUN(test_handlers_may_remove_views);
  RUN(test_input_block_cancels_press);
  RUN(test_reshown_views_start_released);
  RUN(test_focus_callbacks_may_remove_views);
  RUN(test_wheel_handler_may_remove_view);
  RUN(test_native_confirm_result_order);
  RUN(test_damage_move_and_offscreen);
  RUN(test_confirm_result_order);
  RUN(test_overlay_state_outlives_views);
  RUN(test_popup_owner_lifetime);
  RUN(test_containers_replace_contents);
  RUN(test_slider_steps_from_minimum);
  RUN(test_loop_core_zero_period_repeat);

  if (g_failures) {
    printf("%d check(s) FAILED\n", g_failures);
    return 1;
  }
  printf("widgets_test: all checks passed\n");
  return 0;
}
