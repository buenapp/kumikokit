// Sends real NSEvent key events through an NSWindow to focused text fields
// and areas. Checks that editing and navigation commands reach the widgets
// once, while IME compositions keep their keys, and that key handlers may
// delete the window without a crash.

#import <Cocoa/Cocoa.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "kumikokit/events.h"
#include "kumikokit/ime.h"
#include "kumikokit/ui/button.h"
#include "kumikokit/ui/root_view.h"
#include "kumikokit/ui/textarea.h"
#include "kumikokit/ui/textfield.h"
#include "kumikokit/ui/view.h"
#include "kumikokit/ui/widget.h"

namespace {

int g_failures = 0;

#define CHECK(cond)                                              \
  do {                                                           \
    if (!(cond)) {                                               \
      ++g_failures;                                              \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                            \
  } while (0)

// Hardware key codes (Carbon kVK_* values), independent of the active layout.
enum : unsigned short {
  kKeyCodeA = 0x00,
  kKeyCodeZ = 0x06,
  kKeyCodeX = 0x07,
  kKeyCodeC = 0x08,
  kKeyCodeV = 0x09,
  kKeyCodeB = 0x0B,
  kKeyCodeE = 0x0E,
  kKeyCodeY = 0x10,
  kKeyCodeReturn = 0x24,
  kKeyCodeTab = 0x30,
  kKeyCodeSpace = 0x31,
  kKeyCodeDelete = 0x33,
  kKeyCodeEscape = 0x35,
  kKeyCodeHome = 0x73,
  kKeyCodeForwardDelete = 0x75,
  kKeyCodeEnd = 0x77,
  kKeyCodeLeft = 0x7B,
  kKeyCodeRight = 0x7C,
  kKeyCodeDown = 0x7D,
  kKeyCodeUp = 0x7E,
};

enum : unichar {
  kBackspaceChar = 0x007F,
  kBacktabChar = 0x0019,
  kUpArrowFunctionChar = 0xF700,
  kDownArrowFunctionChar = 0xF701,
  kLeftArrowFunctionChar = 0xF702,
  kRightArrowFunctionChar = 0xF703,
  kDeleteFunctionChar = 0xF728,
  kHomeFunctionChar = 0xF729,
  kEndFunctionChar = 0xF72B,
};

struct KeyStroke {
  unsigned short code;
  NSEventModifierFlags modifiers;
  unichar chars;
  unichar unmodified;
  bool has_chars;
  bool has_unmodified;
};

KeyStroke key(unsigned short code, NSEventModifierFlags modifiers, unichar ch) {
  return {code, modifiers, ch, ch, true, true};
}

// Cocoa supplies an empty characters string for Control chords and dead
// keys; charactersIgnoringModifiers still carries the key's character.
KeyStroke empty_chars_key(unsigned short code,
                          NSEventModifierFlags modifiers,
                          unichar unmodified) {
  return {code, modifiers, 0, unmodified, false, true};
}

KeyStroke function_key(unsigned short code, unichar ch,
                       NSEventModifierFlags modifiers = 0) {
  return {code, modifiers | NSEventModifierFlagNumericPad |
                    NSEventModifierFlagFunction,
          ch, ch, true, true};
}

NSEvent* make_event(NSWindow* window, NSEventType type,
                    const KeyStroke& stroke, bool repeat = false) {
  unichar chars_ch = stroke.chars;
  unichar unmodified_ch = stroke.unmodified;
  NSString* chars =
      stroke.has_chars ? [NSString stringWithCharacters:&chars_ch length:1]
                       : @"";
  NSString* unmodified =
      stroke.has_unmodified
          ? [NSString stringWithCharacters:&unmodified_ch length:1]
          : chars;
  return [NSEvent keyEventWithType:type
                          location:NSMakePoint(10, 10)
                     modifierFlags:stroke.modifiers
                         timestamp:[[NSProcessInfo processInfo] systemUptime]
                      windowNumber:window.windowNumber
                           context:nil
                        characters:chars
          charactersIgnoringModifiers:unmodified
                        isARepeat:repeat ? YES : NO
                           keyCode:stroke.code];
}

void send_stroke(NSWindow* window, const KeyStroke& stroke) {
  @autoreleasepool {
    [window sendEvent:make_event(window, NSEventTypeKeyDown, stroke)];
    [window sendEvent:make_event(window, NSEventTypeKeyUp, stroke)];
  }
}

void send_key_down(NSWindow* window, const KeyStroke& stroke,
                   bool repeat = false) {
  @autoreleasepool {
    [window sendEvent:make_event(window, NSEventTypeKeyDown, stroke, repeat)];
  }
}

void send_key_up(NSWindow* window, const KeyStroke& stroke) {
  @autoreleasepool {
    [window sendEvent:make_event(window, NSEventTypeKeyUp, stroke)];
  }
}

NSWindow* find_window(NSString* title) {
  for (NSWindow* candidate in [NSApp windows]) {
    if ([[candidate title] isEqualToString:title]) return candidate;
  }
  return nil;
}

bool same_events(const std::vector<kumiko::KeyEvent>& a,
                 const std::vector<kumiko::KeyEvent>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (a[i].kind != b[i].kind || a[i].ch != b[i].ch ||
        a[i].vk != b[i].vk || a[i].ctrl != b[i].ctrl ||
        a[i].alt != b[i].alt || a[i].shift != b[i].shift ||
        a[i].accel != b[i].accel)
      return false;
  }
  return true;
}

std::vector<kumiko::KeyEvent> without_function_key_chars(
    const std::vector<kumiko::KeyEvent>& events) {
  std::vector<kumiko::KeyEvent> out;
  for (const auto& e : events) {
    if (e.kind == kumiko::KeyKind::Char && e.ch >= 0xF700 &&
        e.ch <= 0xF8FF)
      continue;
    out.push_back(e);
  }
  return out;
}

std::string describe_events(const std::vector<kumiko::KeyEvent>& events) {
  std::string out;
  for (const auto& e : events) {
    char buf[96];
    const char* kind = e.kind == kumiko::KeyKind::Down  ? "Down"
                       : e.kind == kumiko::KeyKind::Char ? "Char"
                                                         : "Up";
    std::snprintf(buf, sizeof(buf), "%s(vk=0x%X, ch=U+%04X, %c%c%c%c) ",
                  kind, e.vk, static_cast<unsigned>(e.ch),
                  e.ctrl ? 'C' : '-', e.alt ? 'A' : '-',
                  e.shift ? 'S' : '-', e.accel ? 'M' : '-');
    out += buf;
  }
  return out;
}

int count_codepoints(const std::string& s) {
  int count = 0;
  for (size_t i = 0; i < s.size(); ++count) {
    const unsigned char b = static_cast<unsigned char>(s[i]);
    const size_t len = b < 0x80 ? 1 : (b & 0xE0) == 0xC0 ? 2
                       : (b & 0xF0) == 0xE0       ? 3
                                                    : 4;
    i += std::min(len, s.size() - i);
  }
  return count;
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  @autoreleasepool {
    const char* title = "kumiko macos key test";
    kumiko::WindowDesc desc;
    desc.title = title;
    desc.width = 420;
    desc.height = 280;
    auto widget = kumiko::Widget::create(desc);
    if (!widget) {
      std::printf("no display, skipped\n");
      return 77;
    }
    auto* box = widget->set_contents(std::make_unique<kumiko::View>());
    auto* field1 = box->add_child(std::make_unique<kumiko::TextField>());
    field1->set_bounds({10, 10, 200, 28});
    auto* field2 = box->add_child(std::make_unique<kumiko::TextField>());
    field2->set_bounds({10, 48, 200, 28});
    auto* area = box->add_child(std::make_unique<kumiko::TextArea>());
    area->set_bounds({10, 86, 200, 80});
    auto* focus_button = box->add_child(std::make_unique<kumiko::Button>("Focus"));
    focus_button->set_bounds({10, 174, 100, 28});
    kumiko::View* focus_target = nullptr;
    focus_button->set_on_click([&] {
      if (focus_target) widget->root().set_focus(focus_target);
    });
    widget->show();

    NSWindow* window = find_window([NSString stringWithUTF8String:title]);
    CHECK(window != nil);
    if (!window) {
      (void)widget.release();
      return 1;
    }
    NSView* view = window.contentView;
    CHECK(view != nil);
    if (!view) {
      (void)widget.release();
      return 1;
    }
    [window makeKeyAndOrderFront:nil];
    [window makeFirstResponder:view];
    CHECK(window.firstResponder == view);
    NSTextInputContext* input_context = [view inputContext];
    if (input_context) [input_context activate];
    NSView<NSTextInputClient>* client = (NSView<NSTextInputClient>*)view;

    std::vector<kumiko::KeyEvent> observed;
    widget->set_on_key([&](const kumiko::KeyEvent& e) {
      observed.push_back(e);
      return false;
    });

    const NSRange no_range = NSMakeRange(NSNotFound, 0);
    const KeyStroke key_tab = key(kKeyCodeTab, 0, '\t');
    const KeyStroke key_shift_tab =
        key(kKeyCodeTab, NSEventModifierFlagShift, kBacktabChar);
    const KeyStroke key_backspace = key(kKeyCodeDelete, 0, kBackspaceChar);
    const KeyStroke key_forward_delete =
        function_key(kKeyCodeForwardDelete, kDeleteFunctionChar);
    const KeyStroke key_left =
        function_key(kKeyCodeLeft, kLeftArrowFunctionChar);
    const KeyStroke key_right =
        function_key(kKeyCodeRight, kRightArrowFunctionChar);
    const KeyStroke key_up = function_key(kKeyCodeUp, kUpArrowFunctionChar);
    const KeyStroke key_down =
        function_key(kKeyCodeDown, kDownArrowFunctionChar);
    const KeyStroke key_shift_left =
        function_key(kKeyCodeLeft, kLeftArrowFunctionChar,
                     NSEventModifierFlagShift);
    const KeyStroke key_shift_right =
        function_key(kKeyCodeRight, kRightArrowFunctionChar,
                     NSEventModifierFlagShift);
    const KeyStroke key_shift_up =
        function_key(kKeyCodeUp, kUpArrowFunctionChar,
                     NSEventModifierFlagShift);
    const KeyStroke key_shift_down =
        function_key(kKeyCodeDown, kDownArrowFunctionChar,
                     NSEventModifierFlagShift);
    const KeyStroke key_home = function_key(kKeyCodeHome, kHomeFunctionChar);
    const KeyStroke key_end = function_key(kKeyCodeEnd, kEndFunctionChar);
    const KeyStroke key_shift_home =
        function_key(kKeyCodeHome, kHomeFunctionChar,
                     NSEventModifierFlagShift);
    const KeyStroke key_shift_end =
        function_key(kKeyCodeEnd, kEndFunctionChar, NSEventModifierFlagShift);
    const KeyStroke key_return = key(kKeyCodeReturn, 0, '\r');
    const KeyStroke key_escape = key(kKeyCodeEscape, 0, 0x1B);
    const KeyStroke key_space = key(kKeyCodeSpace, 0, ' ');
    const KeyStroke key_a = key(kKeyCodeA, 0, 'a');
    const KeyStroke key_b = key(kKeyCodeB, 0, 'b');
    const KeyStroke key_c = key(kKeyCodeC, 0, 'c');
    const KeyStroke key_e = key(kKeyCodeE, 0, 'e');
    const KeyStroke key_x = key(kKeyCodeX, 0, 'x');
    const KeyStroke key_y = key(kKeyCodeY, 0, 'y');
    const KeyStroke key_z = key(kKeyCodeZ, 0, 'z');

    auto reset_field = [](kumiko::TextField* field, std::string text) {
      field->ime_composition_cancel();
      field->set_text(std::move(text));
      field->set_caret(field->text().size());
    };
    auto reset_area = [](kumiko::TextArea* target, std::string text) {
      target->ime_composition_cancel();
      target->set_text(std::move(text));
      target->set_caret(target->text().size());
    };
    auto focus = [&](kumiko::View* target) {
      CHECK(widget->root().set_focus(target));
    };

    // Basic editing in a text field.
    {
      focus(field1);
      reset_field(field1, "abcd");
      send_stroke(window, key_backspace);
      CHECK(field1->text() == "abc");
      CHECK(field1->caret() == 3);

      reset_field(field1, "abcd");
      field1->set_caret(0);
      send_stroke(window, key_forward_delete);
      CHECK(field1->text() == "bcd");
      CHECK(field1->caret() == 0);

      reset_field(field1, "abcd");
      send_stroke(window, key_left);
      CHECK(field1->caret() == 3);
      send_stroke(window, key_shift_left);
      CHECK(field1->selection().begin == 2 && field1->selection().end == 3);
      send_stroke(window, key_shift_left);
      CHECK(field1->selection().begin == 1 && field1->selection().end == 3);
      send_stroke(window, key_right);
      CHECK(field1->caret() == 3);

      reset_field(field1, "abcd");
      send_stroke(window, key_home);
      CHECK(field1->caret() == 0);
      send_stroke(window, key_end);
      CHECK(field1->caret() == 4);
      reset_field(field1, "abcd");
      field1->set_caret(0);
      send_stroke(window, key_shift_end);
      CHECK(field1->selection().begin == 0 && field1->selection().end == 4);

      reset_field(field1, "ab");
      int submits = 0;
      field1->set_on_submit([&](const std::string&) { ++submits; });
      send_stroke(window, key_return);
      CHECK(submits == 1);
      field1->set_on_submit(nullptr);

      reset_field(field1, "ab");
      send_stroke(window, key_escape);
      CHECK(field1->text() == "ab");

      focus(field1);
      send_stroke(window, key_tab);
      CHECK(widget->root().focused() == field2);
      send_stroke(window, key_shift_tab);
      CHECK(widget->root().focused() == field1);
    }

    // Basic editing in a text area.
    {
      focus(area);
      reset_area(area, "abcd");
      send_stroke(window, key_backspace);
      CHECK(area->text() == "abc");
      CHECK(area->caret() == 3);

      reset_area(area, "abcd");
      area->set_caret(0);
      send_stroke(window, key_forward_delete);
      CHECK(area->text() == "bcd");
      CHECK(area->caret() == 0);

      reset_area(area, "abcd");
      send_stroke(window, key_left);
      CHECK(area->caret() == 3);
      send_stroke(window, key_shift_left);
      CHECK(area->selection().begin == 2 && area->selection().end == 3);
      send_stroke(window, key_right);
      CHECK(area->caret() == 3);

      reset_area(area, "abcd");
      send_stroke(window, key_home);
      CHECK(area->caret() == 0);
      send_stroke(window, key_end);
      CHECK(area->caret() == 4);

      reset_area(area, "abc\ndef");
      send_stroke(window, key_up);
      CHECK(area->caret() == 3);
      send_stroke(window, key_down);
      CHECK(area->caret() == 7);
      reset_area(area, "abc\ndef");
      send_stroke(window, key_shift_up);
      CHECK(area->selection().begin == 3 && area->selection().end == 7);

      reset_area(area, "ab");
      send_stroke(window, key_return);
      CHECK(area->text() == "ab\n");
      reset_area(area, "ab");
      send_stroke(window, key_escape);
      CHECK(area->text() == "ab");

      focus(area);
      send_stroke(window, key_tab);
      CHECK(widget->root().focused() == focus_button);
      send_stroke(window, key_shift_tab);
      CHECK(widget->root().focused() == area);
    }

    // Command keys reach the widget once. With a text focus the forwarded
    // key omits function-key Char values (U+F700-U+F8FF), while no text focus
    // keeps the existing stream including them.
    struct NamedStroke {
      const char* name;
      KeyStroke stroke;
    };
    const NamedStroke command_keys[] = {
        {"tab", key_tab},
        {"shift-tab", key_shift_tab},
        {"backspace", key_backspace},
        {"forward-delete", key_forward_delete},
        {"left", key_left},
        {"right", key_right},
        {"up", key_up},
        {"down", key_down},
        {"shift-left", key_shift_left},
        {"shift-right", key_shift_right},
        {"shift-up", key_shift_up},
        {"shift-down", key_shift_down},
        {"home", key_home},
        {"end", key_end},
        {"shift-home", key_shift_home},
        {"shift-end", key_shift_end},
        {"return", key_return},
        {"escape", key_escape},
    };
    auto record = [&](kumiko::View* target, const KeyStroke& stroke) {
      CHECK(widget->root().set_focus(target));
      observed.clear();
      send_stroke(window, stroke);
      return observed;
    };
    for (const NamedStroke& entry : command_keys) {
      const auto before = record(nullptr, entry.stroke);
      field1->ime_composition_cancel();
      field1->set_text("abcd");
      field1->set_caret(4);
      const auto after = record(field1, entry.stroke);
      const auto expected = without_function_key_chars(before);
      if (!same_events(expected, after)) {
        std::printf("  key %s: no focus [%s] focused [%s]\n", entry.name,
                    describe_events(before).c_str(),
                    describe_events(after).c_str());
      }
      CHECK(same_events(expected, after));
    }

    // Shortcuts reach the widget exactly once with and without text focus.
    const NamedStroke shortcut_keys[] = {
        {"cmd-c", key(kKeyCodeC, NSEventModifierFlagCommand, 'c')},
        {"cmd-v", key(kKeyCodeV, NSEventModifierFlagCommand, 'v')},
        {"cmd-x", key(kKeyCodeX, NSEventModifierFlagCommand, 'x')},
        {"cmd-a", key(kKeyCodeA, NSEventModifierFlagCommand, 'a')},
        {"cmd-z", key(kKeyCodeZ, NSEventModifierFlagCommand, 'z')},
        {"cmd-left",
         function_key(kKeyCodeLeft, kLeftArrowFunctionChar,
                      NSEventModifierFlagCommand)},
        {"cmd-right",
         function_key(kKeyCodeRight, kRightArrowFunctionChar,
                      NSEventModifierFlagCommand)},
        {"cmd-up",
         function_key(kKeyCodeUp, kUpArrowFunctionChar,
                      NSEventModifierFlagCommand)},
        {"cmd-down",
         function_key(kKeyCodeDown, kDownArrowFunctionChar,
                      NSEventModifierFlagCommand)},
        {"cmd-option-left",
         function_key(kKeyCodeLeft, kLeftArrowFunctionChar,
                      NSEventModifierFlagCommand |
                          NSEventModifierFlagOption)},
        {"option-left",
         function_key(kKeyCodeLeft, kLeftArrowFunctionChar,
                      NSEventModifierFlagOption)},
        {"option-right",
         function_key(kKeyCodeRight, kRightArrowFunctionChar,
                      NSEventModifierFlagOption)},
        {"option-up",
         function_key(kKeyCodeUp, kUpArrowFunctionChar,
                      NSEventModifierFlagOption)},
        {"option-down",
         function_key(kKeyCodeDown, kDownArrowFunctionChar,
                      NSEventModifierFlagOption)},
        {"ctrl-a",
         empty_chars_key(kKeyCodeA, NSEventModifierFlagControl, 'a')},
        {"ctrl-e",
         empty_chars_key(kKeyCodeE, NSEventModifierFlagControl, 'e')},
    };
    for (const NamedStroke& entry : shortcut_keys) {
      const auto before = record(nullptr, entry.stroke);
      field1->ime_composition_cancel();
      field1->set_text("abcd");
      field1->set_caret(4);
      const auto after = record(field1, entry.stroke);
      const auto expected = without_function_key_chars(before);
      if (!same_events(expected, after)) {
        std::printf("  shortcut %s: no focus [%s] focused [%s]\n",
                    entry.name, describe_events(before).c_str(),
                    describe_events(after).c_str());
      }
      CHECK(same_events(expected, after));
    }

    // Command+A still selects all in the field, Command+Z still undoes.
    {
      focus(field1);
      reset_field(field1, "hello");
      send_stroke(window, key(kKeyCodeA, NSEventModifierFlagCommand, 'a'));
      CHECK(field1->selection().begin == 0 &&
            field1->selection().end == 5);
      reset_field(field1, "ab");
      send_stroke(window, key_b);
      CHECK(field1->text() == "abb");
      send_stroke(window, key(kKeyCodeZ, NSEventModifierFlagCommand, 'z'));
      CHECK(field1->text() == "ab");
    }

    // Tab moves between fields and the input context follows the new target.
    {
      focus(field1);
      reset_field(field1, "one");
      reset_field(field2, "two");
      send_stroke(window, key_x);
      CHECK(field1->text() == "onex");
      send_stroke(window, key_tab);
      CHECK(widget->root().focused() == field2);
      send_stroke(window, key_y);
      CHECK(field2->text() == "twoy");
      CHECK(field1->text() == "onex");

      focus(field1);
      [client setMarkedText:@"m"
              selectedRange:NSMakeRange(1, 0)
           replacementRange:no_range];
      CHECK(field1->ime_composing());
      observed.clear();
      send_stroke(window, key_tab);
      bool forwarded = false;
      for (const auto& e : observed)
        if (e.kind == kumiko::KeyKind::Down ||
            e.kind == kumiko::KeyKind::Char)
          forwarded = true;
      CHECK(!forwarded);
      CHECK(widget->root().focused() == field1);
      [client unmarkText];
      send_stroke(window, key_tab);
      CHECK(widget->root().focused() == field2);
      send_stroke(window, key_z);
      CHECK(field2->text() == "twoyz");
      CHECK(field1->text() == "onex");
    }

    // Nested key events: an outer typed key commits and its change callback
    // sends a nested command key. Both happen once and the note is not lost.
    {
      focus(field1);
      reset_field(field1, "a");
      bool nested = false;
      field1->set_on_changed([&](const std::string& text) {
        if (!nested && text == "ab") {
          nested = true;
          send_stroke(window, key_backspace);
        }
      });
      send_stroke(window, key_b);
      CHECK(nested);
      CHECK(field1->text() == "a");
      field1->set_on_changed(nullptr);
      send_stroke(window, key_c);
      CHECK(field1->text() == "ac");
    }

    // Keys that belong to a composition stay with the input method. The
    // composition is started directly so the test does not depend on the
    // keyboard layout for these keys.
    auto start_direct_composition = [&](kumiko::IMETarget* target) {
      [client setMarkedText:@"m"
              selectedRange:NSMakeRange(1, 0)
           replacementRange:no_range];
      CHECK(target->ime_composing());
    };
    const KeyStroke composition_keys[] = {
        key_return, key_escape, key_backspace, key_left, key_right, key_up,
        key_down,
    };
    for (kumiko::View* target_view : {static_cast<kumiko::View*>(field1),
                                      static_cast<kumiko::View*>(area)}) {
      auto* as_field = dynamic_cast<kumiko::TextField*>(target_view);
      auto* as_area = dynamic_cast<kumiko::TextArea*>(target_view);
      auto* ime = dynamic_cast<kumiko::IMETarget*>(target_view);
      CHECK(ime != nullptr);
      if (!ime) continue;
      auto text = [&]() -> std::string {
        return as_field ? as_field->text() : as_area->text();
      };
      auto reset = [&](std::string value) {
        if (as_field)
          reset_field(as_field, std::move(value));
        else
          reset_area(as_area, std::move(value));
      };
      for (const KeyStroke& stroke : composition_keys) {
        focus(target_view);
        reset("ab");
        observed.clear();
        int submits = 0;
        if (as_field)
          as_field->set_on_submit([&](const std::string&) { ++submits; });
        start_direct_composition(ime);
        send_stroke(window, stroke);
        bool reached = false;
        for (const auto& e : observed)
          if (e.kind == kumiko::KeyKind::Down ||
              e.kind == kumiko::KeyKind::Char)
            reached = true;
        CHECK(!reached);
        CHECK(text().rfind("ab", 0) == 0);
        if (as_field) {
          CHECK(submits == 0);
          as_field->set_on_submit(nullptr);
        } else {
          CHECK(text().find('\n') == std::string::npos);
        }
        [client unmarkText];
        CHECK(!ime->ime_composing());
      }
    }

    // Committed composition text is inserted exactly once.
    for (kumiko::View* target_view : {static_cast<kumiko::View*>(field1),
                                      static_cast<kumiko::View*>(area)}) {
      auto* as_field = dynamic_cast<kumiko::TextField*>(target_view);
      auto* as_area = dynamic_cast<kumiko::TextArea*>(target_view);
      auto* ime = dynamic_cast<kumiko::IMETarget*>(target_view);
      if (!ime) continue;
      focus(target_view);
      if (as_field)
        reset_field(as_field, "ab");
      else
        reset_area(as_area, "ab");
      start_direct_composition(ime);
      unichar e_acute = 0x00E9;
      NSString* committed =
          [NSString stringWithCharacters:&e_acute length:1];
      [client insertText:committed replacementRange:no_range];
      CHECK(!ime->ime_composing());
      const std::string& value = as_field ? as_field->text() : as_area->text();
      CHECK(value == "ab\xc3\xa9");
      CHECK(count_codepoints(value) == 3);
    }

    // Private-use text from insertText is not filtered, including U+F8FF
    // (the Apple logo character).
    for (kumiko::View* target_view : {static_cast<kumiko::View*>(field1),
                                      static_cast<kumiko::View*>(area)}) {
      auto* as_field = dynamic_cast<kumiko::TextField*>(target_view);
      auto* as_area = dynamic_cast<kumiko::TextArea*>(target_view);
      auto* ime = dynamic_cast<kumiko::IMETarget*>(target_view);
      if (!ime) continue;
      focus(target_view);
      if (as_field)
        reset_field(as_field, "ab");
      else
        reset_area(as_area, "ab");
      unichar apple_logo = 0xF8FF;
      NSString* text =
          [NSString stringWithCharacters:&apple_logo length:1];
      [client insertText:text replacementRange:no_range];
      const std::string& value = as_field ? as_field->text() : as_area->text();
      CHECK(value == "ab\xEF\xA3\xBF");
      CHECK(count_codepoints(value) == 3);
    }

    // A held Space whose press moved focus drops its repeats through the
    // input method until release; the next press and other text still type.
    for (kumiko::View* target_view : {static_cast<kumiko::View*>(field1),
                                      static_cast<kumiko::View*>(area)}) {
      auto* as_field = dynamic_cast<kumiko::TextField*>(target_view);
      auto* as_area = dynamic_cast<kumiko::TextArea*>(target_view);
      auto* ime = dynamic_cast<kumiko::IMETarget*>(target_view);
      CHECK(ime != nullptr);
      if (!ime) continue;
      auto text = [&]() -> const std::string& {
        return as_field ? as_field->text() : as_area->text();
      };
      auto reset = [&](std::string value) {
        if (as_field)
          reset_field(as_field, std::move(value));
        else
          reset_area(as_area, std::move(value));
      };

      // Press on the button, five repeats while the target has focus,
      // release, then one more press: only the last press types.
      focus_target = target_view;
      reset("hello");
      focus(focus_button);
      send_key_down(window, key_space, false);
      CHECK(widget->root().focused() == target_view);
      CHECK(text() == "hello");
      for (int i = 0; i < 5; ++i)
        send_key_down(window, key_space, true);
      CHECK(text() == "hello");
      send_key_up(window, key_space);
      send_stroke(window, key_space);
      CHECK(text() == "hello ");

      // Space held in a field that already had focus types every repeat.
      reset("hello");
      focus(target_view);
      send_key_down(window, key_space, false);
      for (int i = 0; i < 5; ++i)
        send_key_down(window, key_space, true);
      send_key_up(window, key_space);
      CHECK(text() == "hello      ");

      // Other held keys still type while the Space press is held.
      reset("hello");
      focus_target = target_view;
      focus(focus_button);
      send_key_down(window, key_space, false);
      CHECK(widget->root().focused() == target_view);
      send_key_down(window, key_a, false);
      send_key_down(window, key_a, true);
      send_key_down(window, key_a, true);
      send_key_up(window, key_a);
      send_key_up(window, key_space);
      CHECK(text() == "helloaaa");

      // Composed, input-method and direct inserted text still type while
      // the Space press is held.
      reset("hello");
      focus_target = target_view;
      focus(focus_button);
      send_key_down(window, key_space, false);
      CHECK(widget->root().focused() == target_view);
      [client setMarkedText:@"m"
              selectedRange:NSMakeRange(1, 0)
           replacementRange:no_range];
      CHECK(ime->ime_composing());
      unichar e_acute = 0x00E9;
      NSString* committed =
          [NSString stringWithCharacters:&e_acute length:1];
      [client insertText:committed replacementRange:no_range];
      CHECK(!ime->ime_composing());
      CHECK(text() == "hello\xc3\xa9");
      unichar z_char = 'z';
      NSString* z_text = [NSString stringWithCharacters:&z_char length:1];
      [client insertText:z_text replacementRange:no_range];
      unichar space_char = ' ';
      NSString* space_text =
          [NSString stringWithCharacters:&space_char length:1];
      [client insertText:space_text replacementRange:no_range];
      CHECK(text() == "hello\xc3\xa9z ");
      send_key_up(window, key_space);
    }

    // A real dead key when the active layout has one (with the default ABC
    // layout Option+E starts an accent composition). The direct composition
    // above still covers layouts without this dead key.
    {
      const KeyStroke option_e =
          empty_chars_key(kKeyCodeE, NSEventModifierFlagOption, 'e');
      focus(field1);
      reset_field(field1, "ab");
      send_stroke(window, option_e);
      if (field1->ime_composing()) {
        send_stroke(window, key_e);
        CHECK(!field1->ime_composing());
        const std::string& value = field1->text();
        CHECK(value.rfind("ab", 0) == 0);
        CHECK(count_codepoints(value) == 3);

        reset_field(field1, "ab");
        send_stroke(window, option_e);
        if (field1->ime_composing()) {
          observed.clear();
          send_stroke(window, key_backspace);
          bool reached = false;
          for (const auto& e : observed)
            if (e.kind == kumiko::KeyKind::Down ||
                e.kind == kumiko::KeyKind::Char)
              reached = true;
          CHECK(!reached);
          CHECK(field1->text().rfind("ab", 0) == 0);
          [client unmarkText];
        }
      } else {
        std::printf("  dead key Option+E not available on this layout, "
                    "skipped\n");
      }
    }

    // A key handler of a command key may delete its window without a crash.
    {
      kumiko::WindowDesc victim_desc;
      victim_desc.title = "kumiko macos key lifetime";
      victim_desc.width = 300;
      victim_desc.height = 180;
      auto victim = kumiko::Widget::create(victim_desc);
      if (!victim) {
        std::printf("  no second window, lifetime check skipped\n");
      } else {
        auto* victim_box =
            victim->set_contents(std::make_unique<kumiko::View>());
        auto* victim_field =
            victim_box->add_child(std::make_unique<kumiko::TextField>());
        victim_field->set_bounds({10, 10, 200, 28});
        victim_field->set_text("ab");
        victim_field->set_caret(2);
        victim->show();
        NSWindow* victim_window =
            find_window([NSString stringWithUTF8String:victim_desc.title.c_str()]);
        CHECK(victim_window != nil);
        if (victim_window) {
          [victim_window makeKeyAndOrderFront:nil];
          [victim_window makeFirstResponder:victim_window.contentView];
          NSTextInputContext* victim_context =
              [victim_window.contentView inputContext];
          if (victim_context) [victim_context activate];
          CHECK(victim->root().set_focus(victim_field));
          int submits = 0;
          victim_field->set_on_submit([&](const std::string&) {
            ++submits;
            victim.reset();
          });
          send_key_down(victim_window, key_return);
          CHECK(submits == 1);
          CHECK(victim == nullptr);
        }
        if (victim) {
          std::printf("  lifetime check failed to delete the window\n");
          (void)victim.release();
        }
      }
    }

    // Avoid AppKit terminating the process during widget teardown outside
    // a running event loop; the process exits immediately afterwards.
    (void)widget.release();
    if (g_failures == 0)
      std::printf("macos key: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
  }
}
