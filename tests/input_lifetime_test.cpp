// Deletes a live window, or only its text field, from inside the callbacks
// for keys, input methods and the close button. A backend that goes on using
// either crashes here, reliably so under AddressSanitizer.
// Exits with 77 (skipped) where no display is available. On Wayland the test
// brings its own compositor.
// Compiled as Objective-C++ on macOS.

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <imm.h>
#elif defined(__APPLE__)
#import <Cocoa/Cocoa.h>
#else
#include "wayland_test_server.h"
#endif

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/ime.h"
#include "kumikokit/window.h"

namespace {

constexpr int kSkipped = 77;
constexpr const char* kTitle = "kk input lifetime";

enum class Input {
  kKey,
  kCommit,
  kPreedit,
  kEndPreedit,
  kCommitAndPreedit,
  kCloseButton,
};
enum class On { kDown, kChar, kBegin, kUpdate, kCommit, kCancel, kClose };
// kNothing checks that everything arrives when nothing is deleted.
enum class Do { kDeleteAll, kDeleteField, kNothing };

struct Case {
  const char* name;
  Input input;
  bool field;  // whether a text field has the focus
  On on;
  Do action;
};

constexpr Case kCases[] = {
    {"key down deletes the window", Input::kKey, false, On::kDown,
     Do::kDeleteAll},
    {"first of two characters deletes the window", Input::kKey, false,
     On::kChar, Do::kDeleteAll},
    {"first of two characters from the input method deletes the window",
     Input::kCommit, false, On::kChar, Do::kDeleteAll},
    {"confirmed text deletes the window", Input::kCommit, true, On::kCommit,
     Do::kDeleteAll},
    {"confirmed text deletes the field", Input::kCommit, true, On::kCommit,
     Do::kDeleteField},
    {"composition start deletes the window", Input::kPreedit, true, On::kBegin,
     Do::kDeleteAll},
    {"composition start deletes the field", Input::kPreedit, true, On::kBegin,
     Do::kDeleteField},
    {"composition change deletes the window", Input::kPreedit, true,
     On::kUpdate, Do::kDeleteAll},
    {"composition change deletes the field", Input::kPreedit, true,
     On::kUpdate, Do::kDeleteField},
    {"composition end deletes the window", Input::kEndPreedit, true,
     On::kCancel, Do::kDeleteAll},
    {"composition end deletes the field", Input::kEndPreedit, true,
     On::kCancel, Do::kDeleteField},
    {"key confirmed by the input method deletes the window", Input::kKey, true,
     On::kCommit, Do::kDeleteAll},
    {"close button deletes the window", Input::kCloseButton, false, On::kClose,
     Do::kDeleteAll},
    {"confirmed text and the next composition both arrive",
     Input::kCommitAndPreedit, true, On::kUpdate, Do::kNothing},
    {"confirmed text deletes the window before the next composition",
     Input::kCommitAndPreedit, true, On::kCommit, Do::kDeleteAll},
    {"confirmed text deletes the field before the next composition",
     Input::kCommitAndPreedit, true, On::kCommit, Do::kDeleteField},
};
constexpr int kCaseCount = sizeof(kCases) / sizeof(kCases[0]);

// Outlives the window and the field.
struct Progress {
  bool acted = false;
  int calls_after = 0;  // input callbacks after the deletion
  std::string field_calls;
};
Progress g_progress;

class TestWindow;

class Field final : public kumiko::IMETarget {
 public:
  explicit Field(TestWindow& window) : window_(window) {}

  void ime_composition_begin() override;
  void ime_composition_update(const kumiko::IMEComposition& c) override;
  void ime_composition_commit(std::string_view text) override;
  void ime_composition_cancel() override;
  bool ime_composing() const override { return composing_; }
  const kumiko::IMEComposition& ime_composition() const override {
    return composition_;
  }
  kumiko::Rect ime_caret_rect() const override { return caret_; }

 private:
  TestWindow& window_;
  bool composing_ = false;
  kumiko::IMEComposition composition_;
  kumiko::Rect caret_{1, 2, 1, 12};
};

class TestWindow final : public kumiko::WindowDelegate {
 public:
  explicit TestWindow(const Case& test) : test_(test) {
    if (test.field) field_ = std::make_unique<Field>(*this);
    kumiko::WindowDesc desc;
    desc.title = kTitle;
    desc.width = 300;
    desc.height = 200;
    window_ = kumiko::Window::create(desc, *this);
  }

  void show() { window_->show(); }

  void on_paint(kumiko::Canvas&) override {}

  void on_key(const kumiko::KeyEvent& e) override {
    if (e.kind == kumiko::KeyKind::Down) act(On::kDown);
    if (e.kind == kumiko::KeyKind::Char) act(On::kChar);
  }

  bool on_close_requested() override {
    act(On::kClose);
    return true;
  }

  kumiko::IMETarget* ime_target() override { return field_.get(); }

  // May delete this and the field, so callers return right after it.
  void act(On on) {
    if (g_progress.acted) {
      ++g_progress.calls_after;
      return;
    }
    if (on != test_.on) return;
    g_progress.acted = true;
    if (test_.action == Do::kDeleteAll)
      delete this;
    else if (test_.action == Do::kDeleteField)
      field_.reset();
  }

 private:
  const Case test_;
  std::unique_ptr<Field> field_;
  std::unique_ptr<kumiko::Window> window_;
};

void Field::ime_composition_begin() {
  composing_ = true;
  g_progress.field_calls += "begin;";
  window_.act(On::kBegin);
}
void Field::ime_composition_update(const kumiko::IMEComposition& c) {
  composition_ = c;
  g_progress.field_calls += "update " + c.text + ";";
  window_.act(On::kUpdate);
}
void Field::ime_composition_commit(std::string_view text) {
  composing_ = false;
  g_progress.field_calls += "commit " + std::string(text) + ";";
  window_.act(On::kCommit);
}
void Field::ime_composition_cancel() {
  composing_ = false;
  g_progress.field_calls += "cancel;";
  window_.act(On::kCancel);
}

// --- Platform input ---------------------------------------------------------

#if defined(_WIN32)

bool platform_start() { return true; }
void before_window() {}
bool window_ready() { return true; }

void send(Input input) {
  HWND hwnd = FindWindowExW(nullptr, nullptr, nullptr, L"kk input lifetime");
  if (!hwnd) return;
  switch (input) {
    case Input::kKey:
      SendMessageW(hwnd, WM_KEYDOWN, 'A', 0);
      SendMessageW(hwnd, WM_CHAR, 'a', 0);
      SendMessageW(hwnd, WM_CHAR, 'b', 0);
      return;
    case Input::kCommit:
      SendMessageW(hwnd, WM_IME_COMPOSITION, 0,
                   GCS_RESULTSTR | GCS_COMPSTR | GCS_CURSORPOS);
      return;
    case Input::kPreedit:
    case Input::kEndPreedit: {
      SendMessageW(hwnd, WM_IME_STARTCOMPOSITION, 0, 0);
      // Reaches the window as WM_IME_COMPOSITION if an input method that
      // accepts text from the app is active.
      if (HIMC himc = ImmGetContext(hwnd)) {
        wchar_t text[] = L"ab";
        ImmSetCompositionStringW(himc, SCS_SETSTR, text, 4, nullptr, 0);
        ImmReleaseContext(hwnd, himc);
      }
      if (input == Input::kEndPreedit)
        SendMessageW(hwnd, WM_IME_ENDCOMPOSITION, 0, 0);
      return;
    }
    case Input::kCommitAndPreedit:
      return;  // only a real input method can fill in both texts
    case Input::kCloseButton:
      SendMessageW(hwnd, WM_CLOSE, 0, 0);
      return;
  }
}

#elif defined(__APPLE__)

bool platform_start() { return true; }
void before_window() {}
bool window_ready() { return true; }

void send(Input input) {
  for (NSWindow* window in [NSApp windows]) {
    // AppKit may still list windows that have closed.
    if (!window.visible || ![window.title isEqualToString:@(kTitle)]) continue;
    NSView<NSTextInputClient>* view =
        (NSView<NSTextInputClient>*)window.contentView;
    const NSRange none = NSMakeRange(NSNotFound, 0);
    switch (input) {
      case Input::kKey:
        [view keyDown:[NSEvent keyEventWithType:NSEventTypeKeyDown
                                       location:NSZeroPoint
                                  modifierFlags:0
                                      timestamp:0
                                   windowNumber:window.windowNumber
                                        context:nil
                                     characters:@"ab"
                    charactersIgnoringModifiers:@"ab"
                                      isARepeat:NO
                                        keyCode:0]];
        return;
      case Input::kCommit:
        [view insertText:@"ab" replacementRange:none];
        return;
      case Input::kPreedit:
      case Input::kEndPreedit:
        [view setMarkedText:@"ab"
              selectedRange:NSMakeRange(2, 0)
           replacementRange:none];
        if (input == Input::kEndPreedit) [view unmarkText];
        return;
      case Input::kCommitAndPreedit:
        [view insertText:@"ab" replacementRange:none];
        [view setMarkedText:@"cd"
              selectedRange:NSMakeRange(2, 0)
           replacementRange:none];
        return;
      case Input::kCloseButton:
        [window performClose:nil];
        return;
    }
  }
}

#else

int g_shown_before = 0;

bool platform_start() { return wayland_test_server::start(); }
void before_window() { g_shown_before = wayland_test_server::windows_shown(); }
bool window_ready() {
  return wayland_test_server::windows_shown() > g_shown_before;
}

void send(Input input) {
  using Server = wayland_test_server::Input;
  switch (input) {
    case Input::kKey: wayland_test_server::send(Server::kKey); return;
    case Input::kCommit: wayland_test_server::send(Server::kCommit); return;
    case Input::kPreedit: wayland_test_server::send(Server::kPreedit); return;
    case Input::kEndPreedit:
      wayland_test_server::send(Server::kEndPreedit);
      return;
    case Input::kCommitAndPreedit:
      wayland_test_server::send(Server::kCommitAndPreedit);
      return;
    case Input::kCloseButton:
      wayland_test_server::send(Server::kCloseButton);
      return;
  }
}

#endif

// --- Runner -----------------------------------------------------------------

class Runner {
 public:
  Runner(int first, int end) : index_(first), end_(end) {}

  // Called by a repeating timer. Ends the process after the last case.
  void tick() {
    ++ticks_;
    const Case& test = kCases[index_];
    if (!window_) {
      g_progress = {};
      ticks_ = 0;
      sent_ = false;
      before_window();
      window_ = new TestWindow(test);
      window_->show();
      return;
    }
    if (!sent_) {
      if (window_ready()) {
        sent_ = true;
        ticks_ = 0;
        send(test.input);
      } else if (ticks_ > 500) {
        finish_case("FAIL (window never shown)", true);
      }
      return;
    }
    // Let the backend run on for a while.
    if (ticks_ < (g_progress.acted ? 10 : 100)) return;
    if (test.action == Do::kNothing && !g_progress.field_calls.empty() &&
        g_progress.field_calls != "commit ab;begin;update cd;") {
      printf("  got: %s\n", g_progress.field_calls.c_str());
      finish_case("FAIL (input was lost)", true);
    } else if (!g_progress.acted) {
      finish_case("skipped (this input does not arrive here)", false);
    } else if (g_progress.calls_after) {
      finish_case("FAIL (input went on after the deletion)", true);
    } else {
      ++passed_;
      finish_case("ok", false);
    }
  }

 private:
  void finish_case(const char* result, bool failed) {
    const Case& test = kCases[index_];
    printf("%s: %s\n", test.name, result);
    fflush(stdout);
    if (failed) ++failures_;
    if (!g_progress.acted || test.action != Do::kDeleteAll) delete window_;
    window_ = nullptr;
    if (++index_ < end_) return;
    printf("%d passed, %d failed\n", passed_, failures_);
    fflush(stdout);
    std::_Exit(failures_ || !passed_ ? 1 : 0);
  }

  TestWindow* window_ = nullptr;
  int index_;
  const int end_;
  int ticks_ = 0;
  int passed_ = 0;
  int failures_ = 0;
  bool sent_ = false;
};

// Keeps the app running while the test windows come and go.
struct Keeper final : kumiko::WindowDelegate {
  void on_paint(kumiko::Canvas&) override {}
};

}  // namespace

// Takes the number of the one case to run, from 0. Runs them all without it.
int main(int argc, char** argv) {
  const int only = argc > 1 ? std::atoi(argv[1]) : -1;
  if (only >= kCaseCount) {
    printf("there is no case %d\n", only);
    return 1;
  }
  if (!platform_start()) {
    printf("FAIL: the test server did not start\n");
    return 1;
  }
  Keeper keeper;
  kumiko::WindowDesc desc;
  desc.title = "kk keeper";
  const auto window = kumiko::Window::create(desc, keeper);
  if (!window) {
    printf("no display, skipped\n");
    return kSkipped;
  }
#if defined(__APPLE__)
  window->show();  // AppKit quits when the last visible window closes
#endif
  // Only Runner reports success. AppKit may exit(0) by itself.
  std::atexit([] {
    printf("FAIL: the app quit before the last case\n");
    fflush(stdout);
    std::_Exit(1);
  });
  Runner runner(only < 0 ? 0 : only, only < 0 ? kCaseCount : only + 1);
  kumiko::set_timer(
      std::chrono::milliseconds(10), [&] { runner.tick(); }, true);
  return kumiko::run();
}
