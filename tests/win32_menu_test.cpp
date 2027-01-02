// Sends WM_COMMAND directly to a real window with a native menu bar and
// checks that a command may replace the menu bar or close its own window.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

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

constexpr int kSkipped = 77;

int g_failures = 0;

#define CHECK(cond)                                             \
  do {                                                          \
    if (!(cond)) {                                              \
      ++g_failures;                                             \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                           \
  } while (0)

void pump_posted() {
  for (int i = 0; i < 4; ++i) {
    kumiko::detail::pump_loop_for_test(std::chrono::steady_clock::now());
  }
}

std::unique_ptr<kumiko::Widget> make_widget(const char* title) {
  kumiko::WindowDesc desc;
  desc.title = title;
  desc.width = 300;
  desc.height = 200;
  return kumiko::Widget::create(desc);
}

std::vector<kumiko::Menu> make_menu(int id, const char* label) {
  kumiko::Menu menu;
  menu.title = "Test";
  kumiko::MenuItem item;
  item.id = id;
  item.label = label;
  menu.add(std::move(item));
  return {std::move(menu)};
}

HWND hwnd_of(kumiko::Widget& widget) {
  if (!widget.window()) return nullptr;
  return reinterpret_cast<HWND>(widget.window()->native_handle());
}

void send_command(HWND hwnd, int id) {
  SendMessageW(hwnd, WM_COMMAND, MAKEWPARAM(id, 0), 0);
}

struct Marker {
  int value = 42;
};

void test_replace_menu_bar() {
  auto widget = make_widget("kk menu replace");
  CHECK(widget != nullptr);
  if (!widget) return;
  HWND hwnd = hwnd_of(*widget);
  CHECK(hwnd != nullptr);
  if (!hwnd) return;

  int next_calls = 0;
  int next_id = -1;
  auto owner = std::make_shared<Marker>();
  std::weak_ptr<Marker> weak = owner;
  kumiko::Widget* raw = widget.get();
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

  send_command(hwnd, 101);
  CHECK(weak.expired());
  CHECK(next_calls == 0);
  send_command(hwnd, 202);
  CHECK(next_calls == 1);
  CHECK(next_id == 202);
}

void test_close_own_window() {
  auto widget = make_widget("kk menu close");
  CHECK(widget != nullptr);
  if (!widget) return;
  HWND hwnd = hwnd_of(*widget);
  CHECK(hwnd != nullptr);
  if (!hwnd) return;

  int calls = 0;
  int closes = 0;
  widget->set_on_close([&closes] { ++closes; });
  kumiko::Widget* raw = widget.get();
  raw->set_menu_bar(
      make_menu(303, "Close"),
      [raw, &calls](int id) {
        if (id != 303) return;
        ++calls;
        raw->close();
      });

  send_command(hwnd, 303);
  CHECK(calls == 1);
  CHECK(!IsWindow(hwnd));
  pump_posted();
  CHECK(closes == 1);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  using namespace kumiko;

  auto keeper = make_widget("kk menu keeper");
  if (!keeper) {
    std::printf("no display, skipped\n");
    return kSkipped;
  }
  keeper->show();

  test_replace_menu_bar();
  test_close_own_window();

  if (g_failures == 0)
    std::printf("win32 menu: all checks passed\n");
  return g_failures == 0 ? 0 : 1;
}
