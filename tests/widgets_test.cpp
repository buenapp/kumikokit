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
#include "kumikokit/ui/tooltip.h"
#include "kumikokit/ui/tree_row.h"
#include "kumikokit/ui/widget.h"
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
  std::vector<Color> fill_colors;
  std::vector<Color> rounded_colors;
  std::vector<Color> line_colors;
  std::vector<Color> text_colors;
  std::vector<std::pair<Color, Color>> gradient_colors;
  int images = 0;
  Rect last_image_dest;
  void fill_rect(const Rect&, Color c) override {
    ++fills;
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
  void draw_text(std::string_view s, Point origin, const FontSpec&,
                 Color c) override {
    texts.emplace_back(s);
    text_positions.push_back(origin);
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
                 MouseButton btn = MouseButton::None) {
  return {kind, {x, y}, btn, 0};
}

KeyEvent key_down(uint32_t vk, bool ctrl = false, bool shift = false,
                  bool accel = false) {
  return {KeyKind::Down, 0, vk, ctrl, false, shift, accel};
}

KeyEvent char_key(char32_t ch) { return {KeyKind::Char, ch, 0, false, false, false}; }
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
  root.dispatch_mouse(mouse(MouseKind::Down, beta_x, y, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, beta_x, y, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Down, beta_x, y, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, beta_x, y, MouseButton::Left));
  CHECK(area->selection().begin == 6 && area->selection().end == 10);
  const std::string text = area->text();
  CHECK(text.substr(area->selection().begin,
                    area->selection().end - area->selection().begin) ==
        "beta");

  const float line2_y = 6.0f + lh * 1.5f;
  root.dispatch_mouse(mouse(MouseKind::Down, 30.0f, line2_y, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 30.0f, line2_y, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Down, 30.0f, line2_y, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 30.0f, line2_y, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Down, 30.0f, line2_y, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 30.0f, line2_y, MouseButton::Left));
  CHECK(area->selection().begin == 17 &&
        area->selection().end == text.size());

  root.dispatch_mouse(mouse(MouseKind::Down, 10.0f, y, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Up, 10.0f, y, MouseButton::Left));
  root.dispatch_mouse(mouse(MouseKind::Down, 10.0f, y, MouseButton::Left));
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
    f.root.dispatch_mouse(mouse(MouseKind::Down, 40, 15, MouseButton::Left));
    f.root.dispatch_mouse(mouse(MouseKind::Up, 40, 15, MouseButton::Left));
    f.root.dispatch_mouse(mouse(MouseKind::Down, 40, 15, MouseButton::Left));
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
      };
      Anchor anchor;
      if (rig.lv->row_count() > 0) {
        anchor.valid = true;
        anchor.at_bottom =
            stick && rig.sv->scroll_offset() >= rig.sv->max_scroll() - 0.01f;
        anchor.row = rig.lv->first_visible_row();
        anchor.screen = rig.lv->row_offset(anchor.row) - rig.sv->scroll_offset();
        anchor.height = rig.model.actual_height(anchor.row, rig.lv->size().w);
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
              std::fabs(new_height - anchor.height) > 0.01f) {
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
    const float old_h = rig.model.row_height(0, rig.lv->size().w);
    const float old_screen = rig.lv->row_offset(0) - rig.sv->scroll_offset();
    rig.model.real[0] = 150.0f;
    rig.lv->rows_changed(0, 1);
    rig.sv->layout();
    const float new_h = rig.model.row_height(0, rig.lv->size().w);
    CHECK(rig.lv->first_visible_row() == 0);
    const float screen = rig.lv->row_offset(0) - rig.sv->scroll_offset();
    CHECK(std::fabs(screen - old_screen * (new_h / old_h)) < 0.5f);
  }
  {
    HeightRig rig(heights, 20.0f, 0.0f, 400.0f, true);
    rig.sv->set_scroll_offset(250.0f);
    rig.sv->layout();
    const float old_h = rig.model.row_height(0, rig.lv->size().w);
    const float old_screen = rig.lv->row_offset(0) - rig.sv->scroll_offset();
    rig.model.real[0] = 150.0f;
    rig.lv->reload();
    rig.sv->layout();
    const float new_h = rig.model.row_height(0, rig.lv->size().w);
    CHECK(rig.lv->first_visible_row() == 0);
    const float screen = rig.lv->row_offset(0) - rig.sv->scroll_offset();
    CHECK(std::fabs(screen - old_screen * (new_h / old_h)) < 0.5f);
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
  RUN(test_icon_button);
  RUN(test_textfield_editing);
  RUN(test_textfield_selection_clipboard);
  RUN(test_textfield_password_masking);
  RUN(test_textfield_mouse_selection);
  RUN(test_text_edit_model);
  RUN(test_text_area_editing_and_history);
  RUN(test_text_area_replace_and_set_caret);
  RUN(test_text_field_replace_set_caret_and_set_text_caret);
  RUN(test_text_area_utf8_and_navigation);
  RUN(test_text_area_mouse_selection_and_scroll);
  RUN(test_text_area_growth_wrap_ime_and_cost);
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
  RUN(test_ime_composition);
  RUN(test_loop_core_one_shot_ordering);
  RUN(test_loop_core_cancel);
  RUN(test_loop_core_self_cancelling_repeat);
  RUN(test_loop_core_posts_fifo_and_threads);
  RUN(test_loop_core_hooks);
  RUN(test_loop_core_post_wake_exception);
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
  RUN(test_text_layout_emoji_clusters);
  RUN(test_text_view_selection);
  RUN(test_text_view_links);
  RUN(test_text_view_preferred_height);
  RUN(test_code_view);
  RUN(test_theme_scope);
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
  RUN(test_split_view);
  RUN(test_split_cursor);
  RUN(test_split_view_vertical);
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
  RUN(test_image_view);
  RUN(test_dialog_modal);
  RUN(test_confirm_dialog);
  RUN(test_tree_row_style);
  RUN(test_native_tree_icon_provider);
  RUN(test_checkbox_radio_switch);
  RUN(test_combobox_popup);
  RUN(test_combobox_arrow_width);
  RUN(test_tabs);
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
