// Native Haiku drag-and-drop coverage: refs and text helpers without a
// window, then MouseMoved drag messages through the window thread and the
// test hook feeding the same dropped-message handler MessageReceived uses.
// Covers files with spaces, percent signs and non-Latin names, text without
// a NUL, both offered, refusal, leaving, menu-bar coordinates, failed reads,
// window closure during enter and drop, and a second drag afterwards.

#include <Application.h>
#include <Entry.h>
#include <Input.h>
#include <Message.h>
#include <Messenger.h>
#include <OS.h>
#include <Path.h>
#include <Point.h>
#include <View.h>
#include <Window.h>

#include <limits.h>
#include <stdlib.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "core/drop_utils.h"
#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/drop.h"
#include "kumikokit/events.h"
#include "kumikokit/ui/view.h"
#include "kumikokit/ui/widget.h"
#include "kumikokit/window.h"
#include "platform/haiku/haiku_drop.h"
#include "platform/haiku/haiku_drop_hooks.h"

namespace {

using namespace kumiko;

constexpr int kSkipped = 77;
std::atomic<int> g_failures{0};

#define CHECK(cond)                                               \
  do {                                                            \
    if (!(cond)) {                                                \
      g_failures.fetch_add(1);                                    \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                             \
  } while (0)

struct Event {
  std::string view;
  std::string action;
  Point position;
  bool files = false;
  bool text = false;
  DropKind kind = DropKind::None;
  std::vector<std::string> dropped_files;
  std::string dropped_text;
};

std::mutex g_mutex;
std::condition_variable g_cv;
std::vector<Event> g_log;
std::vector<MouseKind> g_mouse;
int g_paints = 0;

void notify() { g_cv.notify_all(); }

class DropView final : public View {
 public:
  DropView(std::string view_name) : name(std::move(view_name)) {}

  std::string name;
  DropKind accept = DropKind::None;
  bool record_mouse = false;
  std::function<void()> on_enter_action;
  std::function<void()> on_drop_action;

  DropKind accepts_drop(const DragInfo&) const override { return accept; }

  void on_paint(Canvas&) override {
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_paints;
    notify();
  }

  bool on_mouse(const MouseEvent& e) override {
    if (!record_mouse) return false;
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      g_mouse.push_back(e.kind);
    }
    notify();
    return false;
  }

  void on_drag_enter(const DragInfo& info) override {
    record("enter", info);
    if (on_enter_action) on_enter_action();
  }

  void on_drag_move(const DragInfo& info) override { record("move", info); }

  void on_drag_leave() override {
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      Event event;
      event.view = name;
      event.action = "leave";
      g_log.push_back(std::move(event));
    }
    notify();
  }

  void on_drop(const DropEvent& drop) override {
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      Event event;
      event.view = name;
      event.action = "drop";
      event.position = drop.position;
      event.kind = drop.kind;
      event.dropped_files = drop.files;
      event.dropped_text = drop.text;
      g_log.push_back(std::move(event));
    }
    notify();
    if (on_drop_action) on_drop_action();
  }

 private:
  void record(const char* action, const DragInfo& info) {
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      Event event;
      event.view = name;
      event.action = action;
      event.position = info.position;
      event.files = info.files;
      event.text = info.text;
      g_log.push_back(std::move(event));
    }
    notify();
  }
};

class RawDelegate final : public WindowDelegate {
 public:
  void on_paint(Canvas&) override {}
  DropKind on_drag(const DragInfo& info) override {
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      last_x.store(info.position.x);
      last_y.store(info.position.y);
      drag_calls.fetch_add(1);
    }
    notify();
    if (info.position.x > 250.0f) return DropKind::None;
    return DropKind::Files;
  }
  void on_drag_leave() override {
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      leaves.fetch_add(1);
    }
    notify();
  }
  void on_drop(const DropEvent& event) override {
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      dropped = event;
      drops.fetch_add(1);
    }
    notify();
  }

  DropEvent dropped_snapshot() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return dropped;
  }

  std::atomic<float> last_x{0};
  std::atomic<float> last_y{0};
  std::atomic<int> drag_calls{0};
  std::atomic<int> leaves{0};
  std::atomic<int> drops{0};
  DropEvent dropped;
};

std::string sequence(const std::vector<Event>& log) {
  std::string out;
  for (const Event& event : log) {
    if (!out.empty()) out += ",";
    out += event.action;
  }
  return out;
}

bool near(float a, float b, float tolerance = 0.05f) {
  return std::fabs(a - b) <= tolerance;
}

bool event_at(const Event& event, const char* action, float x, float y) {
  return event.action == action && near(event.position.x, x) &&
         near(event.position.y, y);
}

template <typename F>
bool wait_log(F done, std::chrono::milliseconds timeout =
                                 std::chrono::milliseconds(4000)) {
  std::unique_lock<std::mutex> lock(g_mutex);
  return g_cv.wait_for(lock, timeout,
                       [&] { return done(g_log); });
}

template <typename F>
bool wait_mouse(F done, std::chrono::milliseconds timeout =
                                   std::chrono::milliseconds(4000)) {
  std::unique_lock<std::mutex> lock(g_mutex);
  return g_cv.wait_for(lock, timeout,
                       [&] { return done(g_mouse); });
}

bool wait_paints(int count, std::chrono::milliseconds timeout =
                                 std::chrono::milliseconds(5000)) {
  std::unique_lock<std::mutex> lock(g_mutex);
  return g_cv.wait_for(lock, timeout, [&] { return g_paints >= count; });
}

std::vector<Event> log_snapshot() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_log;
}

std::vector<MouseKind> mouse_snapshot() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_mouse;
}

void clear_log() {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_log.clear();
}

void clear_mouse() {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_mouse.clear();
}

template <typename F>
auto ask(F fn) {
  using T = decltype(fn());
  std::promise<T> promise;
  auto future = promise.get_future();
  post_to_ui([&promise, fn = std::move(fn)]() mutable {
    if constexpr (std::is_void_v<T>) {
      fn();
      promise.set_value();
    } else {
      promise.set_value(fn());
    }
  });
  return future.get();
}

void block_ui_during(const std::function<void()>& during) {
  std::promise<void> started;
  std::promise<void> release;
  auto started_future = started.get_future();
  auto release_future = release.get_future().share();
  post_to_ui([&started, release_future] {
    started.set_value();
    release_future.wait();
  });
  started_future.wait();
  during();
  release.set_value();
  ask([] {});
}

bool device_mouse(uint32 what, BPoint screen, int32 buttons) {
  const port_id port = find_port("input server target");
  if (port < 0) return false;
  BMessage msg(what);
  msg.AddInt64("when", system_time());
  msg.AddPoint("where", screen);
  msg.AddInt32("buttons", buttons);
  msg.AddInt32("modifiers", 0);
  std::vector<char> bytes(static_cast<size_t>(msg.FlattenedSize()));
  if (msg.Flatten(bytes.data(), static_cast<ssize_t>(bytes.size())) != B_OK)
    return false;
  return write_port_etc(port, 0, bytes.data(), bytes.size(),
                        B_RELATIVE_TIMEOUT, 1000000) == B_OK;
}

BWindow* find_window(const char* title) {
  if (!be_app) return nullptr;
  for (int32 i = 0; BWindow* window = be_app->WindowAt(i); ++i) {
    if (window->Title() && std::strcmp(window->Title(), title) == 0)
      return window;
  }
  return nullptr;
}

std::unique_ptr<Widget> make_widget(const char* title, DropView** out_view,
                                    const char* view_name) {
  WindowDesc desc;
  desc.title = title;
  desc.width = 360;
  desc.height = 240;
  auto widget = Widget::create(desc);
  if (!widget) return nullptr;
  auto view = std::make_unique<DropView>(view_name);
  view->set_bounds({10, 20, 240, 180});
  DropView* raw = widget->root().add_child(std::move(view));
  if (out_view) *out_view = raw;
  return widget;
}

bool send_hover(const char* title, const BMessage& drag, float x, float y,
                uint32 transit) {
  BWindow* window = find_window(title);
  if (!window) return false;
  BView* content = nullptr;
  if (window->Lock()) {
    content = window->FindView("kumikokit_content");
    window->Unlock();
  }
  if (!content) return false;
  BMessage moved(B_MOUSE_MOVED);
  moved.AddPoint("be:view_where", BPoint(x, y));
  moved.AddInt32("be:transit", static_cast<int32>(transit));
  moved.AddMessage("be:drag_message", &drag);
  return BMessenger(content).SendMessage(&moved) == B_OK;
}

bool send_hover_now(const char* title, const BMessage& drag, float x, float y,
                    uint32 transit) {
  BWindow* window = find_window(title);
  if (!window || !window->Lock()) return false;
  BView* content = window->FindView("kumikokit_content");
  const bool sent = content != nullptr;
  if (content) {
    kumiko::detail::haiku_mouse_moved_for_test(
        content, BPoint(x, y), transit, &drag);
  }
  window->Unlock();
  return sent;
}

bool send_drop(const char* title, const BMessage& message, float x, float y) {
  BWindow* window = find_window(title);
  if (!window) return false;
  if (!window->Lock()) return false;
  BView* content = window->FindView("kumikokit_content");
  bool handled = false;
  if (content) {
    const BPoint screen = content->ConvertToScreen(BPoint(x, y));
    handled = kumiko::detail::haiku_drop_message_for_test(content, &message,
                                                         screen);
  }
  window->Unlock();
  return handled;
}

BMessage make_file_drag(const std::vector<entry_ref>& refs) {
  BMessage message(B_SIMPLE_DATA);
  for (const entry_ref& ref : refs)
    message.AddRef("refs", &ref);
  return message;
}

BMessage make_both_drag(const std::vector<entry_ref>& refs,
                        const std::string& text) {
  BMessage message = make_file_drag(refs);
  message.AddData("text/plain", B_MIME_TYPE, text.data(),
                  static_cast<ssize_t>(text.size()));
  return message;
}

BMessage make_text_drag(const std::string& text) {
  BMessage message(B_MIME_DATA);
  message.AddData("text/plain", B_MIME_TYPE, text.data(),
                  static_cast<ssize_t>(text.size()));
  return message;
}

std::vector<std::string> expected_paths() {
  return {"two words.txt", "100%.txt", "caf\xC3\xA9 \xE6\x97\xA5\xE6\x9C"
          "\xAC\xE8\xAA\x9E %.txt"};
}

void test_helpers(const std::filesystem::path& base,
                  const std::vector<entry_ref>& refs,
                  const entry_ref& stale) {
  const std::vector<std::string> names = expected_paths();
  BMessage files = make_file_drag(refs);
  files.AddRef("refs", &stale);
  const std::vector<std::string> got = haiku_drop::files_from_message(files);
  CHECK(got.size() == names.size());
  if (got.size() == names.size()) {
    for (size_t i = 0; i < names.size(); ++i) {
      const std::string expected = (base / names[i]).string();
      CHECK(got[i] == expected);
    }
  }
  CHECK(haiku_drop::message_has_files(files));
  CHECK(!haiku_drop::message_has_text(files));
  CHECK(haiku_drop::files_from_message(BMessage(B_SIMPLE_DATA)).empty());

  const char* text_utf8 =
      "h\xC3\xA9llo \xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82 "
      "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E";
  BMessage text = make_text_drag(text_utf8);
  std::string out;
  CHECK(haiku_drop::message_has_text(text));
  CHECK(!haiku_drop::message_has_files(text));
  CHECK(haiku_drop::text_from_message(text, out));
  CHECK(out == text_utf8);
  BMessage invalid = make_text_drag(std::string("a\xFF") + "b");
  CHECK(haiku_drop::text_from_message(invalid, out));
  CHECK(out == std::string("a\xEF\xBF\xBD") + "b");
}

void drive(const std::filesystem::path& base,
           const std::vector<entry_ref>& refs, const entry_ref& stale_ref,
           const std::vector<std::string>& names, Widget* main_widget,
           DropView* main_view, RawDelegate* raw) {
  if (!wait_paints(3)) {
    CHECK(false && "windows painted before driving drops");
    quit();
    return;
  }
  const char* main_title = "kk haiku drop main";
  const char* enter_title = "kk haiku drop enter close";
  const char* drop_title = "kk haiku drop drop close";
  const char* raw_title = "kk haiku drop raw";
  CHECK(find_window(main_title) != nullptr);
  CHECK(find_window(enter_title) != nullptr);
  CHECK(find_window(drop_title) != nullptr);
  CHECK(find_window(raw_title) != nullptr);

  BPoint saved_pointer;
  uint32 saved_buttons = 0;
  get_mouse(&saved_pointer, &saved_buttons);
  bool input_mouse = false;
  {
    BWindow* window = find_window(main_title);
    BPoint inside;
    if (window && window->Lock()) {
      window->Activate();
      if (BView* content = window->FindView("kumikokit_content"))
        inside = content->ConvertToScreen(BPoint(60, 60));
      window->Unlock();
      input_mouse = device_mouse(B_MOUSE_MOVED, inside, 0);
      if (input_mouse) {
        wait_mouse([](const std::vector<MouseKind>& m) {
          return !m.empty();
        }, std::chrono::milliseconds(1000));
        ask([] {});
        clear_mouse();
      }
    }
    if (!input_mouse)
      std::printf("no input port, mouse drag check skipped\n");
  }

  const std::string text_utf8 =
      "h\xC3\xA9llo \xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82 "
      "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E";
  const BMessage files = make_file_drag(refs);

  // Menu bar: content coordinates below it map back to the same view point.
  // Hover enter, merged moves, and exit without a drop still deliver mouse
  // events alongside the drag events.
  clear_log();
  clear_mouse();
  CHECK(send_hover(main_title, files, 60, 60, B_ENTERED_VIEW));
  CHECK(wait_log([](const std::vector<Event>& log) {
    return log.size() == 1 && log[0].action == "enter";
  }));
  {
    const auto log = log_snapshot();
    if (log.size() == 1) {
      CHECK(event_at(log[0], "enter", 50, 40));
      CHECK(log[0].files && !log[0].text);
    }
    if (input_mouse) {
      const auto mouse = mouse_snapshot();
      CHECK(mouse.size() == 1 && mouse[0] == MouseKind::Move);
    }
  }
  clear_log();
  clear_mouse();
  block_ui_during([&] {
    CHECK(send_hover_now(main_title, files, 80, 90, B_INSIDE_VIEW));
    CHECK(send_hover_now(main_title, files, 100, 110, B_INSIDE_VIEW));
    CHECK(send_hover_now(main_title, files, 120, 130, B_INSIDE_VIEW));
  });
  CHECK(wait_log([](const std::vector<Event>& log) {
    return log.size() == 1 && log[0].action == "move";
  }));
  {
    const auto log = log_snapshot();
    CHECK(sequence(log) == "move");
    if (log.size() == 1) CHECK(event_at(log[0], "move", 110, 110));
    if (input_mouse) {
      const auto mouse = mouse_snapshot();
      CHECK(mouse.size() == 1 && mouse[0] == MouseKind::Move);
    }
  }
  clear_log();
  clear_mouse();
  CHECK(send_hover_now(main_title, files, 80, 90, B_EXITED_VIEW));
  CHECK(send_hover_now(main_title, files, 80, 90, B_EXITED_VIEW));
  ask([] {});
  CHECK(sequence(log_snapshot()) == "leave");
  if (input_mouse) {
    const auto mouse = mouse_snapshot();
    CHECK(!mouse.empty() && mouse.back() == MouseKind::Leave);
    device_mouse(B_MOUSE_MOVED, saved_pointer,
                 static_cast<int32>(saved_buttons));
  }

  // A dragged message with neither files nor text starts no drag.
  clear_log();
  BMessage empty_drag(B_SIMPLE_DATA);
  CHECK(send_hover_now(main_title, empty_drag, 60, 60, B_ENTERED_VIEW));
  CHECK(send_hover_now(main_title, empty_drag, 60, 60, B_EXITED_VIEW));
  ask([] {});
  CHECK(log_snapshot().empty());

  // Files dropped below the menu bar.
  clear_log();
  CHECK(send_drop(main_title, files, 60, 60));
  CHECK(wait_log([](const std::vector<Event>& log) {
    return !log.empty() && log.back().action == "drop";
  }));
  {
    const auto log = log_snapshot();
    if (!log.empty()) {
      const Event& drop = log.back();
      CHECK(drop.kind == DropKind::Files);
      CHECK(event_at(drop, "drop", 50, 40));
      std::vector<std::string> expected;
      for (const std::string& name : names)
        expected.push_back((base / name).string());
      CHECK(drop.dropped_files == expected);
    }
  }

  // Text without a trailing NUL.
  clear_log();
  ask([main_view] {
    main_view->accept = DropKind::Text;
    return 0;
  });
  const BMessage text = make_text_drag(text_utf8);
  CHECK(send_drop(main_title, text, 70, 80));
  CHECK(wait_log([](const std::vector<Event>& log) {
    return !log.empty() && log.back().action == "drop";
  }));
  {
    const auto log = log_snapshot();
    if (!log.empty()) {
      CHECK(log.back().kind == DropKind::Text);
      CHECK(log.back().dropped_text == text_utf8);
      CHECK(event_at(log.back(), "drop", 60, 60));
    }
  }

  // Both offered: the accepting view chooses; both flags are present.
  clear_log();
  ask([main_view] {
    main_view->accept = DropKind::Text;
    return 0;
  });
  const BMessage both = make_both_drag(refs, text_utf8);
  CHECK(send_hover(main_title, both, 60, 60, B_ENTERED_VIEW));
  CHECK(wait_log([](const std::vector<Event>& log) {
    return !log.empty() && log[0].action == "enter";
  }));
  {
    const auto log = log_snapshot();
    if (!log.empty()) CHECK(log[0].files && log[0].text);
  }
  clear_log();
  CHECK(send_drop(main_title, both, 60, 60));
  CHECK(wait_log([](const std::vector<Event>& log) {
    return !log.empty() && log.back().action == "drop";
  }));
  {
    const auto log = log_snapshot();
    if (!log.empty()) {
      CHECK(log.back().kind == DropKind::Text);
      CHECK(log.back().dropped_text == text_utf8);
    }
  }
  clear_log();
  ask([main_view] {
    main_view->accept = DropKind::Files;
    return 0;
  });
  CHECK(send_drop(main_title, both, 60, 60));
  CHECK(wait_log([](const std::vector<Event>& log) {
    return !log.empty() && log.back().action == "drop";
  }));
  {
    const auto log = log_snapshot();
    if (!log.empty()) {
      CHECK(log.back().kind == DropKind::Files);
      std::vector<std::string> expected;
      for (const std::string& name : names)
        expected.push_back((base / name).string());
      CHECK(log.back().dropped_files == expected);
    }
  }

  // Refused view and blocked input.
  clear_log();
  ask([main_view] {
    main_view->accept = DropKind::None;
    return 0;
  });
  CHECK(send_hover_now(main_title, files, 60, 60, B_ENTERED_VIEW));
  ask([] {});
  CHECK(log_snapshot().empty());
  clear_log();
  ask([main_view, main_widget] {
    main_view->accept = DropKind::Files;
    main_widget->set_input_blocked(true);
    return 0;
  });
  CHECK(send_hover_now(main_title, files, 60, 60, B_ENTERED_VIEW));
  ask([] {});
  CHECK(log_snapshot().empty());
  ask([main_widget] {
    main_widget->set_input_blocked(false);
    return 0;
  });
  ask([] {});

  // Failed read (a ref that no longer resolves) sends one leave.
  clear_log();
  BMessage missing(B_SIMPLE_DATA);
  missing.AddRef("refs", &stale_ref);
  CHECK(send_drop(main_title, missing, 60, 60));
  CHECK(wait_log([](const std::vector<Event>& log) {
    return sequence(log) == "enter,leave";
  }));
  {
    const auto log = log_snapshot();
    CHECK(sequence(log) == "enter,leave");
  }

  // An oversized text read sends one leave.
  clear_log();
  ask([main_view] {
    main_view->accept = DropKind::Text;
    return 0;
  });
  {
    BMessage huge(B_MIME_DATA);
    const std::string big(drop_detail::kMaxDropBytes + 1, 'a');
    huge.AddData("text/plain", B_MIME_TYPE, big.data(),
                 static_cast<ssize_t>(big.size()));
    CHECK(send_drop(main_title, huge, 60, 60));
    CHECK(wait_log([](const std::vector<Event>& log) {
      return sequence(log) == "enter,leave";
    }));
  }
  ask([main_view] {
    main_view->accept = DropKind::Files;
    return 0;
  });

  // An unrelated dropped message is not consumed.
  BMessage unrelated('KUTR');
  bool handled = true;
  {
    BWindow* window = find_window(main_title);
    if (window && window->Lock()) {
      BView* content = window->FindView("kumikokit_content");
      if (content) {
        const BPoint screen = content->ConvertToScreen(BPoint(60, 60));
        handled = kumiko::detail::haiku_drop_message_for_test(
            content, &unrelated, screen);
      }
      window->Unlock();
    }
  }
  CHECK(!handled);

  // A second drag afterwards works.
  clear_log();
  CHECK(send_hover(main_title, files, 60, 60, B_ENTERED_VIEW));
  CHECK(wait_log([](const std::vector<Event>& log) {
    return !log.empty() && log[0].action == "enter";
  }));
  clear_log();
  CHECK(send_drop(main_title, files, 60, 60));
  CHECK(wait_log([](const std::vector<Event>& log) {
    return !log.empty() && log.back().action == "drop";
  }));

  // Closing the window during on_drag_enter gives no leave.
  clear_log();
  const BMessage enter_files = make_file_drag(refs);
  CHECK(send_hover(enter_title, enter_files, 60, 60, B_ENTERED_VIEW));
  CHECK(wait_log([](const std::vector<Event>& log) {
    return log.size() >= 1 && log[0].action == "enter";
  }));
  ask([] {});
  {
    const auto log = log_snapshot();
    CHECK(sequence(log) == "enter");
  }
  CHECK(find_window(enter_title) == nullptr);

  // Deleting the window during on_drop delivers the drop and no leave.
  clear_log();
  const BMessage drop_files = make_file_drag(refs);
  CHECK(send_drop(drop_title, drop_files, 60, 60));
  CHECK(wait_log([](const std::vector<Event>& log) {
    return !log.empty() && log.back().action == "drop";
  }));
  {
    const auto log = log_snapshot();
    CHECK(sequence(log) == "enter,drop");
    if (!log.empty()) CHECK(log.back().kind == DropKind::Files);
  }

  // A raw WindowDelegate without hooks gets the X11 leave behavior.
  {
    raw->drag_calls.store(0);
    raw->leaves.store(0);
    raw->drops.store(0);
    CHECK(send_hover(raw_title, enter_files, 60, 60, B_ENTERED_VIEW));
    CHECK(wait_log([raw](const std::vector<Event>&) {
      return raw->drag_calls.load() >= 1;
    }));
    CHECK(raw->leaves.load() == 0);
    CHECK(send_hover_now(raw_title, enter_files, 60, 60, B_EXITED_VIEW));
    ask([] {});
    CHECK(raw->leaves.load() == 1);
    CHECK(send_hover_now(raw_title, enter_files, 60, 60, B_EXITED_VIEW));
    ask([] {});
    CHECK(raw->leaves.load() == 1);

    int before = raw->drag_calls.load();
    raw->leaves.store(0);
    raw->drops.store(0);
    CHECK(send_hover(raw_title, enter_files, 60, 60, B_ENTERED_VIEW));
    CHECK(wait_log([raw, before](const std::vector<Event>&) {
      return raw->drag_calls.load() > before;
    }));
    clear_log();
    CHECK(send_drop(raw_title, enter_files, 120, 100));
    CHECK(wait_log([raw](const std::vector<Event>&) {
      return raw->drops.load() >= 1;
    }));
    CHECK(raw->drops.load() == 1);
    CHECK(raw->leaves.load() == 0);
    {
      const DropEvent dropped = raw->dropped_snapshot();
      CHECK(dropped.kind == DropKind::Files);
      CHECK(near(dropped.position.x, 120.0f));
      CHECK(near(dropped.position.y, 100.0f));
      std::vector<std::string> expected;
      for (const std::string& name : names)
        expected.push_back((base / name).string());
      CHECK(dropped.files == expected);
    }

    before = raw->drag_calls.load();
    raw->leaves.store(0);
    raw->drops.store(0);
    CHECK(send_hover(raw_title, enter_files, 60, 60, B_ENTERED_VIEW));
    CHECK(wait_log([raw, before](const std::vector<Event>&) {
      return raw->drag_calls.load() > before;
    }));
    clear_log();
    CHECK(send_drop(raw_title, missing, 60, 60));
    CHECK(wait_log([raw](const std::vector<Event>&) {
      return raw->leaves.load() >= 1;
    }));
    CHECK(raw->leaves.load() == 1 && raw->drops.load() == 0);

    before = raw->drag_calls.load();
    raw->leaves.store(0);
    raw->drops.store(0);
    CHECK(send_hover(raw_title, enter_files, 60, 60, B_ENTERED_VIEW));
    CHECK(wait_log([raw, before](const std::vector<Event>&) {
      return raw->drag_calls.load() > before;
    }));
    clear_log();
    CHECK(send_drop(raw_title, enter_files, 300, 100));
    CHECK(wait_log([raw](const std::vector<Event>&) {
      return raw->leaves.load() >= 1;
    }));
    CHECK(raw->leaves.load() == 1 && raw->drops.load() == 0);

    before = raw->drag_calls.load();
    raw->leaves.store(0);
    raw->drops.store(0);
    CHECK(send_hover(raw_title, enter_files, 300, 100, B_ENTERED_VIEW));
    CHECK(wait_log([raw, before](const std::vector<Event>&) {
      return raw->drag_calls.load() > before;
    }));
    CHECK(raw->leaves.load() == 0);
    CHECK(send_hover_now(raw_title, enter_files, 300, 100, B_EXITED_VIEW));
    ask([] {});
    CHECK(raw->leaves.load() == 1 && raw->drops.load() == 0);
  }

  // The main window still accepts a drag after the closed windows.
  clear_log();
  CHECK(send_hover(main_title, files, 60, 60, B_ENTERED_VIEW));
  CHECK(wait_log([](const std::vector<Event>& log) {
    return !log.empty() && log[0].action == "enter";
  }));
  clear_log();
  CHECK(send_drop(main_title, files, 60, 60));
  CHECK(wait_log([](const std::vector<Event>& log) {
    return !log.empty() && log.back().action == "drop";
  }));

  quit();
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  alarm(60);

  const std::string non_latin =
      "caf\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E %.txt";
  std::filesystem::path base =
      std::filesystem::temp_directory_path() /
      ("kk-haiku-drop-" + std::to_string(static_cast<long>(getpid())));
  std::error_code ec;
  std::filesystem::create_directories(base, ec);
  char resolved[PATH_MAX];
  if (realpath(base.c_str(), resolved))
    base = std::filesystem::path(resolved);
  const std::vector<std::string> names = expected_paths();
  std::vector<entry_ref> refs;
  for (const std::string& name : names) {
    const std::filesystem::path path = base / name;
    FILE* file = std::fopen(path.c_str(), "wb");
    if (file) {
      std::fputs("x", file);
      std::fclose(file);
    }
    entry_ref ref;
    if (get_ref_for_path(path.c_str(), &ref) == B_OK) refs.push_back(ref);
  }
  const std::filesystem::path stale_path = base / "stale.txt";
  {
    FILE* file = std::fopen(stale_path.c_str(), "wb");
    if (file) {
      std::fputs("x", file);
      std::fclose(file);
    }
  }
  entry_ref stale_ref;
  CHECK(get_ref_for_path(stale_path.c_str(), &stale_ref) == B_OK);
  std::filesystem::remove(stale_path, ec);
  CHECK(refs.size() == names.size());

  test_helpers(base, refs, stale_ref);

  DropView* main_view = nullptr;
  DropView* enter_view = nullptr;
  DropView* drop_view = nullptr;
  auto main_widget = make_widget("kk haiku drop main", &main_view, "main");
  if (!main_widget) {
    std::printf("no display, skipped\n");
    std::filesystem::remove_all(base, ec);
    return kSkipped;
  }
  main_widget->set_menu_bar(
      {Menu{"File", {MenuItem{1, "Open"}}}}, [](int) {});
  main_widget->show();

  auto enter_widget =
      make_widget("kk haiku drop enter close", &enter_view, "enter");
  auto drop_widget =
      make_widget("kk haiku drop drop close", &drop_view, "drop");
  CHECK(enter_widget != nullptr && drop_widget != nullptr);
  if (main_view) {
    main_view->accept = DropKind::Files;
    main_view->record_mouse = true;
  }
  if (enter_view) enter_view->accept = DropKind::Files;
  if (drop_view) drop_view->accept = DropKind::Files;

  RawDelegate raw_delegate;
  WindowDesc raw_desc;
  raw_desc.title = "kk haiku drop raw";
  raw_desc.width = 360;
  raw_desc.height = 240;
  auto raw_window = Window::create(raw_desc, raw_delegate);
  CHECK(raw_window != nullptr);
  if (raw_window) raw_window->show();

  Widget* enter_owner = enter_widget.get();
  if (enter_view) {
    enter_view->on_enter_action = [enter_owner] {
      if (enter_owner && enter_owner->window())
        enter_owner->window()->close();
    };
  }
  if (drop_view) {
    drop_view->on_drop_action = [&drop_widget] { drop_widget.reset(); };
  }
  if (enter_widget) enter_widget->show();
  if (drop_widget) drop_widget->show();

  std::thread driver([&] {
    drive(base, refs, stale_ref, names, main_widget.get(), main_view,
          &raw_delegate);
  });
  const int rc = run();
  driver.join();
  CHECK(rc == 0);

  raw_window.reset();
  enter_widget.reset();
  drop_widget.reset();
  main_widget.reset();
  std::filesystem::remove_all(base, ec);
  if (g_failures.load() == 0) {
    std::printf("PASS: haiku_drop_test\n");
    return 0;
  }
  std::printf("FAIL: %d failure(s)\n", g_failures.load());
  return 1;
}
