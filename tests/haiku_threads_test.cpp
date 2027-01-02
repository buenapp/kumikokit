// Live test of the Haiku backend's threading and quit behavior, with two
// windows, timers, posted tasks and injected input expected on the thread
// that called run(). Needs a running app server.
// Usage: haiku_threads_test [--screen]
//   --screen also reads the presented pixels back from the display, so the
//   test window must not be covered.
//   --quit-close-handler, --quit-be-window, --quit-paint, --quit-timer,
//   --quit-key and --close-last-window run one quit scenario each.

#include <Application.h>
#include <Bitmap.h>
#include <Input.h>
#include <Looper.h>
#include <Message.h>
#include <Messenger.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/window.h"

using namespace std::chrono_literals;

namespace {

std::atomic<int> g_failures{0};

#define CHECK(cond)                                          \
  do {                                                       \
    if (!(cond)) {                                           \
      ++g_failures;                                          \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                        \
  } while (0)

std::thread::id g_ui_thread;
std::atomic<int> g_wrong_thread{0};
std::atomic<int> g_ticks{0};

// Notified by every callback. The repeating timer keeps callbacks coming, so
// a waiter sees each state change no later than the next tick.
std::mutex g_progress_mutex;
std::condition_variable g_progress;

void on_ui() {
  if (std::this_thread::get_id() != g_ui_thread) ++g_wrong_thread;
  g_progress.notify_all();
}

// Read it on the UI thread, through ask().
class FakeIme final : public kumiko::IMETarget {
 public:
  void ime_composition_begin() override {
    on_ui();
    composing_ = true;
    if (begin_hook) begin_hook();
  }
  void ime_composition_update(const kumiko::IMEComposition& c) override {
    ++updates;
    on_ui();
    comp_ = c;
  }
  void ime_composition_commit(std::string_view text) override {
    on_ui();
    composing_ = false;
    committed += '[' + std::string(text) + ']';
  }
  void ime_composition_cancel() override { composing_ = false; }
  bool ime_composing() const override { return composing_; }
  const kumiko::IMEComposition& ime_composition() const override {
    return comp_;
  }
  kumiko::Rect ime_caret_rect() const override { return {1, 2, 1, 12}; }

  kumiko::Rect ime_rect_at(size_t offset) const override {
    return {10.0f + static_cast<float>(offset), 2, 1, 12};
  }

  std::function<void()> begin_hook;
  std::string committed;  // each commit in brackets
  int updates = 0;

 private:
  bool composing_ = false;
  kumiko::IMEComposition comp_;
};

struct TestWindow final : kumiko::WindowDelegate {
  explicit TestWindow(const char* title) {
    kumiko::WindowDesc desc;
    desc.title = title;
    desc.width = 300;
    desc.height = 200;
    window = kumiko::Window::create(desc, *this);
  }

  void on_paint(kumiko::Canvas& canvas) override {
    on_ui();
    const kumiko::Size size = window->client_size();
    if (close_in_paint) window->close();
    if (delete_in_paint) window.reset();
    canvas.fill_rect({0, 0, size.w, size.h}, kumiko::Color::rgb(32, 96, 192));
    ++paints;
    on_ui();
    if (on_paint_hook) on_paint_hook();
  }
  void on_resize(kumiko::Size size) override {
    on_ui();
    width = static_cast<int>(size.w);
    height = static_cast<int>(size.h);
  }
  void on_mouse(const kumiko::MouseEvent& e) override {
    {
      std::lock_guard<std::mutex> lock(g_progress_mutex);
      mouse.push_back(e);
    }
    on_ui();
    if (e.kind == kumiko::MouseKind::Down &&
        e.button == kumiko::MouseButton::Left)
      ++downs;
    if (e.kind == kumiko::MouseKind::Up) ++ups;
    if (e.kind == kumiko::MouseKind::Wheel) {
      wheel = e.wheel_delta;
      if (on_wheel) on_wheel();
    }
  }
  void on_key(const kumiko::KeyEvent& e) override {
    on_ui();
    if (on_key_hook) on_key_hook();
    if (e.kind == kumiko::KeyKind::Down && e.accel)
      shortcuts = shortcuts << 8 | static_cast<uint32_t>(e.vk);
    if (e.kind != kumiko::KeyKind::Char) return;
    // Keys arrive as a..z repeating; anything else is lost or reordered.
    if (e.ch != static_cast<char32_t>('a' + chars % 26)) ++out_of_order;
    ++chars;
  }
  kumiko::IMETarget* ime_target() override { return focused; }
  bool on_close_requested() override {
    on_ui();
    ++close_requests;
    if (close_handler) return close_handler();
    if (close_requests == 1) return false;
    if (delete_on_close) window.reset();
    return true;
  }

  std::unique_ptr<kumiko::Window> window;
  FakeIme ime, other_ime;
  FakeIme* focused = &ime;
  std::function<void()> on_wheel;
  std::function<bool()> close_handler;
  std::function<void()> on_paint_hook;
  std::function<void()> on_key_hook;
  bool delete_on_close = false;
  bool close_in_paint = false, delete_in_paint = false;
  std::vector<kumiko::MouseEvent> mouse;  // guarded by g_progress_mutex
  std::atomic<int> paints{0}, width{0}, height{0}, downs{0}, ups{0};
  std::atomic<int> chars{0}, out_of_order{0}, close_requests{0}, menu{0};
  std::atomic<int> next_menu_calls{0}, next_menu{0}, menu_owner_alive{0};
  std::atomic<int> menu_close_calls{0};
  std::weak_ptr<int> menu_owner_weak;
  std::atomic<uint32_t> shortcuts{0};  // the last four, one byte each
  std::atomic<float> wheel{0};
};

bool wait_for(const std::function<bool()>& done,
              std::chrono::milliseconds timeout = 5s) {
  std::unique_lock<std::mutex> lock(g_progress_mutex);
  return g_progress.wait_for(lock, timeout, done);
}

// Runs `read` on the UI thread and returns its result.
template <typename F>
auto ask(F read) {
  std::promise<decltype(read())> result;
  kumiko::post_to_ui([&] { result.set_value(read()); });
  return result.get_future().get();
}

BWindow* find_window(const char* title) {
  for (int32 i = 0; BWindow* w = be_app->WindowAt(i); ++i)
    if (w->Title() && !strcmp(w->Title(), title)) return w;
  return nullptr;
}

// A window opened through the Be API directly, not through Kumiko.
class RefusingBWindow final : public BWindow {
 public:
  RefusingBWindow(const char* title, std::atomic<int>& requests,
                  std::atomic<bool>& allow)
      : BWindow(BRect(420, 90, 620, 190), title, B_TITLED_WINDOW,
                B_ASYNCHRONOUS_CONTROLS),
        requests_(requests),
        allow_(allow) {}

  bool QuitRequested() override {
    ++requests_;
    return allow_.load();
  }

 private:
  std::atomic<int>& requests_;
  std::atomic<bool>& allow_;
};

BMessage key_message(char c, int32 modifiers) {
  BMessage msg(B_KEY_DOWN);
  const char bytes[2] = {c, 0};
  msg.AddString("bytes", bytes);
  msg.AddInt32("modifiers", modifiers);
  msg.AddInt32("raw_char", c);
  return msg;
}

void send_key(const BMessenger& to, char c) {
  BMessage msg = key_message(c, 0);
  to.SendMessage(&msg);
}

void send_mouse(const BMessenger& to, uint32 what, BPoint screen) {
  BMessage msg(what);
  msg.AddInt32("buttons", what == B_MOUSE_DOWN ? B_PRIMARY_MOUSE_BUTTON : 0);
  msg.AddPoint("screen_where", screen);
  msg.AddPoint("be:view_where", BPoint(20, 20));
  to.SendMessage(&msg);
}

// Stands in for an input method add-on: sends what the input server would
// forward and records the replies.
class FakeMethod final : public BLooper {
 public:
  explicit FakeMethod(const BMessenger& view) : view_(view) {}

  void MessageReceived(BMessage* msg) override {
    if (msg->what != B_INPUT_METHOD_EVENT) {
      BLooper::MessageReceived(msg);
      return;
    }
    const int32 opcode = msg->GetInt32("be:opcode", -1);
    std::lock_guard<std::mutex> lock(g_progress_mutex);
    if (opcode == B_INPUT_METHOD_STOPPED) ++stops;
    if (opcode == B_INPUT_METHOD_LOCATION_REQUEST) {
      points.clear();
      BPoint p;
      for (int32 i = 0; msg->FindPoint("be:location_reply", i, &p) == B_OK; ++i)
        points.push_back(p);
    }
  }

  void send(int32 opcode) {
    BMessage msg(B_INPUT_METHOD_EVENT);
    msg.AddInt32("be:opcode", opcode);
    if (opcode == B_INPUT_METHOD_STARTED)
      msg.AddMessenger("be:reply_to", BMessenger(nullptr, this));
    view_.SendMessage(&msg);
  }
  void confirm(const char* text) {
    BMessage msg(B_INPUT_METHOD_EVENT);
    msg.AddInt32("be:opcode", B_INPUT_METHOD_CHANGED);
    msg.AddString("be:string", text);
    msg.AddBool("be:confirmed", true);
    view_.SendMessage(&msg);
  }
  // Two clauses split at byte `split`; the second one is being converted.
  void preedit(const char* text, int32 split) {
    const int32 size = static_cast<int32>(strlen(text));
    BMessage msg(B_INPUT_METHOD_EVENT);
    msg.AddInt32("be:opcode", B_INPUT_METHOD_CHANGED);
    msg.AddString("be:string", text);
    msg.AddInt32("be:clause_start", 0);
    msg.AddInt32("be:clause_end", split);
    msg.AddInt32("be:clause_start", split);
    msg.AddInt32("be:clause_end", size);
    msg.AddInt32("be:selection", split);
    msg.AddInt32("be:selection", size);
    view_.SendMessage(&msg);
  }

  // Guarded by g_progress_mutex.
  int stops = 0;
  std::vector<BPoint> points;

 private:
  const BMessenger view_;
};

bool is_im_aware(BWindow* window, BView* view) {
  if (!window->Lock()) return false;
  const bool aware = (view->Flags() & B_INPUT_METHOD_AWARE) != 0;
  window->Unlock();
  return aware;
}

void drive_input_method(TestWindow& t, BWindow* window, BView* view) {
  FakeMethod* method = new FakeMethod(BMessenger(view));
  method->Run();
  FakeIme& ime = t.ime;

  // Posted tasks run once per pass, after the events queued before it.
  const auto finish_pass = [] {
    ask([] { return 0; });
    ask([] { return 0; });
  };
  // Returns when everything sent to the view so far has taken effect.
  const auto sync = [&] {
    BMessage reply;
    BMessenger(view).SendMessage(B_GET_SUPPORTED_SUITES, &reply);
    finish_pass();
  };
  const auto focus = [&](bool on) {
    ask([&] { return t.focused = on ? &ime : nullptr; });
    finish_pass();
  };
  const auto composing = [&] {
    return ask([&] { return ime.ime_composing(); });
  };
  const auto committed = [&] { return ask([&] { return ime.committed; }); };
  const auto stops = [&] {
    std::lock_guard<std::mutex> lock(g_progress_mutex);
    return method->stops;
  };

  // The view announces inline support only while a text field has focus.
  finish_pass();
  CHECK(is_im_aware(window, view));
  focus(false);
  CHECK(!is_im_aware(window, view));
  focus(true);
  CHECK(is_im_aware(window, view));

  // Two 3-byte characters, one clause each.
  method->send(B_INPUT_METHOD_STARTED);
  method->preedit("\xE3\x81\x8B\xE3\x81\xAA", 3);
  sync();
  CHECK(composing());
  const kumiko::IMEComposition comp =
      ask([&] { return ime.ime_composition(); });
  CHECK(comp.caret == 3);
  CHECK(comp.spans.size() == 2 && !comp.spans[0].thick_underline &&
        comp.spans[1].thick_underline);

  // One screen position per character.
  method->send(B_INPUT_METHOD_LOCATION_REQUEST);
  CHECK(wait_for([&] { return method->points.size() == 2; }));
  BPoint origin;
  if (window->Lock()) {
    origin = view->ConvertToScreen(BPoint(0, 0));
    window->Unlock();
  }
  CHECK(wait_for([&] {
    return method->points[0] == origin + BPoint(10, 2) &&
           method->points[1] == origin + BPoint(13, 2);
  }));

  // One session confirms text and goes on composing; erasing the rest is
  // not a commit.
  method->confirm("A");
  method->preedit("bc", 1);
  sync();
  CHECK(composing() && committed() == "[A]");
  method->confirm("");
  method->send(B_INPUT_METHOD_STOPPED);
  sync();
  CHECK(!composing() && committed() == "[A]");
  CHECK(stops() == 0);

  // Leaving the field stops the input method; what it still sends is dropped.
  method->send(B_INPUT_METHOD_STARTED);
  method->preedit("de", 1);
  sync();
  focus(false);
  CHECK(wait_for([&] { return method->stops == 1; }));
  focus(true);
  method->confirm("de");
  method->send(B_INPUT_METHOD_STOPPED);
  sync();
  CHECK(committed() == "[A]");

  // So does the app ending the composition.
  method->send(B_INPUT_METHOD_STARTED);
  method->preedit("fg", 1);
  sync();
  ask([&] {
    ime.ime_composition_cancel();
    return 0;
  });
  CHECK(wait_for([&] { return method->stops == 2; }));

  // So does deactivating the window. It may not be active to begin with.
  BMessage activation(B_WINDOW_ACTIVATED);
  activation.AddBool("active", true);
  BMessenger(window).SendMessage(&activation);
  sync();
  method->send(B_INPUT_METHOD_STARTED);
  method->preedit("hi", 1);
  sync();
  CHECK(composing());
  activation.ReplaceBool("active", false);
  BMessenger(window).SendMessage(&activation);
  CHECK(wait_for([&] { return method->stops == 3; }));
  CHECK(!composing());

  // A session without unconfirmed text ends the same ways: after a commit,
  // before the first preedit, and with the window.
  method->send(B_INPUT_METHOD_STARTED);
  method->preedit("jk", 1);
  method->confirm("J");
  sync();
  CHECK(committed() == "[A][J]");
  focus(false);
  CHECK(wait_for([&] { return method->stops == 4; }));
  focus(true);
  method->preedit("late", 1);
  sync();
  CHECK(!composing());

  method->send(B_INPUT_METHOD_STARTED);
  sync();
  focus(false);
  CHECK(wait_for([&] { return method->stops == 5; }));
  focus(true);
  method->preedit("late", 1);
  sync();
  CHECK(!composing());

  activation.ReplaceBool("active", true);
  BMessenger(window).SendMessage(&activation);
  sync();
  method->send(B_INPUT_METHOD_STARTED);
  sync();
  activation.ReplaceBool("active", false);
  BMessenger(window).SendMessage(&activation);
  CHECK(wait_for([&] { return method->stops == 6; }));

  // A session cannot start without a target.
  focus(false);
  method->send(B_INPUT_METHOD_STARTED);
  CHECK(wait_for([&] { return method->stops == 7; }));
  focus(true);

  // The focus moves to another field in the same pass that delivers more
  // text. The posted task keeps the UI thread busy until all is queued.
  method->send(B_INPUT_METHOD_STARTED);
  sync();
  ask([&] {
    t.on_wheel = [&] { t.focused = &t.other_ime; };
    return 0;
  });
  std::promise<void> queued;
  kumiko::post_to_ui([&] { queued.get_future().wait(); });
  BMessage wheel(B_MOUSE_WHEEL_CHANGED);
  wheel.AddFloat("be:wheel_delta_y", 1.0f);
  BMessenger(view).SendMessage(&wheel);
  method->confirm("wrong field");
  BMessage reply;
  BMessenger(view).SendMessage(B_GET_SUPPORTED_SUITES, &reply);
  queued.set_value();
  finish_pass();
  CHECK(ask([&] { return t.focused == &t.other_ime; }));
  CHECK(ask([&] { return t.other_ime.committed; }).empty());
  CHECK(committed() == "[A][J]");
  CHECK(wait_for([&] { return method->stops == 8; }));
  ask([&] {
    t.on_wheel = nullptr;
    return 0;
  });
  focus(true);

  // Another input method takes over without a STOPPED from the first.
  FakeMethod* second = new FakeMethod(BMessenger(view));
  second->Run();
  method->send(B_INPUT_METHOD_STARTED);
  method->preedit("lm", 1);
  sync();
  second->send(B_INPUT_METHOD_STARTED);
  CHECK(wait_for([&] { return method->stops == 9; }));
  sync();
  CHECK(!composing());
  second->preedit("no", 1);
  sync();
  CHECK(composing());
  second->send(B_INPUT_METHOD_STOPPED);
  sync();
  CHECK(!composing());
  {
    std::lock_guard<std::mutex> lock(g_progress_mutex);
    CHECK(second->stops == 0);
  }

  if (second->Lock()) second->Quit();
  if (method->Lock()) method->Quit();
}

// The target may delete the window when a composition begins.
void check_delete_in_composition_begin() {
  std::atomic<TestWindow*> d{nullptr};
  kumiko::post_to_ui([&] {
    auto* window = new TestWindow("kk threads d");
    window->ime.begin_hook = [window] { window->window.reset(); };
    window->window->show();
    d = window;
  });
  CHECK(wait_for([&] { return d && d.load()->paints > 0; }));
  BWindow* window = find_window("kk threads d");
  CHECK(window != nullptr);
  if (!window || !window->Lock()) return;
  BView* view = window->FindView("kumikokit_content");
  window->Unlock();
  FakeMethod* method = new FakeMethod(BMessenger(view));
  method->Run();
  method->send(B_INPUT_METHOD_STARTED);
  method->preedit("pq", 1);
  CHECK(wait_for([] { return find_window("kk threads d") == nullptr; }));
  CHECK(ask([&] { return d.load()->ime.updates; }) == 0);
  CHECK(wait_for([&] { return method->stops == 1; }));
  ask([&] {
    delete d.load();
    return 0;
  });
  if (method->Lock()) method->Quit();
}

// A window may be closed or deleted by its own on_paint.
void check_close_in_paint() {
  for (const bool remove : {false, true}) {
    std::atomic<TestWindow*> c{nullptr};
    std::atomic<bool> gone{false};
    kumiko::post_to_ui([&] {
      auto* window = new TestWindow("kk threads c");
      (remove ? window->delete_in_paint : window->close_in_paint) = true;
      window->window->show();
      c = window;
    });
    CHECK(wait_for([&] { return c && c.load()->paints > 0; }));
    // Later passes must not paint it again.
    const int ticks = g_ticks;
    CHECK(wait_for([&] { return g_ticks > ticks + 3; }));
    CHECK(c.load()->paints == 1);
    CHECK(find_window("kk threads c") == nullptr);
    kumiko::post_to_ui([&] {
      delete c.load();
      gone = true;
    });
    CHECK(wait_for([&] { return gone.load(); }));
  }
}

// Injects a mouse event where the app server reads those of the input server,
// so that it picks the views to tell as it does for a real mouse. Returns
// false where that port has another name.
bool device_mouse(uint32 what, BPoint screen, int32 buttons,
                  int32 clicks = 1) {
  const port_id port = find_port("input server target");
  if (port < 0) return false;
  BMessage msg(what);
  msg.AddInt64("when", system_time());
  msg.AddPoint("where", screen);
  msg.AddInt32("buttons", buttons);
  msg.AddInt32("modifiers", 0);
  if (what == B_MOUSE_DOWN) msg.AddInt32("clicks", clicks);
  std::vector<char> bytes(static_cast<size_t>(msg.FlattenedSize()));
  if (msg.Flatten(bytes.data(), static_cast<ssize_t>(bytes.size())) != B_OK)
    return false;
  return write_port_etc(port, 0, bytes.data(), bytes.size(),
                        B_RELATIVE_TIMEOUT, 1000000) == B_OK;
}

void check_pointer(TestWindow& t, BWindow* window, BView* view) {
  using kumiko::MouseKind;
  BPoint inside, outside;
  if (window->Lock()) {
    window->Activate();
    inside = view->ConvertToScreen(BPoint(40, 40));
    outside = view->ConvertToScreen(view->Bounds().RightBottom()) +
              BPoint(30, 30);
    window->Unlock();
  }
  BPoint restore;
  uint32 buttons = 0;
  get_mouse(&restore, &buttons);
  const auto send = [&](uint32 what, BPoint p, bool pressed) {
    {
      std::lock_guard<std::mutex> lock(g_progress_mutex);
      t.mouse.clear();
    }
    return device_mouse(what, p, pressed ? B_PRIMARY_MOUSE_BUTTON : 0);
  };
  // Waits for the latest event to be `kind`, inside or outside the view.
  const auto latest = [&](MouseKind kind, bool in_view) {
    return wait_for([&] {
      if (t.mouse.empty()) return false;
      const kumiko::MouseEvent& e = t.mouse.back();
      return e.kind == kind && (e.pos.x < t.width) == in_view;
    });
  };

  if (!send(B_MOUSE_MOVED, inside, false)) {
    printf("no input port, pointer checks skipped\n");
    return;
  }
  CHECK(latest(MouseKind::Move, true));
  send(B_MOUSE_MOVED, outside, false);
  CHECK(latest(MouseKind::Leave, false));

  // A drag goes on outside and ends there with a release and a leave.
  send(B_MOUSE_MOVED, inside, false);
  CHECK(latest(MouseKind::Move, true));
  send(B_MOUSE_DOWN, inside, true);
  CHECK(latest(MouseKind::Down, true));
  send(B_MOUSE_MOVED, outside, true);
  CHECK(latest(MouseKind::Move, false));
  send(B_MOUSE_MOVED, outside + BPoint(10, 0), true);
  CHECK(latest(MouseKind::Move, false));
  send(B_MOUSE_UP, outside, false);
  CHECK(latest(MouseKind::Leave, false));
  {
    std::lock_guard<std::mutex> lock(g_progress_mutex);
    const size_t n = t.mouse.size();
    CHECK(n >= 2 && t.mouse[n - 2].kind == MouseKind::Up);
  }
  // Without a button the pointer outside is none of the view's business.
  send(B_MOUSE_MOVED, outside + BPoint(20, 0), false);
  std::this_thread::sleep_for(100ms);
  {
    std::lock_guard<std::mutex> lock(g_progress_mutex);
    CHECK(t.mouse.empty());
  }
  send(B_MOUSE_MOVED, restore, false);
}

void check_click_counts(TestWindow& t, BWindow* window, BView* view) {
  using kumiko::MouseKind;
  BPoint inside;
  if (window->Lock()) {
    window->Activate();
    inside = view->ConvertToScreen(BPoint(45, 45));
    window->Unlock();
  }
  const int base_down = t.downs.load();
  const int base_up = t.ups.load();
  {
    std::lock_guard<std::mutex> lock(g_progress_mutex);
    t.mouse.clear();
  }
  for (int32 clicks : {0, 1, 2, 3, 4}) {
    if (!device_mouse(B_MOUSE_DOWN, inside, B_PRIMARY_MOUSE_BUTTON,
                      clicks)) {
      printf("no input port, click count checks skipped\n");
      return;
    }
    device_mouse(B_MOUSE_UP, inside, 0);
  }
  CHECK(wait_for([&] {
    int downs = 0;
    for (const kumiko::MouseEvent& e : t.mouse)
      if (e.kind == MouseKind::Down && e.button == kumiko::MouseButton::Left)
        ++downs;
    return downs == 5 && t.downs >= base_down + 5 &&
           t.ups >= base_up + 5;
  }));
  {
    std::lock_guard<std::mutex> lock(g_progress_mutex);
    std::vector<int> counts;
    bool ups_zero = true;
    for (const kumiko::MouseEvent& e : t.mouse) {
      if (e.kind == MouseKind::Down &&
          e.button == kumiko::MouseButton::Left)
        counts.push_back(e.click_count);
      if (e.kind == MouseKind::Up) ups_zero = ups_zero && e.click_count == 0;
    }
    CHECK(counts == std::vector<int>({1, 1, 2, 3, 4}));
    CHECK(ups_zero);
  }
}

// Runs on its own thread and drives the windows like the system would.
void drive(TestWindow& a, TestWindow& b, TestWindow& c, bool check_screen) {
  CHECK(wait_for([&] { return a.paints > 0 && b.paints > 0; }));
  CHECK(wait_for([&] { return c.paints > 0; }));
  BWindow* wa = find_window("kk threads a");
  BWindow* wb = find_window("kk threads b");
  CHECK(wa && wb);
  if (!wa || !wb) {
    kumiko::post_to_ui([] { _exit(1); });
    return;
  }
  BView* view = nullptr;
  BView* view_b = nullptr;
  BPoint screen;
  if (wa->Lock()) {
    view = wa->FindView("kumikokit_content");
    screen = view->ConvertToScreen(BPoint(20, 20));
    wa->Unlock();
  }
  if (wb->Lock()) {
    view_b = wb->FindView("kumikokit_content");
    wb->Unlock();
  }
  const BMessenger to_a(wa), to_b(wb), to_view(view), to_view_b(view_b);

  // More events than a looper port holds (200), while the UI thread is busy.
  constexpr int kKeys = 520, kPosts = 600;
  std::atomic<int> posts{0};
  kumiko::post_to_ui([] { std::this_thread::sleep_for(300ms); });
  std::thread poster([&] {
    for (int i = 0; i < kPosts; ++i)
      kumiko::post_to_ui([&] { on_ui(); ++posts; });
  });
  for (int i = 0; i < kKeys; ++i) {
    send_key(to_view, static_cast<char>('a' + i % 26));
    send_key(to_view_b, static_cast<char>('a' + i % 26));
  }
  poster.join();
  CHECK(wait_for([&] {
    return a.chars == kKeys && b.chars == kKeys && posts == kPosts;
  }));
  CHECK(a.out_of_order == 0 && b.out_of_order == 0);
  printf("%d + %d of %d keys, %d of %d posts\n", a.chars.load(),
         b.chars.load(), kKeys, posts.load(), kPosts);

  // Sent to the preferred handler, as the app server does: only then does
  // BWindow apply its own shortcuts.
  for (char c : {'a', 'x', 'c', 'v'}) {
    BMessage msg = key_message(c, B_COMMAND_KEY);
    wa->PostMessage(&msg, nullptr);
  }
  CHECK(wait_for([&] {
    return a.shortcuts == ('A' << 24 | 'X' << 16 | 'C' << 8 | 'V');
  }));

  send_mouse(to_view, B_MOUSE_DOWN, screen);
  send_mouse(to_view, B_MOUSE_UP, screen);
  BMessage wheel(B_MOUSE_WHEEL_CHANGED);
  wheel.AddFloat("be:wheel_delta_y", 1.0f);
  to_view.SendMessage(&wheel);
  CHECK(wait_for([&] { return a.downs == 1 && a.ups == 1; }));
  CHECK(wait_for([&] { return a.wheel == -3.0f; }));  // down is negative

  BMessage menu('kkmc');
  menu.AddInt32("id", 7);
  to_a.SendMessage(&menu);
  CHECK(wait_for([&] { return a.menu == 7 && a.menu_owner_alive == 1; }));
  BMessage next_menu('kkmc');
  next_menu.AddInt32("id", 8);
  to_a.SendMessage(&next_menu);
  CHECK(wait_for([&] { return a.next_menu_calls == 1 && a.next_menu == 8; }));
  CHECK(ask([&] { return a.menu_owner_weak.expired(); }));

  BWindow* wc = find_window("kk threads menu close");
  CHECK(wc != nullptr);
  if (wc) {
    BMessage close_menu('kkmc');
    close_menu.AddInt32("id", 9);
    BMessenger(wc).SendMessage(&close_menu);
  }
  CHECK(wait_for([&] { return c.menu_close_calls == 1; }));
  CHECK(wait_for([] { return find_window("kk threads menu close") == nullptr; }));

  if (wa->Lock()) {
    wa->ResizeTo(499, 399);
    wa->Unlock();
  }
  CHECK(wait_for([&] {
    return a.width == 500 && a.height > 300 && a.height < 400;
  }));  // the menu bar takes the rest

  drive_input_method(b, wb, view_b);
  check_delete_in_composition_begin();

  // The first request is vetoed; the second deletes the window from inside
  // the callback, with more input queued behind it.
  const int b_chars = b.chars;
  to_b.SendMessage(B_QUIT_REQUESTED);
  CHECK(wait_for([&] { return b.close_requests == 1; }));
  to_b.SendMessage(B_QUIT_REQUESTED);
  for (int i = 0; i < 20; ++i) send_key(to_view_b, 'z');
  CHECK(wait_for([&] { return find_window("kk threads b") == nullptr; }));
  CHECK(b.close_requests == 2);
  printf("keys delivered to the closing window: %d of 20\n",
         b.chars - b_chars);

  check_close_in_paint();
  check_pointer(a, wa, view);
  check_click_counts(a, wa, view);

  if (check_screen) {
    const int before = a.paints;
    CHECK(wait_for([&] { return a.paints > before + 2; }));
    BPoint corner;
    if (wa->Lock()) {
      wa->Activate();
      corner = view->ConvertToScreen(BPoint(450, 330));
      wa->Unlock();
    }
    std::this_thread::sleep_for(300ms);
    BBitmap* shot = nullptr;
    CHECK(BScreen().GetBitmap(&shot, false) == B_OK && shot);
    if (shot && shot->ColorSpace() == B_RGB32) {
      const uint32 pixel =
          reinterpret_cast<const uint32*>(
              static_cast<const uint8*>(shot->Bits()) +
              static_cast<int>(corner.y) * shot->BytesPerRow())
              [static_cast<int>(corner.x)] & 0xFFFFFF;
      printf("screen pixel %06x\n", static_cast<unsigned>(pixel));
      CHECK(pixel == 0x2060C0);
    }
    delete shot;
  }

  CHECK(wait_for([] { return g_ticks > 10; }));

  // A system quit request asks the remaining window once; the refusal keeps
  // the app running and working.
  const int a_chars = a.chars;
  be_app->PostMessage(B_QUIT_REQUESTED);
  CHECK(wait_for([&] { return a.close_requests == 1; }));
  CHECK(find_window("kk threads a") != nullptr);
  send_key(to_view, static_cast<char>('a' + a_chars % 26));
  CHECK(wait_for([&] { return a.chars == a_chars + 1; }));
  CHECK(a.close_requests == 1);

  // quit() from this second thread ends the app without asking that window
  // again; calling it twice is the same.
  kumiko::quit();
  kumiko::quit();
}

void notify_returned(std::atomic<bool>& returned) {
  returned = true;
  std::lock_guard<std::mutex> lock(g_progress_mutex);
  g_progress.notify_all();
}

int run_quit_close_handler() {
  std::atomic<bool> app_returned{false};
  std::atomic<bool> allow{false};
  TestWindow w("kk quit close handler");
  w.close_handler = [&] {
    if (w.close_requests == 1) {
      kumiko::quit();
      return false;
    }
    return allow.load();
  };
  w.window->show();
  std::thread driver([&] {
    CHECK(wait_for([&] { return w.paints > 0; }));
    be_app->PostMessage(B_QUIT_REQUESTED);
    const bool ended =
        wait_for([&] { return app_returned.load(); }, 2000ms);
    CHECK(ended);
    if (!ended) {
      allow = true;
      kumiko::quit();
    }
    CHECK(w.close_requests == 1);
  });
  const int rc = kumiko::run();
  notify_returned(app_returned);
  driver.join();
  CHECK(rc == 0);
  CHECK(w.close_requests == 1);
  return g_failures ? 1 : 0;
}

int run_quit_be_window() {
  std::atomic<bool> app_returned{false};
  std::atomic<int> be_requests{0};
  std::atomic<bool> be_allow{false};
  TestWindow host("kk quit be host");
  host.close_handler = [] { return true; };
  host.window->show();
  RefusingBWindow* be_window =
      new RefusingBWindow("kk quit be window", be_requests, be_allow);
  be_window->Show();
  std::thread driver([&] {
    CHECK(wait_for([&] { return host.paints > 0; }));
    kumiko::quit();
    const bool ended =
        wait_for([&] { return app_returned.load(); }, 2000ms);
    CHECK(ended);
    if (!ended) {
      be_allow = true;
      kumiko::quit();
    }
    CHECK(host.close_requests == 0);
    CHECK(be_requests == 0);
  });
  const int rc = kumiko::run();
  notify_returned(app_returned);
  driver.join();
  CHECK(rc == 0);
  CHECK(host.close_requests == 0);
  CHECK(be_requests == 0);
  if (BWindow* still = find_window("kk quit be window")) {
    if (still->Lock()) still->Quit();
  }
  return g_failures ? 1 : 0;
}

int run_quit_callback(const char* kind) {
  std::atomic<bool> app_returned{false};
  std::atomic<bool> allow{false};
  std::atomic<bool> fired{false};
  const std::string title = std::string("kk quit ") + kind;
  TestWindow w(title.c_str());
  w.close_handler = [&] { return allow.load(); };
  const auto trigger = [&] {
    if (!fired.exchange(true)) kumiko::quit();
  };
  if (!strcmp(kind, "paint")) w.on_paint_hook = trigger;
  if (!strcmp(kind, "key")) w.on_key_hook = trigger;
  w.window->show();
  kumiko::TimerId timer = 0;
  if (!strcmp(kind, "timer"))
    timer = kumiko::set_timer(20ms, trigger, false);
  std::thread driver([&] {
    CHECK(wait_for(
        [&] { return w.paints > 0 || app_returned.load(); }));
    if (!strcmp(kind, "key")) {
      BWindow* window = find_window(title.c_str());
      CHECK(window != nullptr);
      BView* view = nullptr;
      if (window && window->Lock()) {
        view = window->FindView("kumikokit_content");
        window->Unlock();
      }
      CHECK(view != nullptr);
      if (view) send_key(BMessenger(view), 'a');
    }
    const bool ended =
        wait_for([&] { return app_returned.load(); }, 2000ms);
    CHECK(ended);
    if (!ended) {
      allow = true;
      kumiko::quit();
    }
    CHECK(w.close_requests == 0);
  });
  const int rc = kumiko::run();
  if (timer) kumiko::cancel_timer(timer);
  notify_returned(app_returned);
  driver.join();
  CHECK(rc == 0);
  CHECK(w.close_requests == 0);
  return g_failures ? 1 : 0;
}

int run_close_last_window() {
  std::atomic<bool> app_returned{false};
  TestWindow w("kk close last");
  w.close_handler = [] { return true; };
  w.window->show();
  std::thread driver([&] {
    CHECK(wait_for([&] { return w.paints > 0; }));
    BWindow* window = find_window("kk close last");
    CHECK(window != nullptr);
    if (window) BMessenger(window).SendMessage(B_QUIT_REQUESTED);
    const bool ended =
        wait_for([&] { return app_returned.load(); }, 2000ms);
    CHECK(ended);
    CHECK(w.close_requests == 1);
    if (!ended) kumiko::quit();
  });
  const int rc = kumiko::run();
  notify_returned(app_returned);
  driver.join();
  CHECK(rc == 0);
  CHECK(w.close_requests == 1);
  return g_failures ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  alarm(60);  // a deadlock ends the test instead of hanging it
  g_ui_thread = std::this_thread::get_id();

  if (argc > 1) {
    if (!strcmp(argv[1], "--quit-close-handler"))
      return run_quit_close_handler();
    if (!strcmp(argv[1], "--quit-be-window"))
      return run_quit_be_window();
    if (!strcmp(argv[1], "--quit-paint")) return run_quit_callback("paint");
    if (!strcmp(argv[1], "--quit-timer")) return run_quit_callback("timer");
    if (!strcmp(argv[1], "--quit-key")) return run_quit_callback("key");
    if (!strcmp(argv[1], "--close-last-window"))
      return run_close_last_window();
  }

  TestWindow a("kk threads a"), b("kk threads b");
  TestWindow c("kk threads menu close");
  b.delete_on_close = true;
  c.close_handler = [] { return true; };
  auto menu_owner = std::make_shared<int>(42);
  a.menu_owner_weak = menu_owner;
  kumiko::Window* a_window = a.window.get();
  kumiko::Menu file{"File", {}};
  file.add({7, "Do it"});
  a.window->set_native_menu_bar(
      {file}, [owner = std::move(menu_owner), &a, a_window](int id) {
        if (id != 7) return;
        TestWindow* test = &a;
        kumiko::Window* target = a_window;
        std::weak_ptr<int>* check = &test->menu_owner_weak;
        test->menu = id;
        kumiko::Menu next{"File", {}};
        next.add({8, "Next"});
        target->set_native_menu_bar({next}, [test](int next_id) {
          on_ui();
          test->next_menu = next_id;
          ++test->next_menu_calls;
        });
        test->menu_owner_alive = check->expired() ? 0 : 1;
      });
  kumiko::Window* c_window = c.window.get();
  kumiko::Menu close_menu{"File", {}};
  close_menu.add({9, "Close"});
  c.window->set_native_menu_bar({close_menu}, [&c, c_window](int id) {
    if (id != 9) return;
    TestWindow* test = &c;
    kumiko::Window* target = c_window;
    ++test->menu_close_calls;
    on_ui();
    target->close();
  });

  kumiko::set_timer(5ms, [&] {
    on_ui();
    ++g_ticks;
    a.window->invalidate();
    if (b.window) b.window->invalidate();
  }, true);
  a.window->show();
  b.window->show();
  c.window->show();

  std::thread driver(
      [&] { drive(a, b, c, argc > 1 && !strcmp(argv[1], "--screen")); });
  CHECK(kumiko::run() == 0);
  driver.join();

  CHECK(a.close_requests == 1);
  CHECK(g_wrong_thread == 0);
  printf("%d ticks, %d + %d paints, %d callbacks on a wrong thread\n",
         g_ticks.load(), a.paints.load(), b.paints.load(),
         g_wrong_thread.load());
  if (g_failures) {
    printf("%d check(s) failed\n", g_failures.load());
    return 1;
  }
  printf("all checks passed\n");
  return 0;
}
