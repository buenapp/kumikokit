// Review follow-up cases for the XCB IBus client. Each mode runs as its own
// process (CTest wraps it in a private session bus) and exits 77 without a
// display.
//
// Modes: dead, quit, hang, forward, switch, password, reconnect, repeat,
// repeat_forward, space_repeat, textarea, click_cancel, lifetime, preedit_click,
// preedit_focus, preedit_refused, preedit_drop, instant_close, layout_dead,
// layout_compose, layout_forward, layout_shift, layout_shift_forward.

#define main xcb_ibus_basic_main
#include "xcb_ibus_test.cpp"
#undef main

#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <fstream>

#include "kumikokit/ui/button.h"
#include "kumikokit/ui/textarea.h"
#include "kumikokit/ui/textfield.h"
#include "kumikokit/ui/widget.h"
#include "platform/unix_xcb/xcb_test_hooks.h"
#include "xcb_layout_helpers.h"

namespace {

using Clock = std::chrono::steady_clock;

double since(Clock::time_point t) {
  return std::chrono::duration<double>(Clock::now() - t).count();
}

struct Checks {
  int failures = 0;
  void check(bool cond, const char* what) {
    if (cond) {
      std::printf("PASS: %s\n", what);
    } else {
      std::printf("FAIL: %s\n", what);
      ++failures;
    }
  }
};

struct ReviewDelegate final : public kumiko::WindowDelegate {
  TestField a;
  TestField b;
  TestField* current = nullptr;
  bool tab_moves = false;
  std::vector<std::string> keys;
  std::vector<kumiko::KeyEvent> events;

  void on_paint(kumiko::Canvas&) override {}
  void on_key(const kumiko::KeyEvent& e) override {
    events.push_back(e);
    if (e.kind == kumiko::KeyKind::Char) {
      keys.push_back(std::string("char:") +
                     std::string(1, static_cast<char>(e.ch)));
    } else {
      keys.push_back(std::string(e.kind == kumiko::KeyKind::Down ? "down:"
                                                                  : "up:") +
                      std::to_string(e.vk));
    }
    if (tab_moves && e.kind == kumiko::KeyKind::Down &&
        e.vk == kumiko::kKeyTab)
      current = &b;
  }
  kumiko::IMETarget* ime_target() override { return current; }
};

struct LifetimeDelegate final : public kumiko::WindowDelegate {
  enum class On { Begin, Update, Commit, Cancel, Down, Char };
  enum class Action { None, DeleteWindow, DeleteField };

  struct Field final : kumiko::IMETarget {
    explicit Field(LifetimeDelegate& owner) : owner(owner) {}

    void ime_composition_begin() override {
      composing = true;
      owner.act(On::Begin);
    }
    void ime_composition_update(
        const kumiko::IMEComposition& comp) override {
      composition = comp;
      composing = true;
      owner.act(On::Update);
    }
    void ime_composition_commit(std::string_view) override {
      composing = false;
      composition = {};
      owner.act(On::Commit);
    }
    void ime_composition_cancel() override {
      composing = false;
      composition = {};
      owner.act(On::Cancel);
    }
    bool ime_composing() const override { return composing; }
    const kumiko::IMEComposition& ime_composition() const override {
      return composition;
    }
    kumiko::Rect ime_caret_rect() const override { return {4.0f, 4.0f, 1.0f, 14.0f}; }
    bool ime_is_password() const override { return owner.password; }

    LifetimeDelegate& owner;
    bool composing = false;
    kumiko::IMEComposition composition;
  };

  LifetimeDelegate() : field(std::make_unique<Field>(*this)) {}

  void on_paint(kumiko::Canvas&) override {}
  void on_key(const kumiko::KeyEvent& e) override {
    if (e.kind == kumiko::KeyKind::Down) {
      keys.push_back("down");
      act(On::Down);
    } else if (e.kind == kumiko::KeyKind::Char) {
      keys.push_back("char");
      act(On::Char);
    } else {
      keys.push_back("up");
    }
  }
  kumiko::IMETarget* ime_target() override { return field.get(); }

  void act(On which) {
    if (acted) {
      ++calls_after;
      return;
    }
    if (which != on) return;
    acted = true;
    if (action == Action::DeleteWindow && window_slot)
      window_slot->reset();
    else if (action == Action::DeleteField)
      field.reset();
  }

  std::unique_ptr<Field> field;
  bool password = false;
  Action action = Action::None;
  On on = On::Down;
  bool acted = false;
  int calls_after = 0;
  std::unique_ptr<kumiko::Window>* window_slot = nullptr;
  std::vector<std::string> keys;
};

struct ChildBus {
  pid_t pid = -1;
  std::string address;

  bool start() {
    int fds[2];
    if (pipe(fds) != 0) return false;
    pid = fork();
    if (pid == 0) {
      dup2(fds[1], 1);
      close(fds[0]);
      close(fds[1]);
      execlp("dbus-daemon", "dbus-daemon", "--session", "--nofork",
             "--print-address=1", static_cast<char*>(nullptr));
      _exit(127);
    }
    close(fds[1]);
    if (pid < 0) {
      close(fds[0]);
      return false;
    }
    char c;
    while (read(fds[0], &c, 1) == 1 && c != '\n') address.push_back(c);
    close(fds[0]);
    if (address.empty()) stop();
    return !address.empty();
  }

  void stop() {
    if (pid <= 1) return;
    kill(pid, SIGTERM);
    waitpid(pid, nullptr, 0);
    pid = -1;
  }

  ~ChildBus() { stop(); }
};

bool init_fake_on(FakeIbus& fake, const std::string& address) {
  return fake.init_at(address);
}

struct XWindow {
  xcb_connection_t* conn = nullptr;
  xcb_window_t root = 0;
  xcb_keycode_t key_a = 0, key_b = 0, key_c = 0;
  xcb_keycode_t key_p = 0, key_tab = 0, key_w = 0;
  std::unique_ptr<kumiko::Window> window;

  bool open(kumiko::WindowDelegate& delegate, const char* title) {
    if (!std::getenv("DISPLAY")) {
      std::printf("no display, skipped\n");
      return false;
    }
    conn = xcb_connect(nullptr, nullptr);
    if (!conn || xcb_connection_has_error(conn)) return false;
    xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(conn));
    if (!it.rem) return false;
    root = it.data->root;
    key_a = find_keycode(conn, XKB_KEY_a);
    key_b = find_keycode(conn, XKB_KEY_b);
    key_c = find_keycode(conn, XKB_KEY_c);
    key_p = find_keycode(conn, XKB_KEY_p);
    key_tab = find_keycode(conn, XKB_KEY_Tab);
    key_w = find_keycode(conn, XKB_KEY_w);
    kumiko::WindowDesc desc;
    desc.title = title;
    desc.width = 320;
    desc.height = 200;
    window = kumiko::Window::create(desc, delegate);
    if (!window) return false;
    window->show();
    xcb_set_input_focus(conn, XCB_INPUT_FOCUS_PARENT,
                        static_cast<xcb_window_t>(window->native_handle()),
                        XCB_CURRENT_TIME);
    xcb_flush(conn);
    return true;
  }

  void send_key(xcb_keycode_t kc, bool press, uint16_t state = 0) {
    if (!kc) return;
    xcb_key_press_event_t ev{};
    ev.response_type = press ? XCB_KEY_PRESS : XCB_KEY_RELEASE;
    ev.detail = kc;
    ev.event = static_cast<xcb_window_t>(window->native_handle());
    ev.root = root;
    ev.time = XCB_CURRENT_TIME;
    ev.state = state;
    ev.same_screen = 1;
    xcb_send_event(conn, 0,
                   static_cast<xcb_window_t>(window->native_handle()),
                   press ? XCB_EVENT_MASK_KEY_PRESS : XCB_EVENT_MASK_KEY_RELEASE,
                   reinterpret_cast<const char*>(&ev));
    xcb_flush(conn);
  }

  void close() {
    if (window) {
      window->close();
      window.reset();
    }
    if (conn) {
      xcb_disconnect(conn);
      conn = nullptr;
    }
  }
};

void send_key_to(xcb_connection_t* conn, xcb_window_t root,
                 xcb_window_t target, xcb_keycode_t kc, bool press,
                 uint16_t state = 0) {
  if (!conn || !target || !kc) return;
  xcb_key_press_event_t ev{};
  ev.response_type = press ? XCB_KEY_PRESS : XCB_KEY_RELEASE;
  ev.detail = kc;
  ev.event = target;
  ev.root = root;
  ev.time = XCB_CURRENT_TIME;
  ev.state = state;
  ev.same_screen = 1;
  xcb_send_event(conn, 0, target,
                 press ? XCB_EVENT_MASK_KEY_PRESS : XCB_EVENT_MASK_KEY_RELEASE,
                 reinterpret_cast<const char*>(&ev));
  xcb_flush(conn);
}

void send_button_to(xcb_connection_t* conn, xcb_window_t root,
                    xcb_window_t target, uint8_t detail, bool press,
                    int16_t x, int16_t y, uint32_t time = 0) {
  if (!conn || !target) return;
  xcb_button_press_event_t ev{};
  ev.response_type = press ? XCB_BUTTON_PRESS : XCB_BUTTON_RELEASE;
  ev.detail = detail;
  ev.event = target;
  ev.root = root;
  ev.event_x = x;
  ev.event_y = y;
  ev.time = time;
  ev.same_screen = 1;
  xcb_send_event(conn, 0, target,
                 press ? XCB_EVENT_MASK_BUTTON_PRESS
                       : XCB_EVENT_MASK_BUTTON_RELEASE,
                 reinterpret_cast<const char*>(&ev));
  xcb_flush(conn);
}

bool create_focus_sink(xcb_connection_t* conn, xcb_window_t root,
                       xcb_window_t* out) {
  if (!conn || !out) return false;
  const xcb_window_t sink = xcb_generate_id(conn);
  const uint32_t values[] = {1, XCB_EVENT_MASK_STRUCTURE_NOTIFY};
  const uint32_t mask = XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK;
  xcb_create_window(conn, XCB_COPY_FROM_PARENT, sink, root, -10, -10, 1, 1,
                    0, XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT,
                    mask, values);
  xcb_map_window(conn, sink);
  xcb_flush(conn);
  while (xcb_generic_event_t* event = xcb_wait_for_event(conn)) {
    const uint8_t type = event->response_type & ~0x80;
    const bool mapped =
        type == XCB_MAP_NOTIFY &&
        reinterpret_cast<xcb_map_notify_event_t*>(event)->event == sink;
    free(event);
    if (mapped) {
      *out = sink;
      return true;
    }
  }
  return false;
}

struct PreeditWindow {
  xcb_connection_t* conn = nullptr;
  xcb_window_t root = 0;
  xcb_window_t win = 0;
  xcb_window_t focus_sink = 0;
  xcb_keycode_t key_a = 0;
  std::unique_ptr<kumiko::Widget> widget;
  kumiko::TextField* field = nullptr;
  kumiko::TextArea* area = nullptr;
  kumiko::TextField* password = nullptr;

  bool open(const char* title) {
    if (!std::getenv("DISPLAY")) {
      std::printf("no display, skipped\n");
      return false;
    }
    conn = xcb_connect(nullptr, nullptr);
    if (!conn || xcb_connection_has_error(conn)) {
      if (conn) xcb_disconnect(conn);
      conn = nullptr;
      return false;
    }
    xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(conn));
    if (!it.rem) {
      xcb_disconnect(conn);
      conn = nullptr;
      return false;
    }
    root = it.data->root;
    key_a = find_keycode(conn, XKB_KEY_a);
    if (!create_focus_sink(conn, root, &focus_sink)) {
      xcb_disconnect(conn);
      conn = nullptr;
      return false;
    }
    kumiko::WindowDesc desc;
    desc.title = title;
    desc.width = 420;
    desc.height = 260;
    widget = kumiko::Widget::create(desc);
    if (!widget) {
      xcb_disconnect(conn);
      conn = nullptr;
      return false;
    }
    field = widget->root().add_child(std::make_unique<kumiko::TextField>());
    field->set_bounds({10, 10, 260, 28});
    area = widget->root().add_child(std::make_unique<kumiko::TextArea>());
    area->set_bounds({10, 50, 300, 100});
    password = widget->root().add_child(std::make_unique<kumiko::TextField>());
    password->set_bounds({10, 170, 260, 28});
    password->set_password(true);
    widget->root().set_focus(field);
    win = static_cast<xcb_window_t>(widget->window()->native_handle());
    const uint32_t position[2] = {140, 90};
    xcb_configure_window(conn, win, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y,
                         position);
    xcb_flush(conn);
    widget->show();
    xcb_set_input_focus(conn, XCB_INPUT_FOCUS_PARENT, win, XCB_CURRENT_TIME);
    xcb_flush(conn);
    return true;
  }

  void click(int x, int y, uint32_t time) {
    send_button_to(conn, root, win, 1, true, static_cast<int16_t>(x),
                   static_cast<int16_t>(y), time);
    send_button_to(conn, root, win, 1, false, static_cast<int16_t>(x),
                   static_cast<int16_t>(y), time);
  }

  void focus_out() {
    xcb_set_input_focus(conn, XCB_INPUT_FOCUS_PARENT, focus_sink,
                        XCB_CURRENT_TIME);
    xcb_flush(conn);
  }

  void focus_in() {
    xcb_set_input_focus(conn, XCB_INPUT_FOCUS_PARENT, win, XCB_CURRENT_TIME);
    xcb_flush(conn);
  }

  void close() {
    widget.reset();
    if (conn) {
      if (focus_sink) {
        xcb_destroy_window(conn, focus_sink);
        xcb_flush(conn);
        focus_sink = 0;
      }
      xcb_disconnect(conn);
      conn = nullptr;
    }
  }
};

bool window_origin(xcb_connection_t* conn, xcb_window_t root,
                   xcb_window_t win, int* x, int* y) {
  if (!conn || !win) return false;
  xcb_translate_coordinates_cookie_t ck =
      xcb_translate_coordinates(conn, win, root, 0, 0);
  xcb_translate_coordinates_reply_t* reply =
      xcb_translate_coordinates_reply(conn, ck, nullptr);
  if (!reply) return false;
  *x = reply->dst_x;
  *y = reply->dst_y;
  free(reply);
  return true;
}

int run_dead(Checks& checks) {
  ChildBus bus;
  if (!bus.start()) {
    std::printf("FAIL: could not start private bus\n");
    return 1;
  }
  FakeIbus fake;
  if (!init_fake_on(fake, bus.address)) {
    std::printf("FAIL: could not start fake IBus\n");
    return 1;
  }
  setenv("IBUS_ADDRESS", bus.address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  ReviewDelegate delegate;
  delegate.current = &delegate.a;
  XWindow x;
  if (!x.open(delegate, "kk ibus dead test")) return kSkipped;

  int stage = 0;
  int failures = 0;
  bool asked_quit = false;
  bool run_returned = false;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] {
    asked_quit = true;
    kumiko::quit();
  };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        if (stage == 0) {
          fake.dispatch();
          if (fake.focus_in_count >= 1) {
            bus.stop();
            stage = 1;
            mark = Clock::now();
          } else if (since(started) > 5.0) {
            checks.check(false, "IBus focused before daemon stopped");
            ++failures;
            finish();
          }
        } else if (stage == 1) {
          if (since(mark) > 0.2) {
            x.send_key(x.key_a, true);
            x.send_key(x.key_a, false);
            stage = 2;
            mark = Clock::now();
          }
        } else if (stage == 2) {
          if (delegate.keys.size() >= 3) {
            checks.check(delegate.keys ==
                             std::vector<std::string>{"down:65", "char:a",
                                                      "up:65"},
                         "plain key input still delivered after IBus dies");
            finish();
          } else if (since(mark) > 3.0) {
            checks.check(false, "plain key delivered after IBus dies");
            ++failures;
            finish();
          }
        }
      },
      true);
  const int rc = kumiko::run();
  run_returned = true;
  if (rc != 0) {
    checks.check(false, "event loop keeps running after IBus disconnects");
    ++failures;
  }
  if (!asked_quit) {
    checks.check(false, "event loop returned only when asked");
    ++failures;
  }
  (void)run_returned;
  kumiko::cancel_timer(timer);
  x.close();
  return (failures || checks.failures) ? 1 : 0;
}

int run_quit(Checks& checks) {
  const char* tmp = std::getenv("TMPDIR");
  std::filesystem::path base =
      (tmp && *tmp) ? std::filesystem::path(tmp)
                    : std::filesystem::temp_directory_path();
  std::error_code ec;
  std::filesystem::create_directories(base, ec);
  const std::string tmpl = (base / "kk-ibus-quit-XXXXXX").string();
  std::vector<char> buf(tmpl.begin(), tmpl.end());
  buf.push_back('\0');
  char* made = mkdtemp(buf.data());
  if (!made) {
    std::printf("FAIL: could not create temp dir\n");
    return 1;
  }
  const std::filesystem::path dir = made;
  const std::filesystem::path socket_path = dir / "silent.sock";
  int silent = socket(AF_UNIX, SOCK_STREAM, 0);
  sockaddr_un sa{};
  sa.sun_family = AF_UNIX;
  std::snprintf(sa.sun_path, sizeof(sa.sun_path), "%s",
                socket_path.string().c_str());
  if (silent < 0 ||
      bind(silent, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0 ||
      listen(silent, 4) != 0) {
    std::printf("FAIL: could not create silent socket\n");
    if (silent >= 0) close(silent);
    std::filesystem::remove_all(dir, ec);
    return 1;
  }
  const std::string address = "unix:path=" + socket_path.string();
  setenv("IBUS_ADDRESS", address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  ReviewDelegate delegate;
  delegate.current = &delegate.a;
  XWindow x;
  if (!x.open(delegate, "kk ibus quit test")) {
    close(silent);
    std::filesystem::remove_all(dir, ec);
    return kSkipped;
  }

  bool asked_quit = false;
  Clock::time_point quit_at = Clock::now();
  const Clock::time_point started = quit_at;
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        if (!asked_quit && since(started) > 0.4) {
          asked_quit = true;
          quit_at = Clock::now();
          kumiko::quit();
        }
      },
      true);
  const int rc = kumiko::run();
  const double elapsed = since(quit_at);
  checks.check(asked_quit, "quit requested by the user");
  checks.check(rc == 0, "event loop exits cleanly while IBus never answers");
  checks.check(elapsed < 2.0,
               "event loop does not wait for a blocked IBus handshake");
  if (elapsed >= 2.0)
    std::printf("  quit took %.2f s\n", elapsed);
  kumiko::cancel_timer(timer);
  x.close();
  close(silent);
  std::filesystem::remove_all(dir, ec);
  return checks.failures ? 1 : 0;
}

int run_hang(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  ReviewDelegate delegate;
  delegate.current = &delegate.a;
  XWindow x;
  if (!x.open(delegate, "kk ibus hang test")) return kSkipped;

  int stage = 0;
  int downs = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  bool finished = false;
  auto finish = [&] {
    finished = true;
    kumiko::quit();
  };
  auto count_downs = [&] {
    int n = 0;
    for (const kumiko::KeyEvent& e : delegate.events)
      if (e.kind == kumiko::KeyKind::Down) ++n;
    return n;
  };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 12.0) {
          checks.check(false, "hang test finished before timeout");
          finish();
          return;
        }
        if (stage == 0) {
          if (fake.focus_in_count >= 1 && !fake.cursors.empty()) {
            x.send_key(x.key_a, true);
            x.send_key(x.key_b, true);
            x.send_key(x.key_c, true);
            mark = Clock::now();
            stage = 1;
          }
        } else if (stage == 1) {
          const double elapsed = since(mark);
          if (count_downs() >= 3) {
            checks.check(
                delegate.keys ==
                    std::vector<std::string>{"down:65", "char:a", "down:66",
                                             "char:b", "down:67", "char:c"},
                "queued keys delivered in order after one timeout");
            checks.check(elapsed < 2.2,
                         "later keys delivered after one timeout, not each");
            checks.check(fake.keys.size() == 1,
                         "later keys bypass IBus while it is unresponsive");
            x.send_key(x.key_a, true);
            mark = Clock::now();
            stage = 2;
          } else if (elapsed > 2.2) {
            checks.check(false,
                         "queued keys delivered after one timeout, not each");
            if (elapsed > 2.2) std::printf("  downs=%d after %.2f s\n",
                                           count_downs(), elapsed);
            mark = Clock::now();
            finish();
            stage = 9;
          }
        } else if (stage == 2) {
          if (count_downs() >= 4) {
            checks.check(since(mark) < 0.5,
                         "new keys bypass IBus immediately while hung");
            checks.check(fake.keys.size() == 1,
                         "hung request was not retried through IBus");
            fake.reply_key(false);
            mark = Clock::now();
            stage = 3;
          } else if (since(mark) > 0.5) {
            checks.check(false, "new key delivered while IBus is hung");
            finish();
            stage = 9;
          }
        } else if (stage == 3) {
          if (since(mark) > 0.25) {
            x.send_key(x.key_a, true);
            mark = Clock::now();
            stage = 4;
          }
        } else if (stage == 4) {
          if (fake.keys.size() >= 2) {
            checks.check(count_downs() == 4,
                         "answered IBus is offered new keys again");
            fake.reply_key(true);
            mark = Clock::now();
            stage = 5;
          } else if (since(mark) > 1.0) {
            checks.check(false, "IBus offered new keys after it answers");
            finish();
            stage = 9;
          }
        } else if (stage == 5) {
          if (since(mark) > 0.15) {
            checks.check(count_downs() == 4,
                         "timed-out key reply is not delivered twice");
            checks.check(delegate.keys.size() == 8,
                         "recovered key consumed by IBus is not inserted");
            finish();
            stage = 9;
          }
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  x.close();
  checks.check(rc == 0, "hang test event loop exits cleanly");
  (void)downs;
  return checks.failures ? 1 : 0;
}

int run_forward(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  ReviewDelegate delegate;
  delegate.current = &delegate.a;
  XWindow x;
  if (!x.open(delegate, "kk ibus forward test")) return kSkipped;

  int stage = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 8.0) {
          checks.check(false, "forward test finished before timeout");
          finish();
          stage = 9;
          return;
        }
        if (stage == 0) {
          if (fake.focus_in_count >= 1 && !fake.cursors.empty()) {
            x.send_key(x.key_a, true);
            stage = 1;
          }
        } else if (stage == 1) {
          if (!fake.keys.empty()) {
            const FakeIbus::KeyCall call = fake.keys[0];
            fake.emit_forward_key(XKB_KEY_a, call.keycode, XCB_MOD_MASK_SHIFT);
            fake.emit_forward_key(XKB_KEY_a, call.keycode,
                                  XCB_MOD_MASK_SHIFT | (1u << 30));
            fake.reply_key(true);
            mark = Clock::now();
            stage = 2;
          }
        } else if (stage == 2) {
          if (delegate.keys.size() >= 3) {
            checks.check(delegate.keys ==
                             std::vector<std::string>{"down:65", "char:A",
                                                      "up:65"},
                         "forwarded press and release follow normal key path");
            bool modifiers_ok = delegate.events.size() == 3;
            if (modifiers_ok) {
              modifiers_ok =
                  delegate.events[0].kind == kumiko::KeyKind::Down &&
                  delegate.events[0].vk == 65 && delegate.events[0].shift &&
                  !delegate.events[0].ctrl && !delegate.events[0].alt;
              modifiers_ok = modifiers_ok &&
                             delegate.events[1].kind == kumiko::KeyKind::Char &&
                             delegate.events[1].ch == U'A';
              modifiers_ok =
                  modifiers_ok &&
                  delegate.events[2].kind == kumiko::KeyKind::Up &&
                  delegate.events[2].vk == 65 && delegate.events[2].shift;
            }
            checks.check(modifiers_ok, "forwarded key keeps its modifiers");
            checks.check(fake.keys.size() == 1,
                         "forwarded key is not offered to IBus again");
            finish();
            stage = 9;
          } else if (since(mark) > 0.5) {
            checks.check(false, "forwarded key delivered to the window");
            finish();
            stage = 9;
          }
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  x.close();
  checks.check(rc == 0, "forward test event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_switch(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  ReviewDelegate delegate;
  delegate.current = &delegate.a;
  XWindow x;
  if (!x.open(delegate, "kk ibus switch test")) return kSkipped;

  int stage = 0;
  int reset_before_cancel = 0;
  int reset_before_switch = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 8.0) {
          checks.check(false, "switch test finished before timeout");
          finish();
          stage = 9;
          return;
        }
        if (stage == 0) {
          if (fake.focus_in_count >= 1 && !fake.cursors.empty()) {
            reset_before_cancel = fake.reset_count;
            fake.emit_preedit("ni", 2, true);
            stage = 1;
          }
        } else if (stage == 1) {
          if (delegate.a.composing && delegate.a.preedit == "ni") {
            delegate.a.ime_composition_cancel();
            mark = Clock::now();
            stage = 2;
          }
        } else if (stage == 2) {
          if (since(mark) > 0.1) {
            checks.check(fake.reset_count > reset_before_cancel,
                         "widget-cancelled composition resets IBus");
            fake.emit_preedit("ka", 1, true);
            stage = 3;
          }
        } else if (stage == 3) {
          if (delegate.a.composing && delegate.a.preedit == "ka") {
            reset_before_switch = fake.reset_count;
            delegate.current = &delegate.b;
            mark = Clock::now();
            stage = 4;
          }
        } else if (stage == 4) {
          if (since(mark) > 0.1) {
            checks.check(fake.reset_count > reset_before_switch,
                         "moving the IM target resets IBus");
            delegate.a.ime_composition_cancel();
            finish();
            stage = 9;
          }
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  x.close();
  checks.check(rc == 0, "switch test event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_password(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  ReviewDelegate delegate;
  delegate.a.password = true;
  delegate.current = &delegate.a;
  XWindow x;
  if (!x.open(delegate, "kk ibus password test")) return kSkipped;

  int stage = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 8.0) {
          checks.check(false, "password test finished before timeout");
          finish();
          stage = 9;
          return;
        }
        if (stage == 0) {
          if (fake.create_count >= 1) {
            mark = Clock::now();
            stage = 1;
          }
        } else if (stage == 1) {
          if (since(mark) > 0.15) {
            x.send_key(x.key_a, true);
            x.send_key(x.key_a, false);
            mark = Clock::now();
            stage = 2;
          }
        } else if (stage == 2) {
          if (delegate.keys.size() >= 3 || !fake.keys.empty()) {
            checks.check(fake.focus_in_count == 0,
                         "password target never focuses IBus");
            checks.check(fake.keys.empty(),
                         "password keys are not offered to IBus");
            checks.check(delegate.keys ==
                             std::vector<std::string>{"down:65", "char:a",
                                                      "up:65"},
                         "password keys go straight to the app");
            finish();
            stage = 9;
          } else if (since(mark) > 1.0) {
            checks.check(false, "password key delivered to the app");
            checks.check(fake.keys.empty(), "password keys bypass IBus");
            finish();
            stage = 9;
          }
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  x.close();
  checks.check(rc == 0, "password test event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_autotype(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  ReviewDelegate delegate;
  delegate.b.password = true;
  delegate.tab_moves = true;
  delegate.current = &delegate.a;
  XWindow x;
  if (!x.open(delegate, "kk ibus autotype test")) return kSkipped;

  int stage = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  auto has_down = [&](uint32_t vk) {
    for (const kumiko::KeyEvent& e : delegate.events)
      if (e.kind == kumiko::KeyKind::Down && e.vk == vk) return true;
    return false;
  };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 10.0) {
          checks.check(false, "autotype test finished before timeout");
          finish();
          stage = 9;
          return;
        }
        if (stage == 0) {
          if (fake.focus_in_count >= 1 && !fake.cursors.empty()) {
            x.send_key(x.key_a, true);
            x.send_key(x.key_tab, true);
            x.send_key(x.key_p, true);
            mark = Clock::now();
            stage = 1;
          }
        } else if (stage == 1) {
          if (fake.keys.size() >= 1) {
            checks.check(fake.keys[0].keyval == XKB_KEY_a,
                         "first key reaches IBus before the password field");
            fake.reply_key(false);
            mark = Clock::now();
            stage = 2;
          } else if (since(mark) > 2.0) {
            checks.check(false, "first key reaches IBus");
            finish();
            stage = 9;
          }
        } else if (stage == 2) {
          if (fake.keys.size() >= 2) {
            checks.check(fake.keys[1].keyval == XKB_KEY_Tab,
                         "Tab reaches IBus while the name field has focus");
            fake.reply_key(false);
            mark = Clock::now();
            stage = 3;
          } else if (since(mark) > 2.0) {
            checks.check(false, "Tab reaches IBus");
            finish();
            stage = 9;
          }
        } else if (stage == 3) {
          if (since(mark) > 0.05) {
            checks.check(delegate.current == &delegate.b,
                         "Tab delivery moved focus to the password field");
            x.send_key(x.key_w, true);
            mark = Clock::now();
            stage = 4;
          }
        } else if (stage == 4) {
          if (has_down(87)) {
            const bool only_a_and_tab =
                fake.keys.size() == 2 &&
                fake.keys[0].keyval == XKB_KEY_a &&
                fake.keys[1].keyval == XKB_KEY_Tab;
            checks.check(only_a_and_tab,
                         "password keys are never sent to IBus");
            std::vector<uint32_t> downs;
            for (const kumiko::KeyEvent& e : delegate.events)
              if (e.kind == kumiko::KeyKind::Down) downs.push_back(e.vk);
            const std::vector<uint32_t> expected = {
                65u, static_cast<uint32_t>(kumiko::kKeyTab), 80u, 87u};
            checks.check(downs == expected,
                         "delivered order equals typed order a Tab p w");
            finish();
            stage = 9;
          } else if (since(mark) > 1.0) {
            checks.check(false, "password key delivered after focus move");
            finish();
            stage = 9;
          }
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  x.close();
  checks.check(rc == 0, "autotype test event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_reconnect(Checks& checks) {
  const char* tmp = std::getenv("TMPDIR");
  std::filesystem::path base =
      (tmp && *tmp) ? std::filesystem::path(tmp)
                    : std::filesystem::temp_directory_path();
  std::error_code ec;
  std::filesystem::create_directories(base, ec);
  const std::string tmpl = (base / "kk-ibus-reconnect-XXXXXX").string();
  std::vector<char> buf(tmpl.begin(), tmpl.end());
  buf.push_back('\0');
  char* made = mkdtemp(buf.data());
  if (!made) {
    std::printf("FAIL: could not create temp dir\n");
    return 1;
  }
  const std::filesystem::path dir = made;
  const std::filesystem::path address_file = dir / "ibus-address";
  unsetenv("IBUS_ADDRESS");
  setenv("IBUS_ADDRESS_FILE", address_file.string().c_str(), 1);

  ReviewDelegate delegate;
  delegate.current = &delegate.a;
  XWindow x;
  if (!x.open(delegate, "kk ibus reconnect test")) {
    std::filesystem::remove_all(dir, ec);
    return kSkipped;
  }

  ChildBus bus1;
  ChildBus bus2;
  std::unique_ptr<FakeIbus> fake1;
  std::unique_ptr<FakeIbus> fake2;
  std::unique_ptr<FakeIbus> fake3;
  int stage = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  auto write_address = [&](const std::string& address) {
    std::ofstream out(address_file.string(), std::ios::trunc);
    out << "IBUS_ADDRESS=" << address << "\n";
    out.close();
  };

  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        if (fake1) fake1->dispatch();
        if (fake2) fake2->dispatch();
        if (fake3) fake3->dispatch();
        if (since(started) > 20.0) {
          checks.check(false, "reconnect test finished before timeout");
          finish();
          stage = 9;
          return;
        }
        if (stage == 0) {
          if (since(mark) > 0.2) {
            bool ok = false;
            if (bus1.start()) {
              fake1 = std::make_unique<FakeIbus>();
              if (init_fake_on(*fake1, bus1.address)) {
                write_address(bus1.address);
                ok = true;
              }
            }
            if (!ok) {
              checks.check(false, "first fake IBus starts");
              finish();
              stage = 9;
              return;
            }
            mark = Clock::now();
            stage = 1;
          }
        } else if (stage == 1) {
          if (fake1 && fake1->focus_in_count >= 1) {
            checks.check(fake1->create_count >= 1,
                         "IBus started after the app is connected");
            bus1.stop();
            fake1.reset();
            bool ok = false;
            if (bus2.start()) {
              fake2 = std::make_unique<FakeIbus>();
              if (init_fake_on(*fake2, bus2.address)) {
                write_address(bus2.address);
                ok = true;
              }
            }
            if (!ok) {
              checks.check(false, "second fake IBus starts");
              finish();
              stage = 9;
              return;
            }
            mark = Clock::now();
            stage = 2;
          } else if (since(mark) > 6.0) {
            checks.check(false, "IBus started after the app is connected");
            finish();
            stage = 9;
          }
        } else if (stage == 2) {
          if (fake2 && fake2->focus_in_count >= 1) {
            checks.check(fake2->create_count >= 1,
                         "IBus restart reconnects without restarting the app");
            x.send_key(x.key_b, true);
            mark = Clock::now();
            stage = 3;
          } else if (since(mark) > 6.0) {
            checks.check(false,
                         "IBus restart reconnects without restarting the app");
            finish();
            stage = 9;
          }
        } else if (stage == 3) {
          if (fake2 && !fake2->keys.empty()) {
            checks.check(fake2->keys[0].keyval == XKB_KEY_b,
                         "reconnected IBus receives keys");
            fake2->reply_key(true);
            mark = Clock::now();
            stage = 4;
          } else if (since(mark) > 2.0) {
            checks.check(false, "reconnected IBus receives keys");
            finish();
            stage = 9;
          }
        } else if (stage == 4) {
          if (since(mark) > 0.1) {
            fake2.reset();
            mark = Clock::now();
            stage = 5;
          }
        } else if (stage == 5) {
          if (since(mark) > 0.05) {
            fake3 = std::make_unique<FakeIbus>();
            if (!init_fake_on(*fake3, bus2.address)) {
              checks.check(false, "replacement fake IBus starts on same bus");
              finish();
              stage = 9;
              return;
            }
            mark = Clock::now();
            stage = 6;
          }
        } else if (stage == 6) {
          if (fake3 && fake3->focus_in_count >= 1) {
            checks.check(fake3->create_count >= 1,
                         "IBus service restart on the same bus reconnects");
            x.send_key(x.key_c, true);
            mark = Clock::now();
            stage = 7;
          } else if (since(mark) > 6.0) {
            checks.check(false,
                         "IBus service restart on the same bus reconnects");
            finish();
            stage = 9;
          }
        } else if (stage == 7) {
          if (fake3 && !fake3->keys.empty()) {
            checks.check(fake3->keys[0].keyval == XKB_KEY_c,
                         "restarted IBus service receives keys");
            fake3->reply_key(true);
            mark = Clock::now();
            stage = 8;
          } else if (since(mark) > 2.0) {
            checks.check(false, "restarted IBus service receives keys");
            finish();
            stage = 9;
          }
        } else if (stage == 8) {
          if (since(mark) > 0.1) finish();
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  x.close();
  fake1.reset();
  fake2.reset();
  fake3.reset();
  bus1.stop();
  bus2.stop();
  std::filesystem::remove_all(dir, ec);
  checks.check(rc == 0, "reconnect test event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_repeat(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  ReviewDelegate delegate;
  delegate.current = &delegate.a;
  XWindow x;
  if (!x.open(delegate, "kk ibus repeat test")) return kSkipped;

  int stage = 0;
  size_t events_before = 0;
  bool timed_out = false;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  auto fail_timeout = [&](const char* what) {
    checks.check(false, what);
    finish();
    stage = 99;
  };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 15.0) {
          fail_timeout("repeat test finished before timeout");
          return;
        }
        switch (stage) {
          case 0:
            if (fake.focus_in_count >= 1 && !fake.cursors.empty()) {
              events_before = delegate.events.size();
              x.send_key(x.key_a, true);
              mark = Clock::now();
              stage = 1;
            }
            break;
          case 1:
            if (fake.keys.size() >= 1) {
              fake.reply_key(false);
              mark = Clock::now();
              stage = 2;
            } else if (since(mark) > 2.0) {
              fail_timeout("initial key reached IBus");
            }
            break;
          case 2:
            if (delegate.events.size() > events_before) {
              const auto& e = delegate.events[events_before];
              checks.check(e.kind == kumiko::KeyKind::Down && e.vk == 65 &&
                               !e.repeat,
                           "queued initial press keeps repeat false");
              events_before = delegate.events.size();
              x.send_key(x.key_a, true);  // detectable auto-repeat
              mark = Clock::now();
              stage = 3;
            } else if (since(mark) > 2.0) {
              fail_timeout("initial key delivered after reply");
            }
            break;
          case 3:
            if (fake.keys.size() >= 2) {
              fake.reply_key(false);
              mark = Clock::now();
              stage = 4;
            } else if (since(mark) > 2.0) {
              fail_timeout("repeated key reached IBus");
            }
            break;
          case 4:
            if (delegate.events.size() > events_before) {
              const auto& e = delegate.events[events_before];
              checks.check(e.kind == kumiko::KeyKind::Down && e.vk == 65 &&
                               e.repeat,
                           "queued repeated press keeps repeat true");
              events_before = delegate.events.size();
              x.send_key(x.key_a, false);
              mark = Clock::now();
              stage = 5;
            } else if (since(mark) > 2.0) {
              fail_timeout("repeated key delivered after reply");
            }
            break;
          case 5:
            if (fake.keys.size() >= 3) {
              fake.reply_key(false);
              mark = Clock::now();
              stage = 6;
            } else if (since(mark) > 2.0) {
              fail_timeout("release reached IBus");
            }
            break;
          case 6:
            if (delegate.events.size() > events_before) {
              const auto& e = delegate.events[events_before];
              checks.check(e.kind == kumiko::KeyKind::Up && e.vk == 65 &&
                               !e.repeat,
                           "queued release keeps repeat false");
              events_before = delegate.events.size();
              x.send_key(x.key_a, true);
              mark = Clock::now();
              stage = 7;
            } else if (since(mark) > 2.0) {
              fail_timeout("release delivered after reply");
            }
            break;
          case 7:
            if (fake.keys.size() >= 4) {
              fake.reply_key(false);
              mark = Clock::now();
              stage = 8;
            } else if (since(mark) > 2.0) {
              fail_timeout("fresh press reached IBus");
            }
            break;
          case 8:
            if (delegate.events.size() > events_before) {
              const auto& e = delegate.events[events_before];
              checks.check(e.kind == kumiko::KeyKind::Down && e.vk == 65 &&
                               !e.repeat,
                           "fresh press after release keeps repeat false");
              events_before = delegate.events.size();
              x.send_key(x.key_a, true);  // repeat, left unanswered
              mark = Clock::now();
              stage = 9;
            } else if (since(mark) > 2.0) {
              fail_timeout("fresh press delivered after reply");
            }
            break;
          case 9:
            if (fake.keys.size() >= 5) {
              mark = Clock::now();
              timed_out = true;
              stage = 10;
            } else if (since(mark) > 2.0) {
              fail_timeout("unanswered repeat key reached IBus");
            }
            break;
          case 10:
            if (delegate.events.size() > events_before) {
              const auto& e = delegate.events[events_before];
              checks.check(e.kind == kumiko::KeyKind::Down && e.vk == 65 &&
                               e.repeat,
                           "timed-out repeated press keeps repeat true");
              checks.check(timed_out && since(mark) >= 0.8 &&
                               since(mark) < 4.0,
                           "unanswered repeated key delivered after timeout");
              finish();
              stage = 99;
            } else if (since(mark) > 4.0) {
              fail_timeout("unanswered repeated key delivered after timeout");
            }
            break;
          default:
            break;
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  x.close();
  checks.check(rc == 0, "repeat test event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_repeat_forward(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  ReviewDelegate delegate;
  delegate.current = &delegate.a;
  XWindow x;
  if (!x.open(delegate, "kk ibus repeat forward test")) return kSkipped;

  int stage = 0;
  size_t events_before = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 10.0) {
          checks.check(false, "repeat forward test finished before timeout");
          finish();
          stage = 99;
          return;
        }
        if (stage == 0) {
          if (fake.focus_in_count >= 1 && !fake.cursors.empty()) {
            events_before = delegate.events.size();
            x.send_key(x.key_a, true);
            mark = Clock::now();
            stage = 1;
          }
        } else if (stage == 1) {
          if (fake.keys.size() >= 1) {
            fake.reply_key(false);
            mark = Clock::now();
            stage = 2;
          } else if (since(mark) > 2.0) {
            checks.check(false, "forward repeat initial key reached IBus");
            finish();
            stage = 99;
          }
        } else if (stage == 2) {
          if (delegate.events.size() > events_before) {
            events_before = delegate.events.size();
            x.send_key(x.key_a, true);  // repeat press, no release
            mark = Clock::now();
            stage = 3;
          } else if (since(mark) > 2.0) {
            checks.check(false, "forward repeat initial key delivered");
            finish();
            stage = 99;
          }
        } else if (stage == 3) {
          if (fake.keys.size() >= 2) {
            const FakeIbus::KeyCall call = fake.keys[1];
            fake.emit_forward_key(XKB_KEY_a, call.keycode, 0);
            fake.emit_forward_key(XKB_KEY_a, call.keycode, 1u << 30);
            fake.reply_key(true);
            mark = Clock::now();
            stage = 4;
          } else if (since(mark) > 2.0) {
            checks.check(false, "forward repeat key reached IBus");
            finish();
            stage = 99;
          }
        } else if (stage == 4) {
          if (delegate.events.size() >= events_before + 3) {
            const auto& down = delegate.events[events_before];
            const auto& ch = delegate.events[events_before + 1];
            const auto& up = delegate.events[events_before + 2];
            checks.check(down.kind == kumiko::KeyKind::Down && down.vk == 65 &&
                             down.repeat,
                         "forwarded repeated press keeps repeat true");
            checks.check(ch.kind == kumiko::KeyKind::Char && ch.ch == U'a',
                         "forwarded press still emits its character");
            checks.check(up.kind == kumiko::KeyKind::Up && up.vk == 65 &&
                             !up.repeat,
                         "forwarded release keeps repeat false");
            checks.check(fake.keys.size() == 2,
                         "forwarded key is not offered to IBus again");
            finish();
            stage = 99;
          } else if (since(mark) > 2.0) {
            checks.check(false, "forwarded repeated key delivered");
            finish();
            stage = 99;
          }
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  x.close();
  checks.check(rc == 0, "repeat forward test event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_space_repeat(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  if (!std::getenv("DISPLAY")) {
    std::printf("no display, skipped\n");
    return kSkipped;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  xcb_connection_t* conn = xcb_connect(nullptr, nullptr);
  if (!conn || xcb_connection_has_error(conn)) {
    if (conn) xcb_disconnect(conn);
    return kSkipped;
  }
  xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(conn));
  if (!it.rem) {
    xcb_disconnect(conn);
    return kSkipped;
  }
  const xcb_window_t root = it.data->root;
  const xcb_keycode_t key_space = find_keycode(conn, XKB_KEY_space);
  if (!key_space) {
    checks.check(false, "space keycode available");
    xcb_disconnect(conn);
    return 1;
  }

  kumiko::WindowDesc desc;
  desc.title = "kk ibus space repeat test";
  desc.width = 360;
  desc.height = 160;
  auto widget = kumiko::Widget::create(desc);
  if (!widget) {
    xcb_disconnect(conn);
    return kSkipped;
  }
  auto* button =
      widget->root().add_child(std::make_unique<kumiko::Button>("Edit"));
  button->set_bounds({10, 10, 80, 28});
  auto* field =
      widget->root().add_child(std::make_unique<kumiko::TextField>());
  field->set_bounds({10, 50, 240, 28});
  button->set_on_click([&] { widget->root().set_focus(field); });
  widget->root().set_focus(button);
  const xcb_window_t win =
      static_cast<xcb_window_t>(widget->window()->native_handle());
  const uint32_t position[2] = {120, 80};
  xcb_configure_window(conn, win, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y,
                       position);
  xcb_flush(conn);
  widget->show();
  xcb_set_input_focus(conn, XCB_INPUT_FOCUS_PARENT, win, XCB_CURRENT_TIME);
  xcb_flush(conn);

  int stage = 0;
  bool timed_out = false;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  auto fail_timeout = [&](const char* what) {
    checks.check(false, what);
    finish();
    stage = 99;
  };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 12.0) {
          fail_timeout("space repeat test finished before timeout");
          return;
        }
        if (stage == 0) {
          if (fake.create_count >= 1) {
            send_key_to(conn, root, win, key_space, true);
            mark = Clock::now();
            stage = 1;
          }
        } else if (stage == 1) {
          if (fake.focus_in_count >= 1 && !fake.cursors.empty() &&
              widget->root().focused() == field) {
            checks.check(field->text().empty(),
                         "initial Space moving focus does not type");
            send_key_to(conn, root, win, key_space, true);
            mark = Clock::now();
            stage = 2;
          } else if (since(mark) > 2.0) {
            fail_timeout("Space moved focus to the field and focused IBus");
          }
        } else if (stage == 2) {
          if (fake.keys.size() >= 1) {
            fake.emit_commit(" ");
            fake.reply_key(true);
            mark = Clock::now();
            timed_out = true;
            stage = 3;
          } else if (since(mark) > 2.0) {
            fail_timeout("repeated Space reached IBus");
          }
        } else if (stage == 3) {
          if (timed_out && since(mark) > 0.15) {
            checks.check(field->text().empty(),
                         "committed space of a focused-move repeat is dropped");
            timed_out = false;
            send_key_to(conn, root, win, key_space, true);
            mark = Clock::now();
            stage = 4;
          }
        } else if (stage == 4) {
          if (fake.keys.size() >= 2) {
            fake.emit_commit("a b");
            fake.reply_key(true);
            mark = Clock::now();
            stage = 5;
          } else if (since(mark) > 2.0) {
            fail_timeout("second repeated Space reached IBus");
          }
        } else if (stage == 5) {
          if (field->text() == "a b") {
            checks.check(true,
                         "other committed text with a space is kept");
            field->set_text("");
            send_key_to(conn, root, win, key_space, true);
            mark = Clock::now();
            stage = 6;
          } else if (since(mark) > 1.0) {
            fail_timeout("other committed text with a space is kept");
          }
        } else if (stage == 6) {
          if (fake.keys.size() >= 3) {
            fake.emit_preedit("x", 1, true);
            fake.emit_commit(" ");
            fake.reply_key(true);
            mark = Clock::now();
            stage = 7;
          } else if (since(mark) > 2.0) {
            fail_timeout("preedit-touched repeated Space reached IBus");
          }
        } else if (stage == 7) {
          if (field->text() == " ") {
            checks.check(true, "preedit-touched space commit is kept");
            send_key_to(conn, root, win, key_space, false);
            mark = Clock::now();
            stage = 8;
          } else if (since(mark) > 1.0) {
            fail_timeout("preedit-touched space commit is kept");
          }
        } else if (stage == 8) {
          if (fake.keys.size() >= 4) {
            fake.reply_key(true);
            mark = Clock::now();
            stage = 9;
          } else if (since(mark) > 2.0) {
            fail_timeout("Space release reached IBus");
          }
        } else if (stage == 9) {
          if (since(mark) > 0.05) {
            send_key_to(conn, root, win, key_space, true);
            mark = Clock::now();
            stage = 10;
          }
        } else if (stage == 10) {
          if (fake.keys.size() >= 5) {
            fake.emit_commit(" ");
            fake.reply_key(true);
            mark = Clock::now();
            stage = 11;
          } else if (since(mark) > 2.0) {
            fail_timeout("fresh Space reached IBus");
          }
        } else if (stage == 11) {
          if (field->text() == "  ") {
            checks.check(true, "ordinary space commit is kept");
            finish();
            stage = 99;
          } else if (since(mark) > 1.0) {
            fail_timeout("ordinary space commit is kept");
          }
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  widget.reset();
  xcb_disconnect(conn);
  checks.check(rc == 0, "space repeat test event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

void check_cursor_at(Checks& checks, const FakeIbus& fake,
                     const kumiko::Rect& r, xcb_connection_t* conn,
                     xcb_window_t root, xcb_window_t win, float scale,
                     const char* what) {
  if (fake.cursors.empty()) {
    checks.check(false, what);
    return;
  }
  int ox = 0, oy = 0;
  if (!window_origin(conn, root, win, &ox, &oy)) {
    checks.check(false, what);
    return;
  }
  const auto& c = fake.cursors.back();
  const auto px = [scale](float value) {
    return static_cast<int>(
        std::lround(static_cast<double>(value) * scale));
  };
  const int x = ox + px(r.x);
  const int y = oy + px(r.y);
  const int w = std::max(1, px(r.w));
  const int h = std::max(1, px(r.h));
  checks.check(c.x == x && c.y == y && c.w == w && c.h == h, what);
}

int run_textarea(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  if (!std::getenv("DISPLAY")) {
    std::printf("no display, skipped\n");
    return kSkipped;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  xcb_connection_t* conn = xcb_connect(nullptr, nullptr);
  if (!conn || xcb_connection_has_error(conn)) {
    if (conn) xcb_disconnect(conn);
    return kSkipped;
  }
  xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(conn));
  if (!it.rem) {
    xcb_disconnect(conn);
    return kSkipped;
  }
  const xcb_window_t root = it.data->root;

  kumiko::WindowDesc desc;
  desc.title = "kk ibus textarea test";
  desc.width = 420;
  desc.height = 240;
  auto widget = kumiko::Widget::create(desc);
  if (!widget) {
    xcb_disconnect(conn);
    return kSkipped;
  }
  auto* area =
      widget->root().add_child(std::make_unique<kumiko::TextArea>());
  area->set_bounds({10, 10, 320, 140});
  const std::string initial = "first line\nsecond line";
  area->set_text(initial);
  area->set_caret(initial.find("second") + 3);
  auto* other =
      widget->root().add_child(std::make_unique<kumiko::TextField>());
  other->set_bounds({10, 170, 240, 28});
  widget->root().set_focus(area);
  const xcb_window_t win =
      static_cast<xcb_window_t>(widget->window()->native_handle());
  const uint32_t position[2] = {140, 90};
  xcb_configure_window(conn, win, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y,
                       position);
  xcb_flush(conn);
  widget->show();
  xcb_set_input_focus(conn, XCB_INPUT_FOCUS_PARENT, win, XCB_CURRENT_TIME);
  xcb_flush(conn);
  const float scale = widget->window()->scale_factor();

  int stage = 0;
  size_t cursors_before = 0;
  size_t cursors_before_commit = 0;
  int reset_before_focus = 0;
  int reset_before_set = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  auto fail_timeout = [&](const char* what) {
    checks.check(false, what);
    finish();
    stage = 99;
  };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 12.0) {
          fail_timeout("textarea test finished before timeout");
          return;
        }
        switch (stage) {
          case 0:
            if (fake.focus_in_count >= 1 && !fake.cursors.empty()) {
              const kumiko::Rect r = area->ime_caret_rect();
              checks.check(r.y > 20.0f,
                           "TextArea caret is on the second line");
              check_cursor_at(checks, fake, r, conn, root, win, scale,
                              "TextArea candidate rect starts on second line");
              cursors_before = fake.cursors.size();
              fake.emit_preedit("ni", 2, true);
              mark = Clock::now();
              stage = 1;
            }
            break;
          case 1:
            if (area->ime_composing() &&
                area->ime_composition().text == "ni" &&
                fake.cursors.size() > cursors_before) {
              checks.check(area->text() == initial,
                           "TextArea preedit leaves committed text unchanged");
              check_cursor_at(checks, fake, area->ime_caret_rect(), conn, root,
                              win, scale,
                              "TextArea preedit caret moves candidate rect");
              reset_before_focus = fake.reset_count;
              widget->root().set_focus(other);
              mark = Clock::now();
              stage = 2;
            } else if (since(mark) > 2.0) {
              fail_timeout("TextArea preedit and caret update");
            }
            break;
          case 2:
            if (!area->ime_composing() &&
                fake.reset_count > reset_before_focus) {
              checks.check(!area->ime_composing(),
                           "TextArea focus change clears its preedit");
              checks.check(fake.reset_count > reset_before_focus,
                           "TextArea focus change resets IBus");
              widget->root().set_focus(area);
              mark = Clock::now();
              stage = 3;
            } else if (since(mark) > 2.0) {
              fail_timeout("TextArea focus change reset");
            }
            break;
          case 3:
            if (fake.cursors.size() > cursors_before + 1) {
              fake.emit_preedit("ka", 1, true);
              mark = Clock::now();
              stage = 4;
            } else if (since(mark) > 2.0) {
              fail_timeout("TextArea focus return updates cursor");
            }
            break;
          case 4:
            if (area->ime_composing() &&
                area->ime_composition().text == "ka") {
              reset_before_set = fake.reset_count;
              area->set_text("replaced\nline");
              mark = Clock::now();
              stage = 5;
            } else if (since(mark) > 2.0) {
              fail_timeout("TextArea preedit before set_text");
            }
            break;
          case 5:
            if (area->text() == "replaced\nline" && !area->ime_composing() &&
                fake.reset_count > reset_before_set) {
              checks.check(true,
                           "TextArea set_text during composition clears and resets");
              fake.emit_preedit("ZZ", 2, true);
              mark = Clock::now();
              stage = 6;
            } else if (since(mark) > 2.0) {
              fail_timeout("TextArea set_text during composition reset");
            }
            break;
          case 6:
            if (area->ime_composing() &&
                area->ime_composition().text == "ZZ") {
              cursors_before_commit = fake.cursors.size();
              fake.emit_commit("Z");
              mark = Clock::now();
              stage = 7;
            } else if (since(mark) > 2.0) {
              fail_timeout("TextArea preedit before commit");
            }
            break;
          case 7:
            if (area->text() == "replaced\nlineZ" &&
                !area->ime_composing() &&
                fake.cursors.size() > cursors_before_commit) {
              checks.check(true,
                           "TextArea commit inserts text and clears preedit");
              check_cursor_at(checks, fake, area->ime_caret_rect(), conn, root,
                              win, scale,
                              "TextArea commit updates candidate rect");
              finish();
              stage = 99;
            } else if (since(mark) > 2.0) {
              fail_timeout("TextArea commit");
            }
            break;
          default:
            break;
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  widget.reset();
  xcb_disconnect(conn);
  checks.check(rc == 0, "textarea test event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_click_cancel(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  if (!std::getenv("DISPLAY")) {
    std::printf("no display, skipped\n");
    return kSkipped;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  xcb_connection_t* conn = xcb_connect(nullptr, nullptr);
  if (!conn || xcb_connection_has_error(conn)) {
    if (conn) xcb_disconnect(conn);
    return kSkipped;
  }
  xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(conn));
  if (!it.rem) {
    xcb_disconnect(conn);
    return kSkipped;
  }
  const xcb_window_t root = it.data->root;

  kumiko::WindowDesc desc;
  desc.title = "kk ibus click cancel test";
  desc.width = 360;
  desc.height = 160;
  auto widget = kumiko::Widget::create(desc);
  if (!widget) {
    xcb_disconnect(conn);
    return kSkipped;
  }
  auto* field =
      widget->root().add_child(std::make_unique<kumiko::TextField>());
  field->set_bounds({10, 10, 240, 28});
  widget->root().set_focus(field);
  const xcb_window_t win =
      static_cast<xcb_window_t>(widget->window()->native_handle());
  widget->show();
  xcb_set_input_focus(conn, XCB_INPUT_FOCUS_PARENT, win, XCB_CURRENT_TIME);
  xcb_flush(conn);

  int stage = 0;
  int reset_before = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  auto fail_timeout = [&](const char* what) {
    checks.check(false, what);
    finish();
    stage = 99;
  };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 8.0) {
          fail_timeout("click cancel test finished before timeout");
          return;
        }
        if (stage == 0) {
          if (fake.focus_in_count >= 1 && !fake.cursors.empty()) {
            fake.emit_preedit("ni", 2, true);
            mark = Clock::now();
            stage = 1;
          }
        } else if (stage == 1) {
          if (field->ime_composing() &&
              field->ime_composition().text == "ni") {
            reset_before = fake.reset_count;
            send_button_to(conn, root, win, 1, true, 40, 20);
            mark = Clock::now();
            stage = 2;
          } else if (since(mark) > 2.0) {
            fail_timeout("click cancel preedit shown");
          }
        } else if (stage == 2) {
          if (!field->ime_composing() &&
              fake.reset_count > reset_before) {
            checks.check(true,
                         "left click in a field cancels composition and resets IBus");
            send_button_to(conn, root, win, 1, false, 40, 20);
            finish();
            stage = 99;
          } else if (since(mark) > 2.0) {
            fail_timeout("left click cancels composition and resets IBus");
          }
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  widget.reset();
  xcb_disconnect(conn);
  checks.check(rc == 0, "click cancel test event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_lifetime(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  if (!std::getenv("DISPLAY")) {
    std::printf("no display, skipped\n");
    return kSkipped;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  ReviewDelegate keeper_delegate;
  XWindow keeper;
  if (!keeper.open(keeper_delegate, "kk ibus lifetime keeper")) return kSkipped;
  xcb_window_t focus_sink = 0;
  if (!create_focus_sink(keeper.conn, keeper.root, &focus_sink)) {
    checks.check(false, "lifetime focus sink window created");
    keeper.close();
    return 1;
  }

  enum class Kind {
    KeyDeleteWindow,
    KeyDeleteField,
    BeginDeleteWindow,
    UpdateDeleteWindow,
    HideDeleteWindow,
    CommitDeleteWindow,
    UpdateDeleteField,
    CommitDeleteField,
    LeaveCancelDeleteWindow,
    CloseCancelDeleteWindow,
    ClickCommitDeleteWindow,
    ClickCommitDeleteField,
    FocusLossCommitDeleteWindow,
  };
  static constexpr Kind kKinds[] = {
      Kind::KeyDeleteWindow,
      Kind::KeyDeleteField,
      Kind::BeginDeleteWindow,
      Kind::UpdateDeleteWindow,
      Kind::HideDeleteWindow,
      Kind::CommitDeleteWindow,
      Kind::UpdateDeleteField,
      Kind::CommitDeleteField,
      Kind::LeaveCancelDeleteWindow,
      Kind::CloseCancelDeleteWindow,
      Kind::ClickCommitDeleteWindow,
      Kind::ClickCommitDeleteField,
      Kind::FocusLossCommitDeleteWindow,
  };
  constexpr size_t kCaseCount = sizeof(kKinds) / sizeof(kKinds[0]);

  size_t case_index = 0;
  int phase = 0;
  std::unique_ptr<LifetimeDelegate> delegate;
  std::unique_ptr<kumiko::Window> target;
  xcb_window_t target_win = 0;
  int focus_before = 0;
  size_t cursors_before = 0;
  size_t keys_before = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  bool done = false;
  auto finish = [&] {
    done = true;
    kumiko::quit();
  };
  auto fail = [&](const char* what) {
    checks.check(false, what);
    finish();
  };
  auto begin_case = [&] {
    phase = 0;
    focus_before = fake.focus_in_count;
    cursors_before = fake.cursors.size();
    keys_before = fake.keys.size();
    mark = Clock::now();
  };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        if (done) return;
        fake.dispatch();
        if (since(started) > 40.0) {
          fail("lifetime test finished before timeout");
          return;
        }
        if (case_index >= kCaseCount) {
          finish();
          return;
        }
        const Kind kind = kKinds[case_index];
        if (phase == 0) {
          delegate = std::make_unique<LifetimeDelegate>();
          delegate->window_slot = &target;
          kumiko::WindowDesc desc;
          desc.title = "kk ibus lifetime target";
          desc.width = 240;
          desc.height = 120;
          target = kumiko::Window::create(desc, *delegate);
          if (!target) {
            fail("lifetime target window created");
            return;
          }
          target_win =
              static_cast<xcb_window_t>(target->native_handle());
          target->show();
          xcb_set_input_focus(keeper.conn, XCB_INPUT_FOCUS_PARENT,
                              target_win, XCB_CURRENT_TIME);
          xcb_flush(keeper.conn);
          phase = 1;
          mark = Clock::now();
          return;
        }
        if (phase == 1) {
          if (fake.focus_in_count > focus_before &&
              fake.cursors.size() > cursors_before) {
            phase = 2;
            mark = Clock::now();
            return;
          }
          if (since(mark) > 2.0) fail("lifetime target focused IBus");
          return;
        }
        if (phase == 5) {
          if (target) {
            target->close();
            target.reset();
          }
          delegate.reset();
          ++case_index;
          if (case_index >= kCaseCount) {
            checks.check(true, "lifetime deletion cases completed");
            finish();
            return;
          }
          begin_case();
          return;
        }
        const double elapsed = since(mark);
        switch (kind) {
          case Kind::KeyDeleteWindow:
            if (phase == 2) {
              send_key_to(keeper.conn, keeper.root, target_win, keeper.key_a,
                          true);
              phase = 3;
              mark = Clock::now();
            } else if (phase == 3) {
              if (fake.keys.size() > keys_before) {
                target.reset();
                fake.reply_key(false);
                phase = 4;
                mark = Clock::now();
              } else if (elapsed > 2.0) {
                fail("lifetime key reached IBus before window deletion");
              }
            } else if (phase == 4) {
              if (elapsed > 0.2) {
                checks.check(true,
                             "deleting the window while a key awaits IBus reply survives");
                phase = 5;
              }
            }
            break;
          case Kind::KeyDeleteField:
            if (phase == 2) {
              send_key_to(keeper.conn, keeper.root, target_win, keeper.key_a,
                          true);
              phase = 3;
              mark = Clock::now();
            } else if (phase == 3) {
              if (fake.keys.size() > keys_before) {
                delegate->field.reset();
                fake.reply_key(false);
                phase = 4;
                mark = Clock::now();
              } else if (elapsed > 2.0) {
                fail("lifetime key reached IBus before field deletion");
              }
            } else if (phase == 4) {
              if (elapsed > 0.2) {
                checks.check(!delegate->field && !delegate->keys.empty(),
                             "deleting the IM target while a key awaits IBus reply survives");
                phase = 5;
              }
            }
            break;
          case Kind::BeginDeleteWindow:
            if (phase == 2) {
              delegate->action = LifetimeDelegate::Action::DeleteWindow;
              delegate->on = LifetimeDelegate::On::Begin;
              fake.emit_preedit("a", 1, true);
              phase = 3;
              mark = Clock::now();
            } else if (phase == 3) {
              if (delegate->acted && !target) {
                checks.check(true,
                             "composition start deleting the window survives");
                phase = 5;
              } else if (elapsed > 2.0) {
                fail("composition start deletion callback ran");
              }
            }
            break;
          case Kind::UpdateDeleteWindow:
            if (phase == 2) {
              fake.emit_preedit("a", 1, true);
              phase = 3;
              mark = Clock::now();
            } else if (phase == 3) {
              if (delegate->field && delegate->field->composing &&
                  delegate->field->composition.text == "a") {
                delegate->action = LifetimeDelegate::Action::DeleteWindow;
                delegate->on = LifetimeDelegate::On::Update;
                fake.emit_preedit("ab", 2, true);
                phase = 4;
                mark = Clock::now();
              } else if (elapsed > 2.0) {
                fail("composition started before update deletion");
              }
            } else if (phase == 4) {
              if (delegate->acted && !target) {
                checks.check(true,
                             "composition update deleting the window survives");
                phase = 5;
              } else if (elapsed > 2.0) {
                fail("composition update deletion callback ran");
              }
            }
            break;
          case Kind::HideDeleteWindow:
            if (phase == 2) {
              fake.emit_preedit("a", 1, true);
              phase = 3;
              mark = Clock::now();
            } else if (phase == 3) {
              if (delegate->field && delegate->field->composing &&
                  delegate->field->composition.text == "a") {
                delegate->action = LifetimeDelegate::Action::DeleteWindow;
                delegate->on = LifetimeDelegate::On::Cancel;
                fake.emit_hide_preedit();
                phase = 4;
                mark = Clock::now();
              } else if (elapsed > 2.0) {
                fail("composition started before hide deletion");
              }
            } else if (phase == 4) {
              if (delegate->acted && !target) {
                checks.check(true,
                             "composition cancel deleting the window survives");
                phase = 5;
              } else if (elapsed > 2.0) {
                fail("composition cancel deletion callback ran");
              }
            }
            break;
          case Kind::CommitDeleteWindow:
            if (phase == 2) {
              fake.emit_preedit("a", 1, true);
              phase = 3;
              mark = Clock::now();
            } else if (phase == 3) {
              if (delegate->field && delegate->field->composing &&
                  delegate->field->composition.text == "a") {
                delegate->action = LifetimeDelegate::Action::DeleteWindow;
                delegate->on = LifetimeDelegate::On::Commit;
                fake.emit_commit("x");
                phase = 4;
                mark = Clock::now();
              } else if (elapsed > 2.0) {
                fail("composition started before commit deletion");
              }
            } else if (phase == 4) {
              if (delegate->acted && !target) {
                checks.check(true,
                             "confirmed text deleting the window survives");
                phase = 5;
              } else if (elapsed > 2.0) {
                fail("confirmed text deletion callback ran");
              }
            }
            break;
          case Kind::UpdateDeleteField:
            if (phase == 2) {
              fake.emit_preedit("a", 1, true);
              phase = 3;
              mark = Clock::now();
            } else if (phase == 3) {
              if (delegate->field && delegate->field->composing &&
                  delegate->field->composition.text == "a") {
                delegate->action = LifetimeDelegate::Action::DeleteField;
                delegate->on = LifetimeDelegate::On::Update;
                fake.emit_preedit("ab", 2, true);
                phase = 4;
                mark = Clock::now();
              } else if (elapsed > 2.0) {
                fail("composition started before field update deletion");
              }
            } else if (phase == 4) {
              if (delegate->acted && !delegate->field && target) {
                checks.check(true,
                             "composition update deleting the IM target survives");
                phase = 5;
              } else if (elapsed > 2.0) {
                fail("composition update field deletion callback ran");
              }
            }
            break;
          case Kind::CommitDeleteField:
            if (phase == 2) {
              fake.emit_preedit("a", 1, true);
              phase = 3;
              mark = Clock::now();
            } else if (phase == 3) {
              if (delegate->field && delegate->field->composing &&
                  delegate->field->composition.text == "a") {
                delegate->action = LifetimeDelegate::Action::DeleteField;
                delegate->on = LifetimeDelegate::On::Commit;
                fake.emit_commit("x");
                phase = 4;
                mark = Clock::now();
              } else if (elapsed > 2.0) {
                fail("composition started before field commit deletion");
              }
            } else if (phase == 4) {
              if (delegate->acted && !delegate->field && target) {
                checks.check(true,
                             "confirmed text deleting the IM target survives");
                phase = 5;
              } else if (elapsed > 2.0) {
                fail("confirmed text field deletion callback ran");
              }
            }
            break;
          case Kind::LeaveCancelDeleteWindow:
            if (phase == 2) {
              fake.emit_preedit("a", 1, true);
              phase = 3;
              mark = Clock::now();
            } else if (phase == 3) {
              if (delegate->field && delegate->field->composing &&
                  delegate->field->composition.text == "a") {
                delegate->action = LifetimeDelegate::Action::DeleteWindow;
                delegate->on = LifetimeDelegate::On::Cancel;
                delegate->password = true;
                send_key_to(keeper.conn, keeper.root, target_win,
                            keeper.key_a, true);
                phase = 4;
                mark = Clock::now();
              } else if (elapsed > 2.0) {
                fail("composition started before leave cancellation");
              }
            } else if (phase == 4) {
              if (delegate->acted && !target) {
                checks.check(true,
                             "drop of IBus focus cancelling composition survives window deletion");
                phase = 5;
              } else if (elapsed > 2.0) {
                fail("leave cancellation deletion callback ran");
              }
            }
            break;
          case Kind::CloseCancelDeleteWindow:
            if (phase == 2) {
              fake.emit_preedit("a", 1, true);
              phase = 3;
              mark = Clock::now();
            } else if (phase == 3) {
              if (delegate->field && delegate->field->composing &&
                  delegate->field->composition.text == "a") {
                delegate->action = LifetimeDelegate::Action::DeleteWindow;
                delegate->on = LifetimeDelegate::On::Cancel;
                target->close();
                phase = 4;
                mark = Clock::now();
              } else if (elapsed > 2.0) {
                fail("composition started before close cancellation");
              }
            } else if (phase == 4) {
              if (delegate->acted && !target) {
                checks.check(true,
                             "closing a composing window whose cancel deletes it survives");
                phase = 5;
              } else if (elapsed > 2.0) {
                fail("close cancellation deletion callback ran");
              }
            }
            break;
          case Kind::ClickCommitDeleteWindow:
            if (phase == 2) {
              fake.emit_preedit_with_mode("a", 1, true, 1);
              phase = 3;
              mark = Clock::now();
            } else if (phase == 3) {
              if (delegate->field && delegate->field->composing &&
                  delegate->field->composition.text == "a") {
                delegate->action = LifetimeDelegate::Action::DeleteWindow;
                delegate->on = LifetimeDelegate::On::Commit;
                send_button_to(keeper.conn, keeper.root, target_win, 1, true,
                               20, 20, 1000);
                phase = 4;
                mark = Clock::now();
              } else if (elapsed > 2.0) {
                fail("mode 1 composition started before click commit deletion");
              }
            } else if (phase == 4) {
              if (delegate->acted && !target) {
                checks.check(true,
                             "click mode 1 commit deleting the window survives");
                phase = 5;
              } else if (elapsed > 2.0) {
                fail("click commit window deletion callback ran");
              }
            }
            break;
          case Kind::ClickCommitDeleteField:
            if (phase == 2) {
              fake.emit_preedit_with_mode("a", 1, true, 1);
              phase = 3;
              mark = Clock::now();
            } else if (phase == 3) {
              if (delegate->field && delegate->field->composing &&
                  delegate->field->composition.text == "a") {
                delegate->action = LifetimeDelegate::Action::DeleteField;
                delegate->on = LifetimeDelegate::On::Commit;
                send_button_to(keeper.conn, keeper.root, target_win, 1, true,
                               20, 20, 2000);
                phase = 4;
                mark = Clock::now();
              } else if (elapsed > 2.0) {
                fail("mode 1 composition started before click field deletion");
              }
            } else if (phase == 4) {
              if (delegate->acted && !delegate->field && target) {
                checks.check(true,
                             "click mode 1 commit deleting the target survives");
                phase = 5;
              } else if (elapsed > 2.0) {
                fail("click commit target deletion callback ran");
              }
            }
            break;
          case Kind::FocusLossCommitDeleteWindow:
            if (phase == 2) {
              fake.emit_preedit_with_mode("a", 1, true, 1);
              phase = 3;
              mark = Clock::now();
            } else if (phase == 3) {
              if (delegate->field && delegate->field->composing &&
                  delegate->field->composition.text == "a") {
                delegate->action = LifetimeDelegate::Action::DeleteWindow;
                delegate->on = LifetimeDelegate::On::Commit;
                xcb_set_input_focus(keeper.conn, XCB_INPUT_FOCUS_PARENT,
                                    focus_sink, XCB_CURRENT_TIME);
                xcb_flush(keeper.conn);
                phase = 4;
                mark = Clock::now();
              } else if (elapsed > 2.0) {
                fail("mode 1 composition started before focus loss deletion");
              }
            } else if (phase == 4) {
              if (delegate->acted && !target) {
                checks.check(true,
                             "focus loss mode 1 commit deleting the window survives");
                phase = 5;
              } else if (elapsed > 2.0) {
                fail("focus loss commit window deletion callback ran");
              }
            }
            break;
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  if (target) target.reset();
  delegate.reset();
  if (focus_sink) {
    xcb_destroy_window(keeper.conn, focus_sink);
    xcb_flush(keeper.conn);
  }
  keeper.close();
  checks.check(rc == 0, "lifetime test event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_preedit_click(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  if (!std::getenv("DISPLAY")) {
    std::printf("no display, skipped\n");
    return kSkipped;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  PreeditWindow pw;
  if (!pw.open("kk ibus preedit click test")) return kSkipped;
  const std::string cow = "\xE7\x89\x9B";
  int stage = 0;
  int resets_before = 0;
  int focus_before = 0;
  size_t keys_before = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  auto fail_timeout = [&](const char* what) {
    checks.check(false, what);
    finish();
    stage = 99;
  };
  auto reset_now = [&] { resets_before = fake.reset_count; };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 20.0) {
          fail_timeout("preedit click test finished before timeout");
          return;
        }
        switch (stage) {
          case 0:
            if (fake.focus_in_count >= 1 && !fake.cursors.empty() &&
                pw.widget->root().focused() == pw.field) {
              checks.check(fake.commit_preedit_set_count >= 1 &&
                               fake.client_commit_preedit,
                           "client asks IBus to leave preedit commits to the app");
              fake.emit_preedit_with_mode(cow, 1, true, 1);
              mark = Clock::now();
              stage = 1;
            }
            break;
          case 1:
            if (pw.field->ime_composing() &&
                pw.field->ime_composition().text == cow) {
              reset_now();
              pw.click(40, 70, 1000);  // TextField -> TextArea
              mark = Clock::now();
              stage = 2;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 1 preedit in field before click");
            }
            break;
          case 2:
            if (fake.reset_count > resets_before && since(mark) > 0.15 &&
                pw.widget->root().focused() == pw.area &&
                !pw.field->ime_composing() && !pw.area->ime_composing()) {
              checks.check(pw.field->text() == cow && pw.area->text().empty(),
                           "mode 1 click TextField to TextArea commits old target once");
              pw.field->set_text("");
              pw.area->set_text("");
              mark = Clock::now();
              stage = 3;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 1 TextField to TextArea click");
            }
            break;
          case 3:
            if (since(mark) > 0.05) {
              fake.emit_preedit_with_mode(cow, 1, true, 1);
              reset_now();
              mark = Clock::now();
              stage = 4;
            }
            break;
          case 4:
            if (pw.area->ime_composing() &&
                pw.area->ime_composition().text == cow) {
              pw.click(40, 24, 2000);  // TextArea -> TextField
              mark = Clock::now();
              stage = 5;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 1 preedit in area before click");
            }
            break;
          case 5:
            if (fake.reset_count > resets_before && since(mark) > 0.15 &&
                pw.widget->root().focused() == pw.field &&
                !pw.area->ime_composing() && !pw.field->ime_composing()) {
              checks.check(pw.area->text() == cow && pw.field->text().empty(),
                           "mode 1 click TextArea to TextField commits old target once");
              pw.field->set_text("xy");
              pw.field->set_caret(1);
              pw.area->set_text("");
              mark = Clock::now();
              stage = 6;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 1 TextArea to TextField click");
            }
            break;
          case 6:
            if (since(mark) > 0.05) {
              fake.emit_preedit_with_mode(cow, 1, true, 1);
              reset_now();
              mark = Clock::now();
              stage = 7;
            }
            break;
          case 7:
            if (pw.field->ime_composing() &&
                pw.field->ime_composition().text == cow &&
                pw.field->text() == "xy") {
              pw.click(220, 24, 3000);  // Same field, far from old caret.
              mark = Clock::now();
              stage = 8;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 1 preedit before same-field click");
            }
            break;
          case 8:
            if (fake.reset_count > resets_before && since(mark) > 0.15 &&
                !pw.field->ime_composing()) {
              checks.check(pw.field->text() == std::string("x") + cow + "y",
                           "mode 1 same-field click commits at the composed caret once");
              pw.field->set_text("");
              pw.field->set_caret(0);
              pw.area->set_text("");
              mark = Clock::now();
              stage = 9;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 1 same-field click");
            }
            break;
          case 9:
            if (since(mark) > 0.05) {
              fake.emit_preedit_with_mode("ni", 2, true, 0);
              reset_now();
              mark = Clock::now();
              stage = 10;
            }
            break;
          case 10:
            if (pw.field->ime_composing() &&
                pw.field->ime_composition().text == "ni") {
              pw.click(40, 70, 4000);  // Mode 0 across targets.
              mark = Clock::now();
              stage = 11;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 0 preedit before click");
            }
            break;
          case 11:
            if (fake.reset_count > resets_before && since(mark) > 0.15 &&
                pw.widget->root().focused() == pw.area &&
                !pw.field->ime_composing() && !pw.area->ime_composing()) {
              checks.check(pw.field->text().empty() &&
                               pw.area->text().empty(),
                           "mode 0 WithMode click cancels in old target");
              pw.field->set_text("");
              pw.area->set_text("");
              mark = Clock::now();
              stage = 12;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 0 cross-target click");
            }
            break;
          case 12:
            if (since(mark) > 0.05) {
              fake.emit_preedit("ni", 2, true);  // No mode counts as 0.
              reset_now();
              mark = Clock::now();
              stage = 13;
            }
            break;
          case 13:
            if (pw.area->ime_composing() &&
                pw.area->ime_composition().text == "ni") {
              pw.click(40, 70, 5000);  // Mode 0 in the same field.
              mark = Clock::now();
              stage = 14;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 0 no-mode preedit before click");
            }
            break;
          case 14:
            if (fake.reset_count > resets_before && since(mark) > 0.15 &&
                !pw.area->ime_composing()) {
              checks.check(pw.field->text().empty() &&
                               pw.area->text().empty(),
                           "preedit without a mode cancels like mode 0");
              pw.field->set_text("");
              pw.area->set_text("");
              pw.password->set_text("");
              pw.widget->root().set_focus(pw.field);
              mark = Clock::now();
              stage = 15;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 0 same-field click");
            }
            break;
          case 15:
            if (since(mark) > 0.05) {
              fake.emit_preedit_with_mode(cow, 1, true, 1);
              reset_now();
              mark = Clock::now();
              stage = 16;
            }
            break;
          case 16:
            if (pw.field->ime_composing() &&
                pw.field->ime_composition().text == cow) {
              pw.click(40, 184, 6000);  // Into a password field.
              mark = Clock::now();
              stage = 17;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 1 preedit before password click");
            }
            break;
          case 17:
            if (fake.reset_count > resets_before && since(mark) > 0.15 &&
                pw.widget->root().focused() == pw.password &&
                !pw.password->ime_composing()) {
              checks.check(pw.field->text() == cow &&
                               pw.password->text().empty(),
                           "mode 1 click into password commits old target and not password");
              mark = Clock::now();
              stage = 18;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 1 click into password field");
            }
            break;
          case 18:
            if (since(mark) > 0.1) {
              checks.check(pw.password->text().empty(),
                           "password field receives no late commit");
              pw.field->set_text("");
              pw.area->set_text("");
              pw.password->set_text("");
              focus_before = fake.focus_in_count;
              pw.widget->root().set_focus(pw.field);
              mark = Clock::now();
              stage = 19;
            }
            break;
          case 19:
            if (fake.focus_in_count > focus_before &&
                since(mark) > 0.05) {
              fake.emit_preedit_with_mode(cow, 1, true, 1);
              reset_now();
              mark = Clock::now();
              stage = 20;
            }
            break;
          case 20:
            if (pw.field->ime_composing() &&
                pw.field->ime_composition().text == cow) {
              keys_before = fake.keys.size();
              pw.click(40, 70, 7000);
              send_key_to(pw.conn, pw.root, pw.win, pw.key_a, true);
              mark = Clock::now();
              stage = 21;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 1 preedit before click and key");
            }
            break;
          case 21:
            if (fake.keys.size() > keys_before) {
              checks.check(fake.keys.back().keyval == XKB_KEY_a,
                           "key typed after click reaches IBus in order");
              fake.reply_key(false);
              mark = Clock::now();
              stage = 22;
            } else if (since(mark) > 2.0) {
              fail_timeout("key typed after click reaches IBus");
            }
            break;
          case 22:
            if (pw.field->text() == cow && pw.area->text() == "a" &&
                pw.widget->root().focused() == pw.area) {
              checks.check(true,
                           "key typed right after click reaches the new target");
              finish();
              stage = 99;
            } else if (since(mark) > 2.0) {
              fail_timeout("key typed right after click reaches new target");
            }
            break;
          default:
            break;
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  pw.close();
  checks.check(rc == 0, "preedit click test event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_preedit_focus(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  if (!std::getenv("DISPLAY")) {
    std::printf("no display, skipped\n");
    return kSkipped;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  PreeditWindow pw;
  if (!pw.open("kk ibus preedit focus test")) return kSkipped;
  const std::string cow = "\xE7\x89\x9B";
  int stage = 0;
  int resets_before = 0;
  size_t cursors_before = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  auto fail_timeout = [&](const char* what) {
    checks.check(false, what);
    finish();
    stage = 99;
  };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 20.0) {
          fail_timeout("preedit focus test finished before timeout");
          return;
        }
        switch (stage) {
          case 0:
            if (fake.focus_in_count >= 1 && !fake.cursors.empty() &&
                fake.client_commit_preedit) {
              fake.emit_preedit_with_mode(cow, 1, true, 1);
              mark = Clock::now();
              stage = 1;
            }
            break;
          case 1:
            if (pw.field->ime_composing() &&
                pw.field->ime_composition().text == cow) {
              resets_before = fake.reset_count;
              cursors_before = fake.cursors.size();
              pw.focus_out();
              pw.focus_in();
              mark = Clock::now();
              stage = 2;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 1 preedit before window focus loss");
            }
            break;
          case 2:
            if (pw.field->text() == cow && !pw.field->ime_composing() &&
                fake.reset_count > resets_before &&
                fake.cursors.size() > cursors_before &&
                since(mark) > 0.1) {
              checks.check(true,
                           "window focus loss commits a mode 1 preedit in its target");
              pw.field->set_text("");
              mark = Clock::now();
              stage = 3;
            } else if (since(mark) > 2.0) {
              fail_timeout("window focus loss commits mode 1 preedit");
            }
            break;
          case 3:
            if (since(mark) > 0.05) {
              fake.emit_preedit("ni", 2, true);
              mark = Clock::now();
              stage = 4;
            }
            break;
          case 4:
            if (pw.field->ime_composing() &&
                pw.field->ime_composition().text == "ni") {
              resets_before = fake.reset_count;
              cursors_before = fake.cursors.size();
              pw.focus_out();
              pw.focus_in();
              mark = Clock::now();
              stage = 5;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 0 preedit before window focus loss");
            }
            break;
          case 5:
            if (!pw.field->ime_composing() && pw.field->text().empty() &&
                fake.reset_count > resets_before &&
                fake.cursors.size() > cursors_before &&
                since(mark) > 0.1) {
              checks.check(true, "window focus loss cancels a mode 0 preedit");
              mark = Clock::now();
              stage = 6;
            } else if (since(mark) > 2.0) {
              fail_timeout("window focus loss cancels mode 0 preedit");
            }
            break;
          case 6:
            if (since(mark) > 0.05) {
              fake.emit_preedit_with_mode(cow, 1, true, 1);
              mark = Clock::now();
              stage = 7;
            }
            break;
          case 7:
            if (pw.field->ime_composing() &&
                pw.field->ime_composition().text == cow) {
              resets_before = fake.reset_count;
              pw.widget->root().set_focus(pw.area);
              mark = Clock::now();
              stage = 8;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 1 preedit before app set_focus");
            }
            break;
          case 8:
            if (fake.reset_count > resets_before && since(mark) > 0.15) {
              checks.check(pw.field->text().empty() &&
                               pw.area->text().empty() &&
                               !pw.area->ime_composing(),
                           "app set_focus during mode 1 commits nowhere");
              mark = Clock::now();
              stage = 9;
            } else if (since(mark) > 2.0) {
              fail_timeout("app set_focus reset and dropped preedit");
            }
            break;
          case 9:
            if (since(mark) > 0.05) {
              pw.area->set_text("base");
              fake.emit_preedit_with_mode(cow, 1, true, 1);
              mark = Clock::now();
              stage = 10;
            }
            break;
          case 10:
            if (pw.area->ime_composing() &&
                pw.area->ime_composition().text == cow) {
              resets_before = fake.reset_count;
              pw.area->set_text("changed\nline");
              mark = Clock::now();
              stage = 11;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 1 preedit before TextArea set_text");
            }
            break;
          case 11:
            if (fake.reset_count > resets_before && since(mark) > 0.15) {
              checks.check(pw.area->text() == "changed\nline" &&
                               !pw.area->ime_composing() &&
                               pw.field->text().empty(),
                           "TextArea set_text during mode 1 commits nowhere");
              pw.field->set_text("old");
              pw.widget->root().set_focus(pw.field);
              mark = Clock::now();
              stage = 12;
            } else if (since(mark) > 2.0) {
              fail_timeout("TextArea set_text reset and dropped preedit");
            }
            break;
          case 12:
            if (since(mark) > 0.1) {
              fake.emit_preedit_with_mode(cow, 1, true, 1);
              mark = Clock::now();
              stage = 13;
            }
            break;
          case 13:
            if (pw.field->ime_composing() &&
                pw.field->ime_composition().text == cow) {
              resets_before = fake.reset_count;
              pw.field->set_text("changed");
              mark = Clock::now();
              stage = 14;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 1 preedit before TextField set_text");
            }
            break;
          case 14:
            if (since(mark) > 0.15) {
              checks.check(pw.field->text() == "changed" &&
                               pw.field->ime_composing() &&
                               pw.field->ime_composition().text == cow &&
                               fake.reset_count == resets_before,
                           "TextField set_text keeps preedit and sends no Reset");
              fake.emit_commit(cow);
              mark = Clock::now();
              stage = 15;
            }
            break;
          case 15:
            if (pw.field->text() == std::string("changed") + cow &&
                !pw.field->ime_composing()) {
              checks.check(pw.area->text() == "changed\nline" &&
                               pw.password->text().empty(),
                           "TextField set_text commit lands there once and nowhere else");
              pw.field->set_text("");
              pw.area->set_text("");
              pw.password->set_text("");
              mark = Clock::now();
              stage = 16;
            } else if (since(mark) > 2.0) {
              fail_timeout("TextField set_text commit lands once in the field");
            }
            break;
          case 16:
            if (since(mark) > 0.1) {
              fake.emit_preedit_with_mode(cow, 1, true, 1);
              mark = Clock::now();
              stage = 17;
            }
            break;
          case 17:
            if (pw.field->ime_composing() &&
                pw.field->ime_composition().text == cow) {
              resets_before = fake.reset_count;
              pw.widget->root().set_focus(pw.password);
              mark = Clock::now();
              stage = 18;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 1 preedit before app focus to password");
            }
            break;
          case 18:
            if (fake.reset_count > resets_before && since(mark) > 0.15) {
              checks.check(pw.field->text().empty() &&
                               pw.password->text().empty() &&
                               !pw.password->ime_composing(),
                           "app focus change into password drops old composition");
              finish();
              stage = 99;
            } else if (since(mark) > 2.0) {
              fail_timeout("app focus change into password");
            }
            break;
          default:
            break;
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  pw.close();
  checks.check(rc == 0, "preedit focus test event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_preedit_refused(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  if (!std::getenv("DISPLAY")) {
    std::printf("no display, skipped\n");
    return kSkipped;
  }
  FakeIbus fake;
  fake.refuse_client_commit_preedit = true;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  PreeditWindow pw;
  if (!pw.open("kk ibus preedit refused test")) return kSkipped;
  const std::string cow = "\xE7\x89\x9B";
  int stage = 0;
  int resets_before = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  auto fail_timeout = [&](const char* what) {
    checks.check(false, what);
    finish();
    stage = 99;
  };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 20.0) {
          fail_timeout("preedit refused test finished before timeout");
          return;
        }
        switch (stage) {
          case 0:
            if (fake.focus_in_count >= 1 && !fake.cursors.empty()) {
              checks.check(fake.commit_preedit_set_count >= 1 &&
                               !fake.client_commit_preedit,
                           "older IBus property refusal is accepted");
              fake.emit_preedit_with_mode(cow, 1, true, 1);
              mark = Clock::now();
              stage = 1;
            }
            break;
          case 1:
            if (pw.field->ime_composing() &&
                pw.field->ime_composition().text == cow) {
              resets_before = fake.reset_count;
              pw.click(40, 70, 1000);
              mark = Clock::now();
              stage = 2;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 1 preedit before refused-service click");
            }
            break;
          case 2:
            if (fake.reset_count > resets_before && since(mark) > 0.15 &&
                pw.widget->root().focused() == pw.area) {
              checks.check(pw.field->text() == cow &&
                               pw.area->text().empty() &&
                               !pw.area->ime_composing(),
                           "refused-service late commit never lands in new target");
              fake.emit_preedit_with_mode("Q", 1, true, 1);
              mark = Clock::now();
              stage = 3;
            } else if (since(mark) > 2.0) {
              fail_timeout("refused-service Reset cleared late commit");
            }
            break;
          case 3:
            if (pw.area->ime_composing() &&
                pw.area->ime_composition().text == "Q") {
              fake.emit_commit("Q");
              mark = Clock::now();
              stage = 4;
            } else if (since(mark) > 2.0) {
              fail_timeout("next composition accepted after Reset reply");
            }
            break;
          case 4:
            if (pw.area->text() == "Q" && !pw.area->ime_composing()) {
              checks.check(pw.field->text() == cow,
                           "next composition in new target works after refusal");
              finish();
              stage = 99;
            } else if (since(mark) > 2.0) {
              fail_timeout("next composition commit in new target");
            }
            break;
          default:
            break;
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  pw.close();
  checks.check(rc == 0, "preedit refused test event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_preedit_drop(Checks& checks) {
  if (!std::getenv("DISPLAY")) {
    std::printf("no display, skipped\n");
    return kSkipped;
  }
  const char* tmp = std::getenv("TMPDIR");
  std::filesystem::path base =
      (tmp && *tmp) ? std::filesystem::path(tmp)
                    : std::filesystem::temp_directory_path();
  std::error_code ec;
  std::filesystem::create_directories(base, ec);
  const std::string tmpl = (base / "kk-ibus-preedit-drop-XXXXXX").string();
  std::vector<char> buf(tmpl.begin(), tmpl.end());
  buf.push_back('\0');
  char* made = mkdtemp(buf.data());
  if (!made) {
    std::printf("FAIL: could not create temp dir\n");
    return 1;
  }
  const std::filesystem::path dir = made;
  const std::filesystem::path address_file = dir / "ibus-address";
  unsetenv("IBUS_ADDRESS");
  setenv("IBUS_ADDRESS_FILE", address_file.string().c_str(), 1);

  PreeditWindow pw;
  if (!pw.open("kk ibus preedit drop test")) {
    std::filesystem::remove_all(dir, ec);
    return kSkipped;
  }
  const std::string cow = "\xE7\x89\x9B";
  const std::string next = "\xE6\x96\xB0";
  ChildBus bus1;
  ChildBus bus2;
  std::unique_ptr<FakeIbus> fake1;
  std::unique_ptr<FakeIbus> fake2;
  int stage = 0;
  int resets_before = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  auto fail_timeout = [&](const char* what) {
    checks.check(false, what);
    finish();
    stage = 99;
  };
  auto write_address = [&](const std::string& address) {
    std::ofstream out(address_file.string(), std::ios::trunc);
    out << "IBUS_ADDRESS=" << address << "\n";
    out.close();
  };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        if (fake1) fake1->dispatch();
        if (fake2) fake2->dispatch();
        if (since(started) > 25.0) {
          fail_timeout("preedit drop test finished before timeout");
          return;
        }
        switch (stage) {
          case 0:
            if (since(mark) > 0.2) {
              bool ok = false;
              if (bus1.start()) {
                fake1 = std::make_unique<FakeIbus>();
                if (init_fake_on(*fake1, bus1.address)) {
                  write_address(bus1.address);
                  ok = true;
                }
              }
              if (!ok) {
                fail_timeout("first fake IBus starts");
                return;
              }
              mark = Clock::now();
              stage = 1;
            }
            break;
          case 1:
            if (fake1 && fake1->focus_in_count >= 1 &&
                !fake1->cursors.empty() && fake1->client_commit_preedit) {
              fake1->emit_preedit_with_mode(cow, 1, true, 1);
              mark = Clock::now();
              stage = 2;
            } else if (since(mark) > 6.0) {
              fail_timeout("first fake IBus focused");
            }
            break;
          case 2:
            if (pw.field->ime_composing() &&
                pw.field->ime_composition().text == cow) {
              resets_before = fake1->reset_count;
              fake1->hold_reset_reply = true;
              pw.click(40, 70, 1000);
              mark = Clock::now();
              stage = 3;
            } else if (since(mark) > 2.0) {
              fail_timeout("mode 1 preedit before dropped Reset");
            }
            break;
          case 3:
            if (fake1 && fake1->reset_count > resets_before &&
                pw.widget->root().focused() == pw.area) {
              checks.check(pw.field->text() == cow,
                           "old target committed before dropped Reset");
              bus1.stop();
              fake1.reset();
              bool ok = false;
              if (bus2.start()) {
                fake2 = std::make_unique<FakeIbus>();
                if (init_fake_on(*fake2, bus2.address)) {
                  write_address(bus2.address);
                  ok = true;
                }
              }
              if (!ok) {
                fail_timeout("second fake IBus starts");
                return;
              }
              mark = Clock::now();
              stage = 4;
            } else if (since(mark) > 2.0) {
              fail_timeout("Reset received before daemon stopped");
            }
            break;
          case 4:
            if (fake2 && fake2->focus_in_count >= 1 &&
                fake2->client_commit_preedit) {
              fake2->emit_preedit_with_mode(next, 1, true, 1);
              mark = Clock::now();
              stage = 5;
            } else if (since(mark) > 8.0) {
              fail_timeout("reconnected IBus focused after dropped Reset");
            }
            break;
          case 5:
            if (pw.area->ime_composing() &&
                pw.area->ime_composition().text == next) {
              fake2->emit_commit(next);
              mark = Clock::now();
              stage = 6;
            } else if (since(mark) > 2.0) {
              fail_timeout("signals accepted after reconnect");
            }
            break;
          case 6:
            if (pw.area->text() == next && !pw.area->ime_composing()) {
              checks.check(pw.field->text() == cow,
                           "reconnect clears signal ignore state");
              finish();
              stage = 99;
            } else if (since(mark) > 2.0) {
              fail_timeout("new composition committed after reconnect");
            }
            break;
          default:
            break;
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  pw.close();
  fake1.reset();
  fake2.reset();
  bus1.stop();
  bus2.stop();
  std::filesystem::remove_all(dir, ec);
  checks.check(rc == 0, "preedit drop test event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_instant_close(Checks& checks) {
  const char* tmp = std::getenv("TMPDIR");
  std::filesystem::path base =
      (tmp && *tmp) ? std::filesystem::path(tmp)
                    : std::filesystem::temp_directory_path();
  std::error_code ec;
  std::filesystem::create_directories(base, ec);
  const std::string tmpl = (base / "kk-ibus-close-XXXXXX").string();
  std::vector<char> buf(tmpl.begin(), tmpl.end());
  buf.push_back('\0');
  char* made = mkdtemp(buf.data());
  if (!made) {
    std::printf("FAIL: could not create temp dir\n");
    return 1;
  }
  const std::filesystem::path dir = made;
  const std::filesystem::path socket_path = dir / "close.sock";
  const int listener = socket(AF_UNIX, SOCK_STREAM, 0);
  sockaddr_un sa{};
  sa.sun_family = AF_UNIX;
  std::snprintf(sa.sun_path, sizeof(sa.sun_path), "%s",
                socket_path.string().c_str());
  if (listener < 0 ||
      bind(listener, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0 ||
      listen(listener, 4) != 0) {
    std::printf("FAIL: could not create close socket\n");
    if (listener >= 0) close(listener);
    std::filesystem::remove_all(dir, ec);
    return 1;
  }
  const int flags = fcntl(listener, F_GETFL, 0);
  if (flags >= 0) fcntl(listener, F_SETFL, flags | O_NONBLOCK);
  const std::string address = "unix:path=" + socket_path.string();
  setenv("IBUS_ADDRESS", address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  ReviewDelegate delegate;
  delegate.current = &delegate.a;
  XWindow x;
  if (!x.open(delegate, "kk ibus instant close test")) {
    close(listener);
    std::filesystem::remove_all(dir, ec);
    return kSkipped;
  }

  int stage = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        if (since(started) > 6.0) {
          checks.check(false, "instant close test finished before timeout");
          finish();
          stage = 9;
          return;
        }
        if (stage == 0) {
          const int fd = accept(listener, nullptr, nullptr);
          if (fd >= 0) {
            close(fd);
            mark = Clock::now();
            stage = 1;
          } else if (since(started) > 2.0) {
            checks.check(false, "IBus connection accepted then closed");
            finish();
            stage = 9;
          }
        } else if (stage == 1) {
          if (since(mark) > 0.2) {
            x.send_key(x.key_a, true);
            x.send_key(x.key_a, false);
            mark = Clock::now();
            stage = 2;
          }
        } else if (stage == 2) {
          if (delegate.keys.size() >= 3) {
            checks.check(delegate.keys ==
                             std::vector<std::string>{"down:65", "char:a",
                                                      "up:65"},
                         "keys still work after a bus closes at once");
            finish();
            stage = 9;
          } else if (since(mark) > 2.0) {
            checks.check(false, "keys still work after a bus closes at once");
            finish();
            stage = 9;
          }
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  x.close();
  close(listener);
  std::filesystem::remove_all(dir, ec);
  checks.check(rc == 0, "instant close event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

struct LayoutImeDelegate final : public kumiko::WindowDelegate {
  TestField field;
  std::vector<kumiko::KeyEvent> events;

  void on_paint(kumiko::Canvas&) override {}
  void on_key(const kumiko::KeyEvent& e) override { events.push_back(e); }
  kumiko::IMETarget* ime_target() override { return &field; }
};

xcb_layout_test::CommandResult layout_ibus_setup(
    xcb_layout_test::LayoutGuard& guard, Checks& checks, const char* name) {
  std::string why;
  const auto begin = guard.begin(&why);
  if (begin == xcb_layout_test::CommandResult::Missing) {
    std::printf("setxkbmap not found: skipped\n");
    return begin;
  }
  checks.check(begin == xcb_layout_test::CommandResult::Ok, name);
  if (begin != xcb_layout_test::CommandResult::Ok) return begin;
  if (guard.set({"-layout", "us"}, &why) !=
      xcb_layout_test::CommandResult::Ok) {
    checks.check(false, "baseline keyboard layout set");
    return xcb_layout_test::CommandResult::Error;
  }
  return xcb_layout_test::CommandResult::Ok;
}

int run_layout_dead(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  xcb_layout_test::LayoutGuard guard;
  const auto setup =
      layout_ibus_setup(guard, checks, "layout command available");
  if (setup != xcb_layout_test::CommandResult::Ok) {
    guard.restore();
    return setup == xcb_layout_test::CommandResult::Missing ? kSkipped : 1;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    guard.restore();
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  LayoutImeDelegate delegate;
  XWindow x;
  if (!x.open(delegate, "kk ibus layout dead test")) {
    guard.restore();
    return kSkipped;
  }

  xcb_keycode_t dead_key = 0;
  xcb_keycode_t key_e = 0;
  int stage = 0;
  size_t next_key = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 10.0) {
          checks.check(false, "layout dead test finished before timeout");
          finish();
          stage = 99;
          return;
        }
        if (stage == 0) {
          if (fake.focus_in_count >= 1 && !fake.cursors.empty()) {
            std::string why;
            if (guard.set({"-layout", "us", "-variant", "intl"}, &why) !=
                xcb_layout_test::CommandResult::Ok)
              checks.check(false, "us intl layout set");
            mark = Clock::now();
            stage = 1;
          }
        } else if (stage == 1) {
          if (since(mark) > 0.15) {
            dead_key = xcb_layout_test::find_keycode(
                x.conn, XKB_KEY_dead_acute);
            key_e =
                xcb_layout_test::find_keycode(x.conn, XKB_KEY_e);
            checks.check(dead_key != 0 && key_e != 0,
                         "found dead acute and e keycodes");
            if (!dead_key || !key_e) {
              finish();
              stage = 99;
              return;
            }
            x.send_key(dead_key, true);
            x.send_key(dead_key, false);
            mark = Clock::now();
            stage = 2;
          }
        } else if (stage == 2) {
          if (fake.keys.size() >= 1) {
            const FakeIbus::KeyCall call = fake.keys[0];
            checks.check(call.keyval == XKB_KEY_dead_acute,
                         "dead acute reaches IBus with the new keyval");
            checks.check(call.keycode ==
                             static_cast<uint32_t>(dead_key >= 8
                                                       ? dead_key - 8
                                                       : dead_key),
                         "dead acute evdev keycode");
            fake.reply_key(true);
            next_key = 1;
            mark = Clock::now();
            stage = 3;
          }
        } else if (stage == 3) {
          if (fake.keys.size() >= 2) {
            fake.reply_key(true);
            next_key = 2;
            x.send_key(key_e, true);
            x.send_key(key_e, false);
            mark = Clock::now();
            stage = 4;
          }
        } else if (stage == 4) {
          if (fake.keys.size() >= 3) {
            checks.check(fake.keys[2].keyval == XKB_KEY_e,
                         "e after dead acute reaches IBus");
            fake.emit_commit("\xC3\xA9");
            fake.emit_hide_preedit();
            fake.reply_key(true);
            next_key = 3;
            mark = Clock::now();
            stage = 5;
          }
        } else if (stage == 5) {
          if (fake.keys.size() > next_key) {
            fake.reply_key(true);
            ++next_key;
            return;
          }
          if (delegate.field.commits >= 1) {
            checks.check(delegate.field.text == "\xC3\xA9" &&
                             delegate.field.commits == 1,
                         "IBus commit é reaches the field");
            finish();
            stage = 99;
          }
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  const bool restored = guard.restore();
  x.close();
  checks.check(restored, "layout restored");
  checks.check(rc == 0, "layout dead event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_layout_compose(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  xcb_layout_test::LayoutGuard guard;
  const auto setup =
      layout_ibus_setup(guard, checks, "layout command available");
  if (setup != xcb_layout_test::CommandResult::Ok) {
    guard.restore();
    return setup == xcb_layout_test::CommandResult::Missing ? kSkipped : 1;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    guard.restore();
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  LayoutImeDelegate delegate;
  XWindow x;
  if (!x.open(delegate, "kk ibus layout compose test")) {
    guard.restore();
    return kSkipped;
  }
  const xcb_keycode_t key_y =
      xcb_layout_test::find_keycode(x.conn, XKB_KEY_y);
  checks.check(key_y != 0, "found y keycode under us");

  int stage = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 10.0) {
          checks.check(false, "layout compose test finished before timeout");
          finish();
          stage = 99;
          return;
        }
        if (stage == 0) {
          if (fake.focus_in_count >= 1 && !fake.cursors.empty()) {
            x.send_key(x.key_a, true);
            mark = Clock::now();
            stage = 1;
          }
        } else if (stage == 1) {
          if (fake.keys.size() >= 1) {
            checks.check(fake.keys[0].keyval == XKB_KEY_a,
                         "composition key reaches IBus");
            fake.emit_preedit("a", 1, true);
            fake.reply_key(true);
            mark = Clock::now();
            stage = 2;
          }
        } else if (stage == 2) {
          if (delegate.field.composing &&
              delegate.field.updates >= 1 && delegate.field.cancels == 0) {
            std::string why;
            guard.set({"-layout", "de"}, &why);
            mark = Clock::now();
            stage = 3;
          }
        } else if (stage == 3) {
          if (since(mark) > 0.15) {
            checks.check(delegate.field.composing &&
                             delegate.field.cancels == 0,
                         "layout change does not cancel composition");
            delegate.events.clear();
            x.send_key(key_y, true);
            mark = Clock::now();
            stage = 4;
          }
        } else if (stage == 4) {
          if (fake.keys.size() >= 2) {
            checks.check(fake.keys[1].keyval == XKB_KEY_z,
                         "key after layout change sends new layout keyval");
            checks.check(delegate.field.composing &&
                             delegate.field.cancels == 0,
                         "composition survives rebuild on next key");
            fake.emit_commit("\xC3\xA9");
            fake.emit_hide_preedit();
            fake.reply_key(true);
            mark = Clock::now();
            stage = 5;
          }
        } else if (stage == 5) {
          if (delegate.field.commits >= 1) {
            checks.check(delegate.field.text == "\xC3\xA9" &&
                             delegate.field.commits == 1 &&
                             delegate.field.cancels == 0,
                         "composition commits é after layout change");
            finish();
            stage = 99;
          }
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  const bool restored = guard.restore();
  x.close();
  checks.check(restored, "layout restored");
  checks.check(rc == 0, "layout compose event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_layout_forward(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  xcb_layout_test::LayoutGuard guard;
  const auto setup =
      layout_ibus_setup(guard, checks, "layout command available");
  if (setup != xcb_layout_test::CommandResult::Ok) {
    guard.restore();
    return setup == xcb_layout_test::CommandResult::Missing ? kSkipped : 1;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    guard.restore();
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  LayoutImeDelegate delegate;
  XWindow x;
  if (!x.open(delegate, "kk ibus layout forward test")) {
    guard.restore();
    return kSkipped;
  }
  const xcb_keycode_t key_y =
      xcb_layout_test::find_keycode(x.conn, XKB_KEY_y);
  const xcb_keycode_t key_z =
      xcb_layout_test::find_keycode(x.conn, XKB_KEY_z);
  checks.check(key_y != 0 && key_z != 0,
               "found y and z keycodes under us");

  uint32_t old_keycode = 0;
  uint64_t rebuild_before = 0;
  int stage = 0;
  size_t next_key = 1;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 10.0) {
          checks.check(false, "layout forward test finished before timeout");
          finish();
          stage = 99;
          return;
        }
        if (stage == 0) {
          if (fake.focus_in_count >= 1 && !fake.cursors.empty()) {
            x.send_key(key_y, true);
            mark = Clock::now();
            stage = 1;
          }
        } else if (stage == 1) {
          if (fake.keys.size() >= 1) {
            const FakeIbus::KeyCall call = fake.keys[0];
            checks.check(call.keyval == XKB_KEY_y,
                         "queued key uses old us keyval y");
            old_keycode = call.keycode;
            std::string why;
            guard.set({"-layout", "de"}, &why);
            mark = Clock::now();
            stage = 2;
          }
        } else if (stage == 2) {
          if (since(mark) > 0.15) {
            // Press the physical z key, which gives y under de, to trigger
            // the late rebuild while the old request is still in flight.
            rebuild_before =
                kumiko::detail::xcb_keymap_rebuild_count_for_test();
            x.send_key(key_z, true);
            x.send_key(key_z, false);
            mark = Clock::now();
            stage = 3;
          }
        } else if (stage == 3) {
          if (kumiko::detail::xcb_keymap_rebuild_count_for_test() >
              rebuild_before) {
            checks.check(true, "layout change rebuilt keymap before forward");
            delegate.events.clear();
            fake.emit_forward_key(XKB_KEY_y, old_keycode, 0);
            fake.emit_forward_key(XKB_KEY_y, old_keycode, 1u << 30);
            fake.reply_key(true);
            mark = Clock::now();
            stage = 4;
          } else if (since(mark) > 1.0) {
            checks.check(false, "layout change rebuilt keymap before forward");
            finish();
            stage = 99;
          }
        } else if (stage == 4) {
          if (delegate.events.size() >= 3) {
            const auto& down = delegate.events[0];
            const auto& ch = delegate.events[1];
            const auto& up = delegate.events[2];
            checks.check(down.kind == kumiko::KeyKind::Down &&
                             down.vk == XKB_KEY_y - 0x20 && !down.repeat,
                         "forwarded old y press keeps old key");
            checks.check(ch.kind == kumiko::KeyKind::Char && ch.ch == U'y',
                         "forwarded old y keeps old text");
            checks.check(up.kind == kumiko::KeyKind::Up &&
                             up.vk == XKB_KEY_y - 0x20,
                         "forwarded old y release keeps old key");
            mark = Clock::now();
            stage = 5;
          }
        } else if (stage == 5) {
          if (fake.keys.size() > next_key) {
            const FakeIbus::KeyCall call = fake.keys[next_key];
            if (next_key == 1) {
              checks.check(call.keyval == XKB_KEY_y &&
                               call.keycode != old_keycode &&
                               (call.state & (1u << 30)) == 0,
                           "key pressed after change uses new de keyval y");
            } else if (next_key == 2) {
              checks.check(call.keyval == XKB_KEY_y &&
                               call.keycode != old_keycode &&
                               (call.state & (1u << 30)) != 0,
                           "release pressed after change uses new de keyval y");
            }
            fake.reply_key(true);
            ++next_key;
            if (next_key >= 3) {
              checks.check(delegate.events.size() == 3,
                           "forwarded key is the only delivered key");
              finish();
              stage = 99;
            }
          }
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  const bool restored = guard.restore();
  x.close();
  checks.check(restored, "layout restored");
  checks.check(rc == 0, "layout forward event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_layout_shift(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  xcb_layout_test::LayoutGuard guard;
  const auto setup =
      layout_ibus_setup(guard, checks, "layout command available");
  if (setup != xcb_layout_test::CommandResult::Ok) {
    guard.restore();
    return setup == xcb_layout_test::CommandResult::Missing ? kSkipped : 1;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    guard.restore();
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  LayoutImeDelegate delegate;
  XWindow x;
  if (!x.open(delegate, "kk ibus layout shift test")) {
    guard.restore();
    return kSkipped;
  }
  const xcb_keycode_t key_1 =
      xcb_layout_test::find_keycode(x.conn, XKB_KEY_1);
  checks.check(x.key_a != 0 && key_1 != 0,
               "found a and 1 keycodes under us");
  const uint32_t a_code =
      static_cast<uint32_t>(x.key_a >= 8 ? x.key_a - 8 : x.key_a);
  const uint32_t one_code =
      static_cast<uint32_t>(key_1 >= 8 ? key_1 - 8 : key_1);

  int stage = 0;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  auto fail = [&](const char* what) {
    checks.check(false, what);
    finish();
    stage = 99;
  };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 10.0) {
          fail("layout shift test finished before timeout");
          return;
        }
        switch (stage) {
          case 0:
            if (fake.focus_in_count >= 1 && !fake.cursors.empty()) {
              x.send_key(x.key_a, true);
              mark = Clock::now();
              stage = 1;
            }
            break;
          case 1:
            if (fake.keys.size() >= 1) {
              const FakeIbus::KeyCall call = fake.keys[0];
              checks.check(call.keyval == XKB_KEY_a &&
                               call.keycode == a_code &&
                               (call.state & (1u << 30)) == 0,
                           "initial letter press reaches IBus with a");
              fake.reply_key(true);
              mark = Clock::now();
              stage = 2;
            } else if (since(mark) > 2.0) {
              fail("initial letter press reaches IBus");
            }
            break;
          case 2:
            x.send_key(x.key_a, true, XCB_MOD_MASK_SHIFT);
            mark = Clock::now();
            stage = 3;
            break;
          case 3:
            if (fake.keys.size() >= 2) {
              const FakeIbus::KeyCall call = fake.keys[1];
              checks.check(call.keyval == XKB_KEY_A &&
                               call.keycode == a_code &&
                               (call.state & XCB_MOD_MASK_SHIFT) != 0 &&
                               (call.state & (1u << 30)) == 0,
                           "letter repeat with Shift sends A keyval to IBus");
              fake.reply_key(true);
              mark = Clock::now();
              stage = 4;
            } else if (since(mark) > 2.0) {
              fail("letter repeat with Shift reaches IBus");
            }
            break;
          case 4:
            x.send_key(x.key_a, false);
            mark = Clock::now();
            stage = 5;
            break;
          case 5:
            if (fake.keys.size() >= 3) {
              const FakeIbus::KeyCall call = fake.keys[2];
              checks.check(call.keyval == XKB_KEY_a &&
                               call.keycode == a_code &&
                               (call.state & (1u << 30)) != 0,
                           "letter release after shift repeat sends a keyval");
              fake.reply_key(true);
              mark = Clock::now();
              stage = 6;
            } else if (since(mark) > 2.0) {
              fail("letter release reaches IBus");
            }
            break;
          case 6:
            x.send_key(key_1, true);
            mark = Clock::now();
            stage = 7;
            break;
          case 7:
            if (fake.keys.size() >= 4) {
              const FakeIbus::KeyCall call = fake.keys[3];
              checks.check(call.keyval == XKB_KEY_1 &&
                               call.keycode == one_code &&
                               (call.state & (1u << 30)) == 0,
                           "digit press reaches IBus with 1 keyval");
              fake.reply_key(true);
              mark = Clock::now();
              stage = 8;
            } else if (since(mark) > 2.0) {
              fail("digit press reaches IBus");
            }
            break;
          case 8:
            x.send_key(key_1, true, XCB_MOD_MASK_SHIFT);
            mark = Clock::now();
            stage = 9;
            break;
          case 9:
            if (fake.keys.size() >= 5) {
              const FakeIbus::KeyCall call = fake.keys[4];
              checks.check(call.keyval == XKB_KEY_exclam &&
                               call.keycode == one_code &&
                               (call.state & XCB_MOD_MASK_SHIFT) != 0 &&
                               (call.state & (1u << 30)) == 0,
                           "digit repeat with Shift sends exclam keyval to IBus");
              fake.reply_key(true);
              mark = Clock::now();
              stage = 10;
            } else if (since(mark) > 2.0) {
              fail("digit repeat with Shift reaches IBus");
            }
            break;
          case 10:
            x.send_key(key_1, false);
            mark = Clock::now();
            stage = 11;
            break;
          case 11:
            if (fake.keys.size() >= 6) {
              const FakeIbus::KeyCall call = fake.keys[5];
              checks.check(call.keyval == XKB_KEY_1 &&
                               call.keycode == one_code &&
                               (call.state & (1u << 30)) != 0,
                           "digit release after shift repeat sends 1 keyval");
              fake.reply_key(true);
              finish();
              stage = 99;
            } else if (since(mark) > 2.0) {
              fail("digit release reaches IBus");
            }
            break;
          default:
            break;
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  const bool restored = guard.restore();
  x.close();
  checks.check(restored, "layout restored");
  checks.check(rc == 0, "layout shift event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

int run_layout_shift_forward(Checks& checks) {
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("FAIL: no session bus\n");
    return 1;
  }
  xcb_layout_test::LayoutGuard guard;
  const auto setup =
      layout_ibus_setup(guard, checks, "layout command available");
  if (setup != xcb_layout_test::CommandResult::Ok) {
    guard.restore();
    return setup == xcb_layout_test::CommandResult::Missing ? kSkipped : 1;
  }
  FakeIbus fake;
  if (!fake.init()) {
    std::printf("FAIL: fake IBus setup failed\n");
    guard.restore();
    return 1;
  }
  const std::string bus_address = bus;
  setenv("IBUS_ADDRESS", bus_address.c_str(), 1);
  unsetenv("IBUS_ADDRESS_FILE");

  LayoutImeDelegate delegate;
  XWindow x;
  if (!x.open(delegate, "kk ibus layout shift forward test")) {
    guard.restore();
    return kSkipped;
  }
  const xcb_keycode_t key_y =
      xcb_layout_test::find_keycode(x.conn, XKB_KEY_y);
  const xcb_keycode_t key_z =
      xcb_layout_test::find_keycode(x.conn, XKB_KEY_z);
  checks.check(key_y != 0 && key_z != 0,
               "found y and z keycodes under us");

  uint32_t old_keycode = 0;
  uint64_t rebuild_before = 0;
  int stage = 0;
  size_t next_key = 2;
  Clock::time_point mark = Clock::now();
  const Clock::time_point started = mark;
  auto finish = [&] { kumiko::quit(); };
  auto fail = [&](const char* what) {
    checks.check(false, what);
    finish();
    stage = 99;
  };
  const kumiko::TimerId timer = kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        fake.dispatch();
        if (since(started) > 10.0) {
          fail("layout shift forward test finished before timeout");
          return;
        }
        switch (stage) {
          case 0:
            if (fake.focus_in_count >= 1 && !fake.cursors.empty()) {
              x.send_key(key_y, true);
              mark = Clock::now();
              stage = 1;
            }
            break;
          case 1:
            if (fake.keys.size() >= 1) {
              const FakeIbus::KeyCall call = fake.keys[0];
              checks.check(call.keyval == XKB_KEY_y &&
                               (call.state & (1u << 30)) == 0,
                           "initial press uses old us keyval y");
              old_keycode = call.keycode;
              fake.reply_key(true);
              mark = Clock::now();
              stage = 2;
            } else if (since(mark) > 2.0) {
              fail("initial press reaches IBus");
            }
            break;
          case 2:
            x.send_key(key_y, true, XCB_MOD_MASK_SHIFT);
            mark = Clock::now();
            stage = 3;
            break;
          case 3:
            if (fake.keys.size() >= 2) {
              const FakeIbus::KeyCall call = fake.keys[1];
              checks.check(call.keyval == XKB_KEY_Y &&
                               call.keycode == old_keycode &&
                               (call.state & XCB_MOD_MASK_SHIFT) != 0 &&
                               (call.state & (1u << 30)) == 0,
                           "repeat with Shift sends Y keyval to IBus");
              std::string why;
              if (guard.set({"-layout", "de"}, &why) !=
                  xcb_layout_test::CommandResult::Ok)
                checks.check(false, "de layout set");
              mark = Clock::now();
              stage = 4;
            } else if (since(mark) > 2.0) {
              fail("repeat with Shift reaches IBus");
            }
            break;
          case 4:
            if (since(mark) > 0.15) {
              rebuild_before =
                  kumiko::detail::xcb_keymap_rebuild_count_for_test();
              x.send_key(key_z, true);
              x.send_key(key_z, false);
              mark = Clock::now();
              stage = 5;
            }
            break;
          case 5:
            if (kumiko::detail::xcb_keymap_rebuild_count_for_test() >
                rebuild_before) {
              checks.check(true, "layout change rebuilt keymap before forward");
              delegate.events.clear();
              fake.emit_forward_key(XKB_KEY_Y, old_keycode,
                                    XCB_MOD_MASK_SHIFT);
              fake.emit_forward_key(XKB_KEY_Y, old_keycode,
                                    XCB_MOD_MASK_SHIFT | (1u << 30));
              fake.reply_key(true);
              mark = Clock::now();
              stage = 6;
            } else if (since(mark) > 1.0) {
              fail("layout change rebuilt keymap before forward");
            }
            break;
          case 6:
            if (delegate.events.size() >= 3) {
              const auto& down = delegate.events[0];
              const auto& ch = delegate.events[1];
              const auto& up = delegate.events[2];
              checks.check(down.kind == kumiko::KeyKind::Down &&
                               down.vk == XKB_KEY_y - 0x20 && down.repeat &&
                               down.shift,
                           "forwarded repeat press keeps Y key and repeat");
              checks.check(ch.kind == kumiko::KeyKind::Char && ch.ch == U'Y' &&
                               ch.shift,
                           "forwarded repeat after layout change keeps old text Y");
              checks.check(up.kind == kumiko::KeyKind::Up &&
                               up.vk == XKB_KEY_y - 0x20 && !up.repeat &&
                               up.shift,
                           "forwarded repeat release keeps Y key");
              mark = Clock::now();
              stage = 7;
            }
            break;
          case 7:
            if (fake.keys.size() > next_key) {
              const FakeIbus::KeyCall call = fake.keys[next_key];
              if (next_key == 2) {
                checks.check(call.keyval == XKB_KEY_y &&
                                 call.keycode != old_keycode &&
                                 (call.state & (1u << 30)) == 0,
                             "key after change uses new de keyval y");
              } else if (next_key == 3) {
                checks.check(call.keyval == XKB_KEY_y &&
                                 call.keycode != old_keycode &&
                                 (call.state & (1u << 30)) != 0,
                             "release after change uses new de keyval y");
              }
              fake.reply_key(true);
              ++next_key;
              if (next_key >= 4) {
                checks.check(delegate.events.size() == 3,
                             "forwarded repeat is the only delivered key");
                finish();
                stage = 99;
              }
            }
            break;
          default:
            break;
        }
      },
      true);
  const int rc = kumiko::run();
  kumiko::cancel_timer(timer);
  const bool restored = guard.restore();
  x.close();
  checks.check(restored, "layout restored");
  checks.check(rc == 0, "layout shift forward event loop exits cleanly");
  return checks.failures ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string mode = argc > 1 ? argv[1] : "";
  dbus_threads_init_default();
  Checks checks;
  int rc = 2;
  if (mode == "dead")
    rc = run_dead(checks);
  else if (mode == "quit")
    rc = run_quit(checks);
  else if (mode == "hang")
    rc = run_hang(checks);
  else if (mode == "forward")
    rc = run_forward(checks);
  else if (mode == "switch")
    rc = run_switch(checks);
  else if (mode == "password")
    rc = run_password(checks);
  else if (mode == "autotype")
    rc = run_autotype(checks);
  else if (mode == "reconnect")
    rc = run_reconnect(checks);
  else if (mode == "repeat")
    rc = run_repeat(checks);
  else if (mode == "repeat_forward")
    rc = run_repeat_forward(checks);
  else if (mode == "space_repeat")
    rc = run_space_repeat(checks);
  else if (mode == "textarea")
    rc = run_textarea(checks);
  else if (mode == "click_cancel")
    rc = run_click_cancel(checks);
  else if (mode == "lifetime")
    rc = run_lifetime(checks);
  else if (mode == "preedit_click")
    rc = run_preedit_click(checks);
  else if (mode == "preedit_focus")
    rc = run_preedit_focus(checks);
  else if (mode == "preedit_refused")
    rc = run_preedit_refused(checks);
  else if (mode == "preedit_drop")
    rc = run_preedit_drop(checks);
  else if (mode == "instant_close")
    rc = run_instant_close(checks);
  else if (mode == "layout_dead")
    rc = run_layout_dead(checks);
  else if (mode == "layout_compose")
    rc = run_layout_compose(checks);
  else if (mode == "layout_forward")
    rc = run_layout_forward(checks);
  else if (mode == "layout_shift")
    rc = run_layout_shift(checks);
  else if (mode == "layout_shift_forward")
    rc = run_layout_shift_forward(checks);
  else {
    std::printf("unknown mode: %s\n", mode.c_str());
    return 2;
  }
  std::printf("RESULT: %s\n", checks.failures ? "FAIL" : "OK");
  return rc;
}
