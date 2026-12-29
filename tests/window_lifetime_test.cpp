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
#elif defined(KUMIKOKIT_TEST_XCB)
#include <xcb/xcb.h>
#endif

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/ui/widget.h"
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
int g_close_failures = 0;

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
    const int failures = failures_ + g_close_failures;
    printf(failures ? "%d failed\n" : "all passed\n", failures);
    fflush(stdout);
    std::_Exit(failures ? 1 : 0);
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

bool provoke_widget_close(kumiko::Widget* widget, const char* title) {
#if defined(_WIN32)
  if (!widget || !widget->window()) return false;
  HWND hwnd = reinterpret_cast<HWND>(widget->window()->native_handle());
  if (!hwnd) return false;
  SendMessageW(hwnd, WM_CLOSE, 0, 0);
  return true;
#elif defined(__APPLE__)
  (void)widget;
  NSString* wanted = [NSString stringWithUTF8String:title];
  for (NSWindow* window in [NSApp windows]) {
    if (!window.visible || ![[window title] isEqualToString:wanted]) continue;
    [window performClose:nil];
    return true;
  }
  return false;
#elif defined(KUMIKOKIT_TEST_XCB)
  if (!widget || !widget->window()) return false;
  const xcb_window_t target =
      static_cast<xcb_window_t>(widget->window()->native_handle());
  if (target == 0) return false;
  xcb_connection_t* conn = xcb_connect(nullptr, nullptr);
  if (!conn || xcb_connection_has_error(conn)) {
    if (conn) xcb_disconnect(conn);
    return false;
  }
  auto intern = [conn](const char* name) -> xcb_atom_t {
    xcb_intern_atom_cookie_t cookie = xcb_intern_atom(
        conn, 0, static_cast<uint16_t>(std::strlen(name)), name);
    xcb_intern_atom_reply_t* reply =
        xcb_intern_atom_reply(conn, cookie, nullptr);
    const xcb_atom_t atom = reply ? reply->atom : XCB_ATOM_NONE;
    std::free(reply);
    return atom;
  };
  const xcb_atom_t protocols = intern("WM_PROTOCOLS");
  const xcb_atom_t delete_window = intern("WM_DELETE_WINDOW");
  bool sent = false;
  if (protocols != XCB_ATOM_NONE && delete_window != XCB_ATOM_NONE) {
    xcb_client_message_event_t event{};
    event.response_type = XCB_CLIENT_MESSAGE;
    event.format = 32;
    event.window = target;
    event.type = protocols;
    event.data.data32[0] = delete_window;
    event.data.data32[1] = XCB_CURRENT_TIME;
    xcb_send_event(conn, 0, target, XCB_EVENT_MASK_NO_EVENT,
                   reinterpret_cast<const char*>(&event));
    // Round trip before disconnecting so the request reaches the server.
    std::free(
        xcb_get_input_focus_reply(conn, xcb_get_input_focus(conn), nullptr));
    sent = true;
  }
  xcb_disconnect(conn);
  return sent;
#else
  (void)widget;
  (void)title;
  return false;
#endif
}

// Exercises the close-request path through real window close events.
class CloseRunner {
 public:
  bool done() const { return phase_ == Phase::kDone; }

  void tick() {
    ++ticks_;
    switch (phase_) {
      case Phase::kCreateRefuse:
        start_refuse();
        break;
      case Phase::kReadyRefuse:
        if (ticks_ < 8) return;
        if (!provoke_widget_close(widget_.get(), kRefuseTitle)) {
          report("skipped (no close request)");
          widget_.reset();
          next(Phase::kCreateSelfClose);
          return;
        }
        phase_ = Phase::kRefused;
        ticks_ = 0;
        return;
      case Phase::kRefused:
        if (refuse_calls_ >= 1) {
          if (refuse_closes_ != 0) fail("refused close called on_close");
          refuse_allow_ = true;
          if (!provoke_widget_close(widget_.get(), kRefuseTitle)) {
            fail("second close request was not delivered");
            next(Phase::kCreateSelfClose);
            return;
          }
          phase_ = Phase::kAccepted;
          ticks_ = 0;
          return;
        }
        if (ticks_ > 150) {
          fail("close request was not delivered");
          next(Phase::kCreateSelfClose);
        }
        return;
      case Phase::kAccepted:
        if (refuse_calls_ >= 2 && refuse_closes_ >= 1) {
          if (refuse_calls_ != 2) fail("close handler was asked wrong count");
          report("ok");
          widget_.reset();
          next(Phase::kCreateSelfClose);
          return;
        }
        if (ticks_ > 150) {
          fail("accepted close did not close the window");
          next(Phase::kCreateSelfClose);
        }
        return;
      case Phase::kCreateSelfClose:
        start_self_close();
        break;
      case Phase::kReadySelfClose:
        if (ticks_ < 8) return;
        if (!provoke_widget_close(widget_.get(), kSelfTitle)) {
          report("skipped (no close request)");
          widget_.reset();
          next(Phase::kCreateDelete);
          return;
        }
        phase_ = Phase::kSelfClosed;
        ticks_ = 0;
        return;
      case Phase::kSelfClosed:
        if (self_calls_ >= 1 && self_closes_ >= 1) {
          if (self_calls_ != 1 || self_closes_ != 1)
            fail("self-close handler ran wrong count");
          report("ok");
          widget_.reset();
          next(Phase::kCreateDelete);
          return;
        }
        if (ticks_ > 150) {
          fail("self-close handler did not close the window");
          next(Phase::kCreateDelete);
        }
        return;
      case Phase::kCreateDelete:
        start_delete();
        break;
      case Phase::kReadyDelete:
        if (ticks_ < 8) return;
        if (!provoke_widget_close(widget_.get(), kDeleteTitle)) {
          report("skipped (no close request)");
          widget_.reset();
          next(Phase::kDone);
          return;
        }
        phase_ = Phase::kDeleted;
        ticks_ = 0;
        return;
      case Phase::kDeleted:
        if (delete_calls_ >= 1 && widget_ == nullptr) {
          if (delete_calls_ != 1) fail("delete handler ran wrong count");
          report("ok");
          next(Phase::kDone);
          return;
        }
        if (ticks_ > 150) {
          fail("delete handler did not delete the Widget");
          next(Phase::kDone);
        }
        return;
      case Phase::kDone:
        return;
    }
  }

 private:
  enum class Phase {
    kCreateRefuse,
    kReadyRefuse,
    kRefused,
    kAccepted,
    kCreateSelfClose,
    kReadySelfClose,
    kSelfClosed,
    kCreateDelete,
    kReadyDelete,
    kDeleted,
    kDone,
  };
  static constexpr const char* kRefuseTitle = "kk close refuse";
  static constexpr const char* kSelfTitle = "kk close self";
  static constexpr const char* kDeleteTitle = "kk close delete";

  std::unique_ptr<kumiko::Widget> make_widget(const char* title) {
    kumiko::WindowDesc desc;
    desc.title = title;
    desc.width = 300;
    desc.height = 200;
    auto widget = kumiko::Widget::create(desc);
    if (widget) widget->show();
    return widget;
  }

  const char* current_name() const {
    switch (phase_) {
      case Phase::kCreateRefuse:
      case Phase::kReadyRefuse:
      case Phase::kRefused:
      case Phase::kAccepted: return "refuse then accept";
      case Phase::kCreateSelfClose:
      case Phase::kReadySelfClose:
      case Phase::kSelfClosed: return "handler closes window";
      case Phase::kCreateDelete:
      case Phase::kReadyDelete:
      case Phase::kDeleted: return "handler deletes Widget";
      case Phase::kDone: return "";
    }
    return "";
  }

  void report(const char* result) {
    printf("native close %s: %s\n", current_name(), result);
    fflush(stdout);
  }

  void fail(const char* what) {
    ++g_close_failures;
    printf("FAIL native close %s: %s\n", current_name(), what);
    fflush(stdout);
  }

  void next(Phase phase) {
    phase_ = phase;
    ticks_ = 0;
  }

  void start_refuse() {
    widget_ = make_widget(kRefuseTitle);
    if (!widget_) {
      report("skipped (no display)");
      next(Phase::kCreateSelfClose);
      return;
    }
    refuse_calls_ = 0;
    refuse_closes_ = 0;
    refuse_allow_ = false;
    widget_->set_on_close([this] { ++refuse_closes_; });
    widget_->set_on_close_request([this] {
      ++refuse_calls_;
      return refuse_allow_;
    });
    phase_ = Phase::kReadyRefuse;
    ticks_ = 0;
  }

  void start_self_close() {
    widget_ = make_widget(kSelfTitle);
    if (!widget_) {
      report("skipped (no display)");
      next(Phase::kCreateDelete);
      return;
    }
    self_calls_ = 0;
    self_closes_ = 0;
    widget_->set_on_close([this] { ++self_closes_; });
    widget_->set_on_close_request([this] {
      ++self_calls_;
      widget_->close();
      return true;
    });
    phase_ = Phase::kReadySelfClose;
    ticks_ = 0;
  }

  void start_delete() {
    widget_ = make_widget(kDeleteTitle);
    if (!widget_) {
      report("skipped (no display)");
      next(Phase::kDone);
      return;
    }
    delete_calls_ = 0;
    widget_->set_on_close_request([this] {
      ++delete_calls_;
      widget_.reset();
      return true;
    });
    phase_ = Phase::kReadyDelete;
    ticks_ = 0;
  }

  Phase phase_ = Phase::kCreateRefuse;
  int ticks_ = 0;
  int refuse_calls_ = 0;
  int refuse_closes_ = 0;
  bool refuse_allow_ = false;
  int self_calls_ = 0;
  int self_closes_ = 0;
  int delete_calls_ = 0;
  std::unique_ptr<kumiko::Widget> widget_;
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
  CloseRunner close_runner;
  Runner runner;
  kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        if (!close_runner.done()) {
          close_runner.tick();
          return;
        }
        runner.tick();
      },
      true);
  return kumiko::run();
}
