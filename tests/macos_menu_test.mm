// Invokes native menu actions directly on the submenu of [NSApp mainMenu]
// and checks that a command may replace the menu bar or close its own window.

#import <Cocoa/Cocoa.h>

#include <chrono>
#include <cstdio>
#include <memory>
#include <utility>
#include <vector>

#include "kumikokit/app.h"
#include "kumikokit/menu.h"
#include "kumikokit/ui/widget.h"
#include "kumikokit/window.h"

namespace {

using namespace kumiko;
using kumiko::Point;
using kumiko::Rect;

int g_failures = 0;

#define CHECK(cond)                                             \
  do {                                                          \
    if (!(cond)) {                                              \
      ++g_failures;                                             \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                           \
  } while (0)

void pump_posted() {
  for (int i = 0; i < 8; ++i) {
    kumiko::detail::pump_loop_for_test(std::chrono::steady_clock::now());
  }
}

std::unique_ptr<Widget> make_widget(const char* title) {
  WindowDesc desc;
  desc.title = title;
  desc.width = 300;
  desc.height = 200;
  auto widget = Widget::create(desc);
  if (widget) widget->show();
  return widget;
}

std::vector<Menu> make_menu(int id, const char* label) {
  Menu menu;
  menu.title = "Test";
  MenuItem item;
  item.id = id;
  item.label = label;
  menu.add(std::move(item));
  return {std::move(menu)};
}

NSWindow* find_visible_window(const char* title) {
  NSString* wanted = [NSString stringWithUTF8String:title];
  for (NSWindow* candidate in [NSApp windows]) {
    if (candidate.visible && [[candidate title] isEqualToString:wanted])
      return candidate;
  }
  return nil;
}

void perform_first_menu_item() {
  NSMenu* bar = [NSApp mainMenu];
  NSMenu* submenu = nil;
  if (bar && [bar numberOfItems] > 1)
    submenu = [[bar itemAtIndex:1] submenu];
  CHECK(submenu != nil);
  if (submenu && [submenu numberOfItems] > 0)
    (void)[submenu performActionForItemAtIndex:0];
}

struct Marker {
  int value = 42;
};

void test_replace_menu_bar() {
  auto widget = make_widget("kk menu replace");
  CHECK(widget != nullptr);
  if (!widget) return;

  int next_calls = 0;
  int next_id = -1;
  auto owner = std::make_shared<Marker>();
  std::weak_ptr<Marker> weak = owner;
  Widget* raw = widget.get();
  raw->set_menu_bar(
      make_menu(101, "Replace"),
      [owner = std::move(owner), &weak, raw, &next_calls,
       &next_id](int id) {
        if (id != 101) return;
        std::weak_ptr<Marker>* check = &weak;
        raw->set_menu_bar(
            make_menu(202, "Next"),
            [&next_calls, &next_id](int command) {
              ++next_calls;
              next_id = command;
            });
        CHECK(!check->expired());
      });

  perform_first_menu_item();
  CHECK(weak.expired());
  CHECK(next_calls == 0);
  perform_first_menu_item();
  CHECK(next_calls == 1);
  CHECK(next_id == 202);
}

void test_close_own_window() {
  auto widget = make_widget("kk menu close");
  CHECK(widget != nullptr);
  if (!widget) return;

  int calls = 0;
  int closes = 0;
  widget->set_on_close([&closes] { ++closes; });
  Widget* raw = widget.get();
  raw->set_menu_bar(
      make_menu(303, "Close"),
      [raw, &calls](int id) {
        if (id != 303) return;
        ++calls;
        raw->close();
      });

  perform_first_menu_item();
  CHECK(calls == 1);
  CHECK(find_visible_window("kk menu close") == nil);
  pump_posted();
  CHECK(closes == 1);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  @autoreleasepool {
    auto keeper = make_widget("kk menu keeper");
    if (!keeper) {
      std::printf("no display, skipped\n");
      return 77;
    }

    test_replace_menu_bar();
    test_close_own_window();

    // Avoid AppKit terminating the process during widget teardown outside
    // a running event loop; the process exits immediately afterwards.
    (void)keeper.release();
    if (g_failures == 0)
      std::printf("macos menu: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
  }
}
