// Checks that macOS application termination asks windows to close without
// actually terminating the test process.

#import <Cocoa/Cocoa.h>

#include <chrono>
#include <cstdio>
#include <memory>
#include <string>

#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/ui/dialog.h"
#include "kumikokit/ui/view.h"
#include "kumikokit/ui/widget.h"
#include "kumikokit/window.h"

namespace {

int g_failures = 0;

#define CHECK(cond)                                              \
  do {                                                           \
    if (!(cond)) {                                               \
      ++g_failures;                                              \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                            \
  } while (0)

void pump_posted() {
  for (int i = 0; i < 8; ++i) {
    kumiko::detail::pump_loop_for_test(
        std::chrono::steady_clock::now());
  }
}

NSWindow* find_window(const char* title) {
  NSString* wanted = [NSString stringWithUTF8String:title];
  for (NSWindow* candidate in [NSApp windows]) {
    if (candidate.visible &&
        [[candidate title] isEqualToString:wanted])
      return candidate;
  }
  return nil;
}

std::unique_ptr<kumiko::Widget> make_widget(const char* title) {
  kumiko::WindowDesc desc;
  desc.title = title;
  desc.width = 300;
  desc.height = 200;
  auto widget = kumiko::Widget::create(desc);
  if (widget) widget->show();
  return widget;
}

NSApplicationTerminateReply call_should_terminate() {
  id delegate = [NSApp delegate];
  CHECK([delegate respondsToSelector:@selector(applicationShouldTerminate:)]);
  if (![delegate respondsToSelector:@selector(applicationShouldTerminate:)])
    return NSTerminateCancel;
  return [(id<NSApplicationDelegate>)delegate applicationShouldTerminate:NSApp];
}

class RefusingWindowDelegate final : public kumiko::WindowDelegate {
 public:
  void on_paint(kumiko::Canvas&) override {}
  bool on_close_requested() override {
    ++close_requests;
    return allow;
  }

  bool allow = false;
  int close_requests = 0;
};

template <typename Ptr>
void drop_if_closed(Ptr& ptr, const char* title) {
  if (!ptr) return;
  if (find_window(title) == nil)
    ptr.reset();
  else
    (void)ptr.release();
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  @autoreleasepool {
    auto first = make_widget("kk quit first");
    if (!first) {
      std::printf("no display, skipped\n");
      return 77;
    }
    int first_calls = 0;
    int first_closes = 0;
    first->set_on_close([&] { ++first_closes; });
    first->set_on_close_request([&] {
      ++first_calls;
      return false;
    });

    // User Quit asks an open window and stops when it refuses.
    CHECK(call_should_terminate() == NSTerminateCancel);
    pump_posted();
    CHECK(first_calls == 1);
    CHECK(first_closes == 0);
    CHECK(find_window("kk quit first") != nil);

    // Accepting after a refusal closes the window and calls on_close once.
    first->set_on_close_request([&] {
      ++first_calls;
      return true;
    });
    CHECK(call_should_terminate() == NSTerminateNow);
    pump_posted();
    CHECK(first_calls == 2);
    CHECK(first_closes == 1);
    CHECK(find_window("kk quit first") == nil);
    first->close();
    pump_posted();
    CHECK(first_closes == 1);
    drop_if_closed(first, "kk quit first");

    // A custom WindowDelegate keeps its veto through Quit too.
    {
      RefusingWindowDelegate delegate;
      kumiko::WindowDesc desc;
      desc.title = "kk quit delegate";
      desc.width = 300;
      desc.height = 200;
      auto window = kumiko::Window::create(desc, delegate);
      CHECK(window != nullptr);
      if (window) {
        window->show();
        CHECK(call_should_terminate() == NSTerminateCancel);
        CHECK(delegate.close_requests == 1);
        CHECK(find_window("kk quit delegate") != nil);
        delegate.allow = true;
        CHECK(call_should_terminate() == NSTerminateNow);
        CHECK(delegate.close_requests == 2);
        CHECK(find_window("kk quit delegate") == nil);
        drop_if_closed(window, "kk quit delegate");
      }
    }

    // Without a handler a window closes and on_close runs once.
    {
      auto widget = make_widget("kk quit no handler");
      CHECK(widget != nullptr);
      if (widget) {
        int closes = 0;
        widget->set_on_close([&] { ++closes; });
        CHECK(call_should_terminate() == NSTerminateNow);
        pump_posted();
        CHECK(closes == 1);
        CHECK(find_window("kk quit no handler") == nil);
        widget->close();
        pump_posted();
        CHECK(closes == 1);
        drop_if_closed(widget, "kk quit no handler");
      }
    }

    // With two windows, the agreeing one really closes before the other
    // refuses; the refused one stays open and the app keeps running.
    {
      auto a = make_widget("kk quit A");
      auto b = make_widget("kk quit B");
      CHECK(a != nullptr && b != nullptr);
      if (a && b) {
        int calls_a = 0;
        int calls_b = 0;
        int closes_a = 0;
        int closes_b = 0;
        a->set_on_close([&] { ++closes_a; });
        b->set_on_close([&] { ++closes_b; });
        a->set_on_close_request([&] {
          ++calls_a;
          return true;
        });
        b->set_on_close_request([&] {
          ++calls_b;
          return false;
        });
        CHECK(call_should_terminate() == NSTerminateCancel);
        pump_posted();
        CHECK(calls_a == 1 && calls_b == 1);
        CHECK(closes_a == 1 && closes_b == 0);
        CHECK(find_window("kk quit A") == nil);
        CHECK(find_window("kk quit B") != nil);
        b->set_on_close_request([&] {
          ++calls_b;
          return true;
        });
        CHECK(call_should_terminate() == NSTerminateNow);
        pump_posted();
        CHECK(calls_b == 2 && closes_b == 1 && closes_a == 1);
        CHECK(find_window("kk quit B") == nil);
        drop_if_closed(a, "kk quit A");
        drop_if_closed(b, "kk quit B");
      } else {
        if (a) (void)a.release();
        if (b) (void)b.release();
      }
    }

    // An open native confirm does not block Quit or close its owner without
    // asking. A handler that opens one during Quit also stays safe.
    {
      auto owner = make_widget("kk quit owner");
      CHECK(owner != nullptr);
      if (owner) {
        int owner_calls = 0;
        int owner_closes = 0;
        std::unique_ptr<kumiko::Widget> confirm;
        owner->set_on_close([&] { ++owner_closes; });
        owner->set_on_close_request([&] {
          ++owner_calls;
          if (!confirm) {
            kumiko::ConfirmOptions opts;
            opts.cancel_label = "Cancel";
            confirm = kumiko::show_native_confirm(
                *owner, "kk quit confirm", "Body", opts);
          }
          return false;
        });
        CHECK(call_should_terminate() == NSTerminateCancel);
        pump_posted();
        CHECK(owner_calls == 1 && owner_closes == 0);
        CHECK(find_window("kk quit owner") != nil);
        CHECK(confirm != nullptr);
        if (confirm) CHECK(find_window("kk quit confirm") != nil);

        owner->set_on_close_request([&] {
          ++owner_calls;
          return true;
        });
        CHECK(call_should_terminate() == NSTerminateNow);
        pump_posted();
        CHECK(owner_calls == 2 && owner_closes == 1);
        CHECK(find_window("kk quit owner") == nil);
        if (confirm) CHECK(find_window("kk quit confirm") == nil);
        drop_if_closed(owner, "kk quit owner");
        if (confirm) drop_if_closed(confirm, "kk quit confirm");
      }
    }

    if (g_failures == 0)
      std::printf("macos quit: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
  }
}
