// Headless tests for the M2 view tree and widgets: hierarchy, hit-testing,
// focus traversal, Button activation, TextField editing/selection/clipboard.
// No window is created; RootView is driven with synthetic events.
// TextField::index_at depends on real font metrics, so mouse-position tests
// stick to coordinates guaranteed to map to the text extremes.

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <new>
#include <optional>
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

#ifdef _WIN32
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
  std::vector<Rect> rounded_bounds;
  int images = 0;
  Rect last_image_dest;
  void fill_rect(const Rect&, Color) override {}
  void stroke_rect(const Rect&, Color, float) override {}
  void fill_rounded_rect(const Rect& r, float, Color) override {
    ++rounded_rects;
    rounded_bounds.push_back(r);
  }
  void stroke_line(Point a, Point b, Color, float) override {
    ++strokes;
    if (a.x == b.x) ++vertical_strokes;
  }
  std::vector<std::string> texts;
  void draw_text(std::string_view s, Point, const FontSpec&, Color) override {
    texts.emplace_back(s);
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

MouseEvent mouse(MouseKind kind, float x, float y,
                 MouseButton btn = MouseButton::None) {
  return {kind, {x, y}, btn, 0};
}

KeyEvent key_down(uint32_t vk, bool ctrl = false, bool shift = false,
                  bool accel = false) {
  return {KeyKind::Down, 0, vk, ctrl, false, shift, accel};
}

KeyEvent char_key(char32_t ch) { return {KeyKind::Char, ch, 0, false, false, false}; }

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

  // Inserting at row 400 re-measures only rows 400..N, never 0..399.
  lv->reset_height_evals();
  model.count = 510;
  lv->rows_inserted(400, 10);
  CHECK(lv->measured_rows() == 510);
  CHECK(lv->height_evals() == 110);  // rows 400..509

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

// Row heights that depend on index AND width, mirroring wrapped chat text.
// The incremental paths must agree with a full reload row for row: a
// divergence here is silent visual corruption (rows shifting under the
// cursor), which the call-count tests above cannot detect.
class WrappedProbe final : public ListView::Model {
 public:
  size_t count = 0;

  size_t row_count() const override { return count; }
  float row_height(size_t i, float width) const override {
    // Width-sensitive and index-sensitive, like wrapped message text.
    // Parenthesised min/max: windows.h defines them as macros.
    const float chars = static_cast<float>((i * 37) % 200 + 1);
    const float per_line = (std::max)(1.0f, width / 7.0f);
    const float lines = std::ceil(chars / per_line);
    return 14.0f * (std::max)(1.0f, lines) + 6.0f;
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
  model.count = 120;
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
  model.count = 150;
  lv->rows_appended(30);
  const auto incremental = snapshot();
  lv->reload();
  const auto full = snapshot();
  CHECK(incremental.size() == full.size());
  for (size_t i = 0; i < full.size(); ++i) {
    CHECK(std::abs(incremental[i] - full[i]) < 0.01f);
  }

  // Same for a mid-list splice: insert 5 rows at 40 and renumber.
  model.count = 155;
  lv->rows_inserted(40, 5);
  const auto spliced = snapshot();
  lv->reload();
  const auto spliced_full = snapshot();
  CHECK(spliced.size() == spliced_full.size());
  for (size_t i = 0; i < spliced_full.size(); ++i) {
    CHECK(std::abs(spliced[i] - spliced_full[i]) < 0.01f);
  }

  // A width change must invalidate the whole cache, not just the tail.
  model.count = 160;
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

// --- M8.3: text layout engine ---------------------------------------------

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
  field->set_text("a\xE2\x82\xAC");  // byte 2 is inside the euro sign
  CHECK(field->caret() == 1);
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
  RUN(test_text_layout_wrap);
  RUN(test_text_layout_word_wrap);
  RUN(test_text_layout_styles);
  RUN(test_text_layout_caret);
  RUN(test_text_layout_emoji_clusters);
  RUN(test_text_view_selection);
  RUN(test_text_view_links);
  RUN(test_text_view_preferred_height);
  RUN(test_code_view);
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
