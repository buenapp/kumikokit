// Closes, deletes and replaces live windows from inside their own on_paint
// and on_resize. A backend that goes on using such a window crashes here,
// reliably so under AddressSanitizer.
// Exits with 77 (skipped) where no display is available.
// Compiled as Objective-C++ on macOS.

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#import <Cocoa/Cocoa.h>
#endif

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>

#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/window.h"

namespace {

constexpr int kSkipped = 77;
constexpr const char* kTitle = "kk lifetime";

enum class In { kPaint, kResize };
enum class Do { kClose, kDeleteWindow, kDeleteDelegate, kReplaceWindow };

struct Case {
  const char* name;
  In in;
  Do action;
};

constexpr Case kCases[] = {
    {"close in on_paint", In::kPaint, Do::kClose},
    {"delete window in on_paint", In::kPaint, Do::kDeleteWindow},
    {"delete delegate in on_paint", In::kPaint, Do::kDeleteDelegate},
    {"replace window in on_paint", In::kPaint, Do::kReplaceWindow},
    {"close in on_resize", In::kResize, Do::kClose},
    {"delete window in on_resize", In::kResize, Do::kDeleteWindow},
    {"delete delegate in on_resize", In::kResize, Do::kDeleteDelegate},
};
constexpr int kCaseCount = sizeof(kCases) / sizeof(kCases[0]);

// Outlives the delegate, which may delete itself.
struct Progress {
  int paints = 0;
  bool acted = false;
  bool delegate_deleted = false;
};
Progress g_progress;

std::unique_ptr<kumiko::Window> create_window(
    kumiko::WindowDelegate& delegate) {
  kumiko::WindowDesc desc;
  desc.title = kTitle;
  desc.width = 300;
  desc.height = 200;
  return kumiko::Window::create(desc, delegate);
}

class TestWindow final : public kumiko::WindowDelegate {
 public:
  explicit TestWindow(const Case& test) : test_(test) {
    window_ = create_window(*this);
  }

  void show() { window_->show(); }

  void on_paint(kumiko::Canvas& canvas) override {
    ++g_progress.paints;
    act(In::kPaint);  // may delete this
    // The canvas has to stay usable until on_paint returns.
    canvas.save();
    canvas.push_clip({10, 10, 100, 100});
    canvas.fill_rect({0, 0, 300, 200}, kumiko::Color::rgb(32, 96, 192));
    canvas.pop_clip();
    canvas.restore();
  }

  void on_resize(kumiko::Size) override { act(In::kResize); }

 private:
  void act(In in) {
    // Some platforms report the size before create() returns.
    if (!window_ || in != test_.in || g_progress.acted) return;
    g_progress.acted = true;
    switch (test_.action) {
      case Do::kClose:
        window_->close();
        // A closed window still answers.
        window_->invalidate();
        window_->client_size();
        break;
      case Do::kDeleteWindow:
        window_.reset();
        break;
      case Do::kDeleteDelegate:
        g_progress.delegate_deleted = true;
        delete this;
        break;
      case Do::kReplaceWindow:
        // The new window may get the address of the old one.
        window_.reset();
        window_ = create_window(*this);
        window_->show();
        break;
    }
  }

  const Case test_;
  std::unique_ptr<kumiko::Window> window_;
};

// Makes the platform resize or paint the test window even where it would not
// by itself, such as in a session without a desktop.
void provoke(In in) {
#if defined(_WIN32)
  // The process also has windows of its own, so look for the title.
  HWND hwnd = FindWindowExW(nullptr, nullptr, nullptr, L"kk lifetime");
  if (!hwnd) return;
  if (in == In::kResize)
    SetWindowPos(hwnd, nullptr, 0, 0, 420, 320, SWP_NOMOVE | SWP_NOZORDER);
  else
    SendMessageW(hwnd, WM_PAINT, 0, 0);
#elif defined(__APPLE__)
  for (NSWindow* window in [NSApp windows]) {
    // AppKit may still list windows that have closed.
    if (!window.visible || ![window.title isEqualToString:@(kTitle)]) continue;
    if (in == In::kResize) {
      [window setContentSize:NSMakeSize(420, 320)];
    } else {
      NSView* view = window.contentView;
      NSBitmapImageRep* rep =
          [view bitmapImageRepForCachingDisplayInRect:view.bounds];
      [view cacheDisplayInRect:view.bounds toBitmapImageRep:rep];
    }
    return;
  }
#else
  (void)in;
#endif
}

class Runner {
 public:
  // Called by a repeating timer. Ends the process after the last case.
  void tick() {
    ++ticks_;
    if (!window_) {
      if (index_ == kCaseCount) finish();
      g_progress = {};
      ticks_ = 0;
      window_ = new TestWindow(kCases[index_]);
      window_->show();
      return;
    }
    if (!g_progress.acted) {
      if (ticks_ % 20 == 0) provoke(kCases[index_].in);
      const bool paint = kCases[index_].in == In::kPaint;
      if (ticks_ < (paint ? 300 : 100)) return;
      if (paint) {
        report("FAIL (never painted)");
        ++failures_;
      } else {
        report("skipped (no resize here)");
      }
      next();
      return;
    }
    // Let the backend run on for a while.
    if (settled_++ < 20) return;
    if (kCases[index_].action == Do::kReplaceWindow && g_progress.paints < 2) {
      // The new window has to be alive.
      provoke(In::kPaint);
      if (ticks_ < 300) return;
    }
    if (paints_expected()) {
      report("ok");
    } else {
      printf("  %d paints\n", g_progress.paints);
      report("FAIL");
      ++failures_;
    }
    next();
  }

 private:
  bool paints_expected() const {
    const Case& test = kCases[index_];
    if (test.action == Do::kReplaceWindow) return g_progress.paints >= 2;
    // A window may be painted before its first resize.
    return test.in == In::kResize || g_progress.paints == 1;
  }

  void report(const char* result) {
    printf("%s: %s\n", kCases[index_].name, result);
    fflush(stdout);
  }

  void next() {
    if (!g_progress.delegate_deleted) delete window_;
    window_ = nullptr;
    settled_ = 0;
    ++index_;
  }

  [[noreturn]] void finish() {
    printf(failures_ ? "%d failed\n" : "all passed\n", failures_);
    fflush(stdout);
    std::_Exit(failures_ ? 1 : 0);
  }

  TestWindow* window_ = nullptr;
  int index_ = 0;
  int ticks_ = 0;
  int settled_ = 0;
  int failures_ = 0;
};

// Keeps the app running while the test windows come and go.
struct Keeper final : kumiko::WindowDelegate {
  void on_paint(kumiko::Canvas&) override {}
};

}  // namespace

int main() {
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
  // Only Runner::finish() reports success. AppKit may exit(0) by itself.
  std::atexit([] {
    printf("FAIL: the app quit before the last case\n");
    fflush(stdout);
    std::_Exit(1);
  });
  Runner runner;
  kumiko::set_timer(
      std::chrono::milliseconds(10), [&] { runner.tick(); }, true);
  return kumiko::run();
}
