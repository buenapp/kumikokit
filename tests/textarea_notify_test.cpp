// Regression checks for TextArea callback timing and delivery:
// on_changed matches master, layout notifications defer through the event
// loop, and key hook / on_submit edits notify when the edit completes.

#include <chrono>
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

KeyEvent key_down(uint32_t vk, bool ctrl = false, bool shift = false,
                  bool accel = false) {
  return {KeyKind::Down, 0, vk, ctrl, false, shift, accel};
}

KeyEvent char_key(char ch) {
  return {KeyKind::Char, static_cast<char32_t>(ch), 0, false, false, false,
          false};
}

class EmptyCanvas final : public Canvas {
 public:
  void fill_rect(const Rect&, Color) override {}
  void stroke_rect(const Rect&, Color, float) override {}
  void fill_rounded_rect(const Rect&, float, Color) override {}
  void stroke_line(Point, Point, Color, float) override {}
  void draw_text(std::string_view, Point, const FontSpec&, Color) override {}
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

size_t pump() {
  return detail::pump_loop_for_test(std::chrono::steady_clock::now());
}

std::string words(int count) {
  static const char* kWords[] = {"alpha", "beta",  "gamma", "delta",
                                 "epsilon", "zeta", "eta", "theta"};
  std::string text;
  for (int i = 0; i < count; ++i) {
    if (i > 0) text += ' ';
    text += kWords[i % 8];
  }
  return text;
}

class FakeClipboard final : public Clipboard {
 public:
  std::string data;
  void set_text(std::string_view text) override { data = std::string(text); }
  std::string get_text() override { return data; }
  bool has_text() override { return !data.empty(); }
};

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

// Row 1 of the review table: replace with the same text fires on_changed.
void test_replace_same_text_on_changed() {
  Fixture f;
  f.area->set_text("alpha");
  int calls = 0;
  std::string seen;
  f.area->set_on_changed([&](const std::string& text) {
    ++calls;
    seen = text;
  });
  check(f.area->replace({0, 5}, "alpha"),
        "notify replace same: replace succeeds");
  check(calls == 1, "notify replace same: on_changed once");
  check(seen == "alpha", "notify replace same: new text passed");
}

// Row 2: accessible SetValue with the same text fires on_changed.
void test_set_value_same_text_on_changed() {
  Fixture f;
  f.area->set_text("same");
  int calls = 0;
  f.area->set_on_changed([&](const std::string&) { ++calls; });
  check(a11y::perform(f.root, f.area->a11y_id(), a11y::Action::SetValue,
                      "same", 0),
        "notify set value same: succeeds");
  check(calls == 1, "notify set value same: on_changed once");
}

// Row 3: replace from a key hook fires on_changed before replace returns.
void test_key_hook_replace_on_changed() {
  Fixture f;
  f.area->set_text("start");
  int calls = 0;
  f.area->set_on_changed([&](const std::string&) { ++calls; });
  int after_first = -1;
  int after_second = -1;
  bool ran = false;
  f.area->set_key_hook([&](const KeyEvent& e) {
    if (!ran && e.kind == KeyKind::Char) {
      ran = true;
      check(f.area->replace({0, 0}, "1"),
            "notify key hook replace: first succeeds");
      after_first = calls;
      check(f.area->replace({0, 0}, "2"),
            "notify key hook replace: second succeeds");
      after_second = calls;
      return true;
    }
    return false;
  });
  f.root.dispatch_key(char_key('x'));
  check(after_first == 1, "notify key hook replace: count after first is 1");
  check(after_second == 2, "notify key hook replace: count after second is 2");
  check(calls == 2, "notify key hook replace: count after key is 2");
}

// Row 4: replace from on_submit fires on_changed before on_submit returns.
void test_on_submit_replace_on_changed() {
  Fixture f;
  f.area->set_text("base");
  f.area->set_submit_on_enter(true);
  int calls = 0;
  int right_after = -1;
  f.area->set_on_changed([&](const std::string&) { ++calls; });
  f.area->set_on_submit([&](const std::string&) {
    check(f.area->replace({0, 0}, "X"), "notify submit replace: succeeds");
    right_after = calls;
  });
  f.root.dispatch_key(key_down(kKeyEnter));
  check(right_after == 1,
        "notify submit replace: on_changed seen right after replace");
  check(calls == 1, "notify submit replace: on_changed once");
}

// A submitting Enter keeps the kept vertical navigation column, as on master.
void test_submit_keeps_kept_column() {
  Fixture f;
  f.area->set_text("abcdefgh\nab\nabcdefgh");
  f.area->set_submit_on_enter(true);
  f.area->set_caret(8);
  f.root.dispatch_key(key_down(kKeyDown));
  check(f.area->caret() == 11,
        "notify submit column: Down clamps to the short line end");
  f.root.dispatch_key(key_down(kKeyEnter));
  check(f.area->text() == "abcdefgh\nab\nabcdefgh",
        "notify submit column: Enter submits without a newline");
  check(f.area->caret() == 11,
        "notify submit column: caret stays put across submit");
  f.root.dispatch_key(key_down(kKeyDown));
  check(f.area->caret() == 20,
        "notify submit column: Down keeps the previous column");
}

#if defined(KUMIKOKIT_TEST_TEXTAREA_NOTIFY)
// Row 5: the line layout callback resizing narrower runs again later.
void test_line_layout_callback_resize() {
  Fixture f;
  f.area->set_text(words(40));
  f.area->set_caret(0);
  EmptyCanvas canvas;
  f.root.dispatch_paint(canvas);
  int runs = 0;
  f.area->set_on_line_layout_changed([&] {
    ++runs;
    if (runs == 1) f.area->set_bounds({0, 0, 120.0f, 200.0f});
  });
  f.area->set_bounds({0, 0, 200.0f, 200.0f});
  check(runs == 0, "notify resize callback: deferred during resize");
  pump();
  check(runs == 1, "notify resize callback: first callback after loop");
  pump();
  check(runs == 2,
        "notify resize callback: narrower width callback arrives later");
  pump();
  check(runs == 2, "notify resize callback: no duplicate callback");
}

// Row 6: a resize callback may remove the container of the field.
class StretchContainer final : public View {
 public:
  void layout() override {
    if (!children().empty()) {
      View* child = children()[0].get();
      const Size s = size();
      child->set_bounds({0, 0, s.w, s.h});
    }
    View::layout();
  }
};

void test_resize_callback_removes_container() {
  RootView root;
  root.set_size({400.0f, 300.0f});
  auto* container = static_cast<StretchContainer*>(
      root.add_child(std::make_unique<StretchContainer>()));
  auto* area = container->add_child(std::make_unique<TextArea>());
  area->set_min_lines(1);
  area->set_max_lines(1000);
  area->set_text(words(40));
  container->set_bounds({0, 0, 300.0f, 200.0f});
  int runs = 0;
  area->set_on_line_layout_changed([&] {
    ++runs;
    root.remove_child(container);
  });
  container->set_bounds({0, 0, 120.0f, 200.0f});
  check(runs == 0, "notify delete container: no callback inside layout");
  check(root.children().size() == 1,
        "notify delete container: container alive after resize");
  pump();
  check(runs == 1, "notify delete container: callback ran once");
  check(root.children().empty(),
        "notify delete container: container removed safely");
}

// Point 6: edits from a key hook deliver the new notifications immediately.
void test_key_hook_edit_notifications() {
  Fixture f;
  f.area->set_text("base");
  f.area->set_caret(0);
  int layouts = 0;
  int views = 0;
  int layouts_in_hook = -1;
  int views_in_hook = -1;
  bool ran = false;
  f.area->set_on_line_layout_changed([&] { ++layouts; });
  f.area->set_on_caret_scroll_changed([&] { ++views; });
  f.area->set_key_hook([&](const KeyEvent& e) {
    if (!ran && e.kind == KeyKind::Char) {
      ran = true;
      check(f.area->replace({0, 0}, "hook"),
            "notify key hook edit: replace succeeds");
      layouts_in_hook = layouts;
      views_in_hook = views;
      return true;
    }
    return false;
  });
  f.root.dispatch_key(char_key('x'));
  check(layouts_in_hook == 1 && views_in_hook == 1,
        "notify key hook edit: notifications delivered before hook returns");
  check(layouts == 1 && views == 1,
        "notify key hook edit: no duplicate notifications after key");
}

// Point 6: edits from on_submit deliver the new notifications immediately.
void test_on_submit_edit_notifications() {
  Fixture f;
  f.area->set_text("base");
  f.area->set_submit_on_enter(true);
  int layouts = 0;
  int views = 0;
  int layouts_in_submit = -1;
  int views_in_submit = -1;
  f.area->set_on_line_layout_changed([&] { ++layouts; });
  f.area->set_on_caret_scroll_changed([&] { ++views; });
  f.area->set_on_submit([&](const std::string&) {
    check(f.area->replace({0, 0}, "sub"),
          "notify submit edit: replace succeeds");
    layouts_in_submit = layouts;
    views_in_submit = views;
  });
  f.root.dispatch_key(key_down(kKeyEnter));
  check(layouts_in_submit == 1 && views_in_submit == 1,
        "notify submit edit: notifications delivered before submit returns");
  check(layouts == 1 && views == 1,
        "notify submit edit: no duplicate notifications after key");
}

// Text edits that keep the same length and rows must still report one line
// layout change, so the text revision drives the comparison value.
void test_text_revision_layout_paths() {
  {
    Fixture f;
    f.area->set_text("abcd");
    f.area->set_caret(0);
    f.area->set_caret(1, true);
    int layouts = 0;
    f.area->set_on_line_layout_changed([&] { ++layouts; });
    f.root.dispatch_key(char_key('Z'));
    check(f.area->text() == "Zbcd",
          "revision layout: typing replaced one character");
    check(layouts == 1,
          "revision layout: typing fires once with same length and rows");
  }
  {
    Fixture f;
    f.area->set_text("abcd");
    f.area->set_caret(0);
    f.area->set_caret(1, true);
    f.clip.data = "Q";
    int layouts = 0;
    f.area->set_on_line_layout_changed([&] { ++layouts; });
    f.root.dispatch_key(key_down('V', false, false, true));
    check(f.area->text() == "Qbcd",
          "revision layout: paste replaced one character");
    check(layouts == 1,
          "revision layout: paste fires once with same length and rows");
  }
  {
    Fixture f;
    f.area->set_text("abcd");
    int layouts = 0;
    f.area->set_on_line_layout_changed([&] { ++layouts; });
    f.area->set_text("WXYZ");
    check(f.area->text() == "WXYZ", "revision layout: set_text changed text");
    check(layouts == 1,
          "revision layout: set_text fires once with same length and rows");
  }
  {
    Fixture f;
    f.area->set_text("abcd");
    int layouts = 0;
    f.area->set_on_line_layout_changed([&] { ++layouts; });
    check(f.area->replace({0, 4}, "WXYZ"),
          "revision layout: replace same length succeeds");
    check(f.area->text() == "WXYZ",
          "revision layout: replace changed text");
    check(layouts == 1,
          "revision layout: replace fires once with same length and rows");
  }
  {
    Fixture f;
    f.area->set_text("abcd");
    check(f.area->replace({0, 4}, "WXYZ"),
          "revision layout: undo setup replace succeeds");
    int layouts = 0;
    f.area->set_on_line_layout_changed([&] { ++layouts; });
    f.area->undo();
    check(f.area->text() == "abcd", "revision layout: undo restored text");
    check(layouts == 1,
          "revision layout: undo fires once with same length and rows");
    layouts = 0;
    f.area->redo();
    check(f.area->text() == "WXYZ", "revision layout: redo restored text");
    check(layouts == 1,
          "revision layout: redo fires once with same length and rows");
  }
  {
    Fixture f;
    f.area->set_text("abcd");
    f.area->set_caret(0);
    f.area->set_caret(4, true);
    f.area->ime_composition_begin();
    IMEComposition comp;
    comp.text = "xy";
    comp.caret = 2;
    f.area->ime_composition_update(comp);
    int layouts = 0;
    f.area->set_on_line_layout_changed([&] { ++layouts; });
    f.area->ime_composition_commit("WXYZ");
    check(f.area->text() == "WXYZ",
          "revision layout: composition commit replaced text");
    check(layouts == 1,
          "revision layout: composition commit fires once with same rows");
  }
  {
    Fixture f;
    f.area->set_text("abcd");
    f.area->set_caret(4);
    int layouts = 0;
    f.area->set_on_line_layout_changed([&] { ++layouts; });
    f.root.dispatch_key(key_down(kKeyBackspace));
    check(f.area->text() == "abc", "revision layout: backspace changed text");
    check(layouts == 1, "revision layout: backspace fires once");
  }
  {
    Fixture f;
    f.area->set_text("abcd");
    f.area->set_caret(0);
    int layouts = 0;
    f.area->set_on_line_layout_changed([&] { ++layouts; });
    f.root.dispatch_key(key_down(kKeyDelete));
    check(f.area->text() == "bcd", "revision layout: delete changed text");
    check(layouts == 1, "revision layout: delete fires once");
  }
  {
    Fixture f;
    f.area->set_text("abcd");
    f.area->select_all();
    int layouts = 0;
    f.area->set_on_line_layout_changed([&] { ++layouts; });
    f.root.dispatch_key(key_down('X', false, false, true));
    check(f.area->text().empty(), "revision layout: cut changed text");
    check(layouts == 1, "revision layout: cut fires once");
  }
  {
    Fixture f;
    f.area->set_text("abcd");
    f.area->set_caret(4);
    int layouts = 0;
    f.area->set_on_line_layout_changed([&] { ++layouts; });
    f.root.dispatch_key(key_down(kKeyEnter));
    check(f.area->text() == "abcd\n", "revision layout: Enter added a line");
    check(layouts == 1, "revision layout: Enter fires once");
  }
}

// Point 5: deleting the field from on_changed is safe on every edit path.
struct DeleteOnChanged {
  RootView root;
  TextArea* area = nullptr;
  FakeClipboard clip;

  DeleteOnChanged() {
    root.set_size({400.0f, 300.0f});
    area = root.add_child(std::make_unique<TextArea>());
    area->set_bounds({0, 0, 200.0f, 120.0f});
    area->set_clipboard(&clip);
    root.set_focus(area);
  }

  void arm() {
    TextArea* target = area;
    area->set_on_changed([this, target](const std::string&) {
      root.remove_child(target);
      area = nullptr;
    });
  }

  bool gone() const { return area == nullptr && root.children().empty(); }
};

void test_delete_from_on_changed_paths() {
  {
    DeleteOnChanged f;
    f.arm();
    f.root.dispatch_key(char_key('x'));
    check(f.gone(), "notify delete on_changed: typing");
  }
  {
    DeleteOnChanged f;
    f.area->set_text("abc");
    f.area->set_caret(3);
    f.arm();
    f.root.dispatch_key(key_down(kKeyBackspace));
    check(f.gone(), "notify delete on_changed: backspace");
  }
  {
    DeleteOnChanged f;
    f.area->set_text("abc");
    f.area->set_caret(0);
    f.arm();
    f.root.dispatch_key(key_down(kKeyDelete));
    check(f.gone(), "notify delete on_changed: delete");
  }
  {
    DeleteOnChanged f;
    f.area->set_text("abc");
    f.arm();
    f.root.dispatch_key(key_down(kKeyEnter));
    check(f.gone(), "notify delete on_changed: enter");
  }
  {
    DeleteOnChanged f;
    f.area->set_text("abc");
    f.area->select_all();
    f.arm();
    f.root.dispatch_key(key_down(kKeyBackspace));
    check(f.gone(), "notify delete on_changed: selection backspace");
  }
  {
    DeleteOnChanged f;
    f.area->set_text("abc");
    f.area->select_all();
    f.arm();
    f.root.dispatch_key(key_down('X', false, false, true));
    check(f.gone(), "notify delete on_changed: cut");
  }
  {
    DeleteOnChanged f;
    f.area->set_text("abc");
    f.clip.data = "p";
    f.arm();
    f.root.dispatch_key(key_down('V', false, false, true));
    check(f.gone(), "notify delete on_changed: paste");
  }
  {
    DeleteOnChanged f;
    f.arm();
    check(f.area->replace({0, 0}, "z"),
          "notify delete on_changed: replace succeeds");
    check(f.gone(), "notify delete on_changed: replace");
  }
  {
    DeleteOnChanged f;
    f.area->set_text("abc");
    f.area->set_caret(3);
    f.root.dispatch_key(char_key('d'));
    f.arm();
    f.area->undo();
    check(f.gone(), "notify delete on_changed: undo");
  }
  {
    DeleteOnChanged f;
    f.area->set_text("abc");
    f.area->set_caret(3);
    f.root.dispatch_key(char_key('d'));
    f.area->undo();
    f.arm();
    f.area->redo();
    check(f.gone(), "notify delete on_changed: redo");
  }
  {
    DeleteOnChanged f;
    f.area->set_text("abc");
    f.area->set_caret(0);
    f.area->ime_composition_begin();
    IMEComposition comp;
    comp.text = "ni";
    comp.caret = 2;
    f.area->ime_composition_update(comp);
    f.arm();
    f.area->ime_composition_commit("N");
    check(f.gone(), "notify delete on_changed: composition commit");
  }
  {
    DeleteOnChanged f;
    f.area->set_text("abc");
    const uint64_t id = f.area->a11y_id();
    f.arm();
    check(a11y::perform(f.root, id, a11y::Action::SetValue, "changed", 0),
          "notify delete on_changed: SetValue succeeds");
    check(f.gone(), "notify delete on_changed: accessibility SetValue");
  }
  {
    DeleteOnChanged f;
    f.area->set_text("abc");
    TextArea* target = f.area;
    f.arm();
    target->set_key_hook([target](const KeyEvent& e) {
      if (e.kind == KeyKind::Char) {
        (void)target->replace({0, 0}, "h");
        return true;
      }
      return false;
    });
    f.root.dispatch_key(char_key('x'));
    check(f.gone(), "notify delete on_changed: key hook edit");
  }
  {
    DeleteOnChanged f;
    f.area->set_text("abc");
    f.area->set_submit_on_enter(true);
    TextArea* target = f.area;
    f.arm();
    target->set_on_submit([target](const std::string&) {
      (void)target->replace({0, 0}, "s");
    });
    f.root.dispatch_key(key_down(kKeyEnter));
    check(f.gone(), "notify delete on_changed: on_submit edit");
  }
}
#endif

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_replace_same_text_on_changed();
  test_set_value_same_text_on_changed();
  test_key_hook_replace_on_changed();
  test_on_submit_replace_on_changed();
  test_submit_keeps_kept_column();
#if defined(KUMIKOKIT_TEST_TEXTAREA_NOTIFY)
  test_line_layout_callback_resize();
  test_resize_callback_removes_container();
  test_key_hook_edit_notifications();
  test_on_submit_edit_notifications();
  test_text_revision_layout_paths();
  test_delete_from_on_changed_paths();
#else
  std::printf("SKIP: TextArea notification test API absent\n");
#endif
  if (g_failures == 0) {
    std::printf("textarea_notify_test: all checks passed\n");
  }
  return g_failures == 0 ? 0 : 1;
}
