// X11 keyboard layout changes while a window is open. Runs a private Xvfb
// display with setxkbmap; exits 77 when the display or setxkbmap is missing.
// Modes: usde, burst, held, repeat, shift, groups, ctrl, plain_dead, failure.

#include <xcb/xcb.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/window.h"
#include "platform/unix_xcb/xcb_test_hooks.h"
#include "xcb_layout_helpers.h"

namespace {

using namespace kumiko;

constexpr int kSkipped = 77;
constexpr uint16_t kGroup1 = 1u << 13;

int g_failures = 0;
long long g_phase_ticks = 0;
std::chrono::steady_clock::time_point g_phase_start{};

long long phase_elapsed_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - g_phase_start)
      .count();
}

void check(bool cond, const char* what) {
  std::printf("%s: %s\n", cond ? "PASS" : "FAIL", what);
  if (!cond) ++g_failures;
  std::fflush(stdout);
}

class KeyDelegate final : public WindowDelegate {
 public:
  void on_paint(Canvas&) override {}
  void on_key(const KeyEvent& e) override { events.push_back(e); }
  std::vector<KeyEvent> events;
};

void dump_events(const std::vector<KeyEvent>& events) {
  for (const KeyEvent& e : events) {
    const char* kind = e.kind == KeyKind::Down    ? "down"
                       : e.kind == KeyKind::Char  ? "char"
                                                  : "up";
    if (e.kind == KeyKind::Char) {
      std::printf("  %s U+%04X ctrl=%d alt=%d shift=%d\n", kind,
                  static_cast<unsigned>(e.ch), e.ctrl, e.alt, e.shift);
    } else {
      std::printf("  %s vk=0x%X repeat=%d ctrl=%d alt=%d shift=%d\n", kind,
                  e.vk, e.repeat, e.ctrl, e.alt, e.shift);
    }
  }
  std::fflush(stdout);
}

bool is_key_sequence(const std::vector<KeyEvent>& events, uint32_t vk,
                     bool expect_char, char32_t ch, bool repeat_press = false,
                     bool ctrl = false) {
  const size_t expected = expect_char ? 3u : 2u;
  if (events.size() != expected) return false;
  size_t index = 0;
  const KeyEvent& down = events[index++];
  if (down.kind != KeyKind::Down || down.vk != vk ||
      down.repeat != repeat_press || down.ctrl != ctrl || down.alt ||
      down.shift)
    return false;
  if (expect_char) {
    const KeyEvent& character = events[index++];
    if (character.kind != KeyKind::Char || character.ch != ch ||
        character.ctrl != ctrl)
      return false;
  }
  const KeyEvent& up = events[index++];
  if (up.kind != KeyKind::Up || up.vk != vk || up.repeat || up.ctrl != ctrl ||
      up.alt || up.shift)
    return false;
  return true;
}

void check_key(const char* name, const std::vector<KeyEvent>& events,
               uint32_t vk, bool expect_char, char32_t ch,
               bool repeat_press = false, bool ctrl = false) {
  const bool ok =
      is_key_sequence(events, vk, expect_char, ch, repeat_press, ctrl);
  check(ok, name);
  if (!ok) dump_events(events);
}

struct ExpectedEvent {
  KeyKind kind;
  uint32_t vk = 0;
  char32_t ch = 0;
  bool repeat = false;
  bool shift = false;
};

ExpectedEvent expected_down(uint32_t vk, bool repeat, bool shift) {
  return {KeyKind::Down, vk, 0, repeat, shift};
}

ExpectedEvent expected_up(uint32_t vk, bool repeat, bool shift) {
  return {KeyKind::Up, vk, 0, repeat, shift};
}

ExpectedEvent expected_char(char32_t ch, bool shift) {
  return {KeyKind::Char, 0, ch, false, shift};
}

void check_events(const char* name, const std::vector<KeyEvent>& events,
                  std::initializer_list<ExpectedEvent> expected) {
  bool ok = events.size() == expected.size();
  if (ok) {
    size_t index = 0;
    for (const ExpectedEvent& want : expected) {
      const KeyEvent& got = events[index++];
      if (got.kind != want.kind || got.ctrl || got.alt ||
          got.shift != want.shift) {
        ok = false;
        break;
      }
      if (got.kind == KeyKind::Char) {
        if (got.ch != want.ch || got.vk != 0 || got.repeat) {
          ok = false;
          break;
        }
      } else if (got.vk != want.vk || got.repeat != want.repeat) {
        ok = false;
        break;
      }
    }
  }
  check(ok, name);
  if (!ok) dump_events(events);
}

struct TestWindow {
  xcb_connection_t* conn = nullptr;
  xcb_window_t root = 0;
  std::unique_ptr<Window> window;
  KeyDelegate delegate;

  bool open(const char* title) {
    conn = xcb_connect(nullptr, nullptr);
    if (!conn || xcb_connection_has_error(conn)) return false;
    xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(conn));
    if (!it.rem) return false;
    root = it.data->root;
    WindowDesc desc;
    desc.title = title;
    desc.width = 300;
    desc.height = 180;
    window = Window::create(desc, delegate);
    if (!window) return false;
    window->show();
    xcb_set_input_focus(conn, XCB_INPUT_FOCUS_PARENT, xid(),
                        XCB_CURRENT_TIME);
    xcb_flush(conn);
    return true;
  }

  xcb_window_t xid() const {
    return window ? static_cast<xcb_window_t>(window->native_handle()) : 0;
  }

  void send(uint32_t sym, bool press, uint16_t state = 0) {
    const xcb_keycode_t keycode =
        xcb_layout_test::find_keycode(conn, sym);
    xcb_layout_test::send_key(conn, xid(), root, keycode, press, state);
  }

  void send_code(uint8_t keycode, bool press, uint16_t state = 0) {
    xcb_layout_test::send_key(conn, xid(), root, keycode, press, state);
  }

  void sync() {
    if (!conn) return;
    free(xcb_get_input_focus_reply(conn, xcb_get_input_focus(conn), nullptr));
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

struct Phase {
  std::string name;
  std::function<void()> begin;
  std::function<bool()> ready;
  int timeout_ms = 3000;
};

class Runner {
 public:
  explicit Runner(std::vector<Phase> phases) : phases_(std::move(phases)) {}

  void run() {
    timer_ = set_timer(
        std::chrono::milliseconds(10), [this] { tick(); }, true);
    kumiko::run();
    if (timer_) {
      cancel_timer(timer_);
      timer_ = 0;
    }
  }

 private:
  void tick() {
    if (finished_) return;
    if (!active_) {
      if (next_ >= phases_.size()) {
        finish();
        return;
      }
      active_ = &phases_[next_++];
      started_ = std::chrono::steady_clock::now();
      g_phase_start = started_;
      g_phase_ticks = 0;
      if (active_->begin) active_->begin();
      return;
    }
    ++g_phase_ticks;
    if (active_->ready && active_->ready()) {
      active_ = nullptr;
      return;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started_);
    if (elapsed.count() > active_->timeout_ms) {
      std::printf("FAIL: phase timed out: %s\n", active_->name.c_str());
      std::fflush(stdout);
      ++g_failures;
      finish();
    }
  }

  void finish() {
    if (finished_) return;
    finished_ = true;
    kumiko::quit();
  }

  std::vector<Phase> phases_;
  size_t next_ = 0;
  const Phase* active_ = nullptr;
  std::chrono::steady_clock::time_point started_{};
  TimerId timer_ = 0;
  bool finished_ = false;
};

void wait_ticks_phase(std::vector<Phase>& phases, int ticks = 4) {
  phases.push_back({"settle", {}, [ticks] { return g_phase_ticks >= ticks; }});
}

void build_usde(xcb_layout_test::LayoutGuard& guard, TestWindow& bed) {
  std::vector<Phase> phases;
  wait_ticks_phase(phases);
  xcb_keycode_t key_y = 0;
  xcb_keycode_t key_z = 0;
  xcb_keycode_t key_u = 0;
  phases.push_back({"us y", [&] {
                      key_y = xcb_layout_test::find_keycode(
                          bed.conn, XKB_KEY_y);
                      key_z = xcb_layout_test::find_keycode(
                          bed.conn, XKB_KEY_z);
                      check(key_y != 0 && key_z != 0,
                            "found y and z keycodes under us");
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true);
                      bed.send_code(key_y, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("us y gives y", bed.delegate.events,
                                XKB_KEY_y - 0x20, true, U'y');
                      return true;
                    }});
  phases.push_back({"us z", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_z, true);
                      bed.send_code(key_z, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("us z gives z", bed.delegate.events,
                                XKB_KEY_z - 0x20, true, U'z');
                      return true;
                    }});
  phases.push_back({"change to de", [&] {
                      std::string why;
                      guard.set({"-layout", "de"}, &why);
                      key_u = 0;
                    },
                    [&] {
                      xcb_keycode_t u =
                          xcb_layout_test::find_keycode(bed.conn,
                                                        XKB_KEY_udiaeresis);
                      if (!u) return false;
                      key_u = u;
                      return true;
                    }});
  phases.push_back({"de y", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true);
                      bed.send_code(key_y, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("de y key gives z", bed.delegate.events,
                                XKB_KEY_z - 0x20, true, U'z');
                      return true;
                    }});
  phases.push_back({"de z", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_z, true);
                      bed.send_code(key_z, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("de z key gives y", bed.delegate.events,
                                XKB_KEY_y - 0x20, true, U'y');
                      return true;
                    }});
  phases.push_back({"de ü", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_u, true);
                      bed.send_code(key_u, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("de gives ü", bed.delegate.events,
                                XKB_KEY_udiaeresis, true, U'\u00FC');
                      return true;
                    }});
  phases.push_back({"back to us", [&] {
                      std::string why;
                      guard.set({"-layout", "us"}, &why);
                    },
                    [&] { return true; }});
  phases.push_back({"us again", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true);
                      bed.send_code(key_y, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("us again y gives y", bed.delegate.events,
                                XKB_KEY_y - 0x20, true, U'y');
                      return true;
                    }});
  Runner runner(std::move(phases));
  runner.run();
}

void build_burst(xcb_layout_test::LayoutGuard& guard, TestWindow& bed) {
  std::vector<Phase> phases;
  wait_ticks_phase(phases);
  xcb_keycode_t key_y = 0;
  phases.push_back({"burst queue and changes", [&] {
                      key_y = xcb_layout_test::find_keycode(
                          bed.conn, XKB_KEY_y);
                      check(key_y != 0, "found y keycode under us");
                      bed.delegate.events.clear();
                      kumiko::detail::xcb_keymap_reset_rebuild_count_for_test();
                      bed.send_code(key_y, true);
                      bed.send_code(key_y, false);
                      bed.sync();
                      std::string why;
                      guard.set({"-layout", "de"}, &why);
                      guard.set({"-layout", "us"}, &why);
                      guard.set({"-layout", "de"}, &why);
                    },
                    [] { return true; }});
  phases.push_back({"queued key used old map", {},
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("key queued before changes uses old us",
                                bed.delegate.events, XKB_KEY_y - 0x20, true,
                                U'y');
                      check(kumiko::detail::xcb_keymap_rebuild_count_for_test() ==
                                0,
                            "no rebuild until the next key");
                      return true;
                    }});
  phases.push_back({"burst one rebuild", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true);
                      bed.send_code(key_y, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("after three changes key y gives z",
                                bed.delegate.events, XKB_KEY_z - 0x20, true,
                                U'z');
                      check(kumiko::detail::xcb_keymap_rebuild_count_for_test() ==
                                1,
                            "three layout changes cause one rebuild");
                      return true;
                    }});
  Runner runner(std::move(phases));
  runner.run();
}

void build_held(xcb_layout_test::LayoutGuard& guard, TestWindow& bed) {
  std::vector<Phase> phases;
  wait_ticks_phase(phases);
  xcb_keycode_t key_y = 0;
  phases.push_back({"held press", [&] {
                      key_y = xcb_layout_test::find_keycode(
                          bed.conn, XKB_KEY_y);
                      check(key_y != 0, "found y keycode under us");
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 2) return false;
                      check(bed.delegate.events[0].kind == KeyKind::Down &&
                                bed.delegate.events[0].vk ==
                                    XKB_KEY_y - 0x20 &&
                                !bed.delegate.events[0].repeat,
                            "press y is not a repeat");
                      if (bed.delegate.events.size() >= 2)
                        check(bed.delegate.events[1].kind == KeyKind::Char &&
                                  bed.delegate.events[1].ch == U'y',
                              "press y gives y");
                      return true;
                    }});
  phases.push_back({"held change and release", [&] {
                      std::string why;
                      guard.set({"-layout", "de"}, &why);
                      bed.send_code(key_y, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      const KeyEvent& up = bed.delegate.events[2];
                      check(up.kind == KeyKind::Up &&
                                up.vk == XKB_KEY_y - 0x20 && !up.repeat,
                            "release keeps the pressed key Y after change");
                      return true;
                    }});
  phases.push_back({"fresh press new map", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true);
                      bed.send_code(key_y, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("fresh press uses new layout z",
                                bed.delegate.events, XKB_KEY_z - 0x20, true,
                                U'z', false);
                      return true;
                    }});
  phases.push_back({"focus loss clears held key", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true);
                      bed.sync();
                    },
                    [&] {
                      return bed.delegate.events.size() >= 2;
                    }});
  phases.push_back({"focus out", [&] {
                      xcb_set_input_focus(bed.conn, XCB_INPUT_FOCUS_NONE,
                                          XCB_NONE, XCB_CURRENT_TIME);
                      xcb_flush(bed.conn);
                    },
                    [&] { return g_phase_ticks >= 3; }});
  phases.push_back({"focus in and fresh press", [&] {
                      xcb_set_input_focus(bed.conn, XCB_INPUT_FOCUS_PARENT,
                                          bed.xid(), XCB_CURRENT_TIME);
                      xcb_flush(bed.conn);
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true);
                      bed.send_code(key_y, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("fresh press after focus loss is not repeat",
                                bed.delegate.events, XKB_KEY_z - 0x20, true,
                                U'z', false);
                      return true;
                    }});
  Runner runner(std::move(phases));
  runner.run();
}

void build_repeat(xcb_layout_test::LayoutGuard& guard, TestWindow& bed) {
  std::vector<Phase> phases;
  wait_ticks_phase(phases);
  xcb_keycode_t key_y = 0;
  phases.push_back({"repeat initial press", [&] {
                      key_y = xcb_layout_test::find_keycode(
                          bed.conn, XKB_KEY_y);
                      check(key_y != 0, "found y keycode under us");
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true);
                    },
                    [&] { return bed.delegate.events.size() >= 2; }});
  phases.push_back({"change and repeat press", [&] {
                      std::string why;
                      guard.set({"-layout", "de"}, &why);
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 2) return false;
                      const KeyEvent& down = bed.delegate.events[0];
                      const KeyEvent& character = bed.delegate.events[1];
                      check(down.kind == KeyKind::Down &&
                                down.vk == XKB_KEY_y - 0x20 && down.repeat,
                            "repeat across change keeps pressed key Y");
                      check(character.kind == KeyKind::Char &&
                                character.ch == U'y',
                            "repeat across change gives y");
                      return true;
                    }});
  phases.push_back({"repeat release", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_y, false);
                    },
                    [&] {
                      if (bed.delegate.events.empty()) return false;
                      const KeyEvent& up = bed.delegate.events[0];
                      check(up.kind == KeyKind::Up &&
                                up.vk == XKB_KEY_y - 0x20 && !up.repeat &&
                                bed.delegate.events.size() == 1,
                            "repeat release keeps pressed key Y");
                      return true;
                    }});
  phases.push_back({"fresh press after repeat", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true);
                      bed.send_code(key_y, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("fresh press after repeat gives z",
                                bed.delegate.events, XKB_KEY_z - 0x20, true,
                                U'z', false);
                      return true;
                    }});
  Runner runner(std::move(phases));
  runner.run();
}

void build_shift(xcb_layout_test::LayoutGuard& guard, TestWindow& bed) {
  std::vector<Phase> phases;
  wait_ticks_phase(phases);
  xcb_keycode_t key_a = 0;
  xcb_keycode_t key_1 = 0;
  xcb_keycode_t key_y = 0;
  phases.push_back({"shift keys", [&] {
                      key_a = xcb_layout_test::find_keycode(
                          bed.conn, XKB_KEY_a);
                      key_1 = xcb_layout_test::find_keycode(
                          bed.conn, XKB_KEY_1);
                      key_y = xcb_layout_test::find_keycode(
                          bed.conn, XKB_KEY_y);
                      check(key_a != 0 && key_1 != 0 && key_y != 0,
                            "found a, 1 and y keycodes under us");
                    },
                    [] { return true; }});
  phases.push_back({"letter repeats follow shift", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_a, true, 0);
                      bed.send_code(key_a, true, 0);
                      bed.send_code(key_a, true, XCB_MOD_MASK_SHIFT);
                      bed.send_code(key_a, true, 0);
                      bed.send_code(key_a, false, 0);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 9) return false;
                      check_events("letter repeats follow shift state",
                                   bed.delegate.events,
                                   {expected_down(65, false, false),
                                    expected_char(U'a', false),
                                    expected_down(65, true, false),
                                    expected_char(U'a', false),
                                    expected_down(65, true, true),
                                    expected_char(U'A', true),
                                    expected_down(65, true, false),
                                    expected_char(U'a', false),
                                    expected_up(65, false, false)});
                      return true;
                    }});
  phases.push_back({"digit repeats follow shift", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_1, true, 0);
                      bed.send_code(key_1, true, 0);
                      bed.send_code(key_1, true, XCB_MOD_MASK_SHIFT);
                      bed.send_code(key_1, true, 0);
                      bed.send_code(key_1, false, 0);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 9) return false;
                      check_events("digit repeats follow shift state",
                                   bed.delegate.events,
                                   {expected_down(XKB_KEY_1, false, false),
                                    expected_char(U'1', false),
                                    expected_down(XKB_KEY_1, true, false),
                                    expected_char(U'1', false),
                                    expected_down(XKB_KEY_exclam, true, true),
                                    expected_char(U'!', true),
                                    expected_down(XKB_KEY_1, true, false),
                                    expected_char(U'1', false),
                                    expected_up(XKB_KEY_1, false, false)});
                      return true;
                    }});
  phases.push_back({"shift released before key release", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_1, true, XCB_MOD_MASK_SHIFT);
                      bed.send_code(key_1, false, 0);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_events("release after shift release names key 1",
                                   bed.delegate.events,
                                   {expected_down(XKB_KEY_exclam, false, true),
                                    expected_char(U'!', true),
                                    expected_up(XKB_KEY_1, false, false)});
                      return true;
                    }});
  phases.push_back({"shift repeat before layout change", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true, 0);
                      bed.send_code(key_y, true, XCB_MOD_MASK_SHIFT);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 4) return false;
                      check_events("shift repeat before layout change gives Y",
                                   bed.delegate.events,
                                   {expected_down(XKB_KEY_y - 0x20, false,
                                                  false),
                                    expected_char(U'y', false),
                                    expected_down(XKB_KEY_y - 0x20, true,
                                                  true),
                                    expected_char(U'Y', true)});
                      return true;
                    }});
  phases.push_back({"change layout after shift repeat", [&] {
                      std::string why;
                      guard.set({"-layout", "de"}, &why);
                    },
                    [] { return true; }});
  phases.push_back({"repeat after layout change", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true, XCB_MOD_MASK_SHIFT);
                      bed.send_code(key_y, false, XCB_MOD_MASK_SHIFT);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_events(
                          "layout change keeps pressed y, not shift Y or de z",
                          bed.delegate.events,
                          {expected_down(XKB_KEY_y - 0x20, true, true),
                           expected_char(U'y', true),
                           expected_up(XKB_KEY_y - 0x20, false, true)});
                      return true;
                    }});
  Runner runner(std::move(phases));
  runner.run();
}

void build_groups(xcb_layout_test::LayoutGuard& guard, TestWindow& bed) {
  std::vector<Phase> phases;
  wait_ticks_phase(phases);
  xcb_keycode_t key_y = 0;
  phases.push_back({"group 0 before change", [&] {
                      key_y = xcb_layout_test::find_keycode(
                          bed.conn, XKB_KEY_y);
                      check(key_y != 0, "found y keycode in us,de");
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true);
                      bed.send_code(key_y, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("group 0 before change gives y",
                                bed.delegate.events, XKB_KEY_y - 0x20, true,
                                U'y');
                      return true;
                    }});
  phases.push_back({"group 1 before change", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true, kGroup1);
                      bed.send_code(key_y, false, kGroup1);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("group 1 before change gives z",
                                bed.delegate.events, XKB_KEY_z - 0x20, true,
                                U'z');
                      return true;
                    }});
  phases.push_back({"change group order", [&] {
                      std::string why;
                      guard.set({"-layout", "de,us"}, &why);
                    },
                    [&] { return true; }});
  phases.push_back({"group 0 after change", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true);
                      bed.send_code(key_y, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("group 0 after change gives z",
                                bed.delegate.events, XKB_KEY_z - 0x20, true,
                                U'z');
                      return true;
                    }});
  phases.push_back({"group 1 after change", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true, kGroup1);
                      bed.send_code(key_y, false, kGroup1);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("group 1 after change gives y",
                                bed.delegate.events, XKB_KEY_y - 0x20, true,
                                U'y');
                      return true;
                    }});
  Runner runner(std::move(phases));
  runner.run();
}

void build_ctrl(xcb_layout_test::LayoutGuard& guard, TestWindow& bed) {
  std::vector<Phase> phases;
  wait_ticks_phase(phases);
  xcb_keycode_t key_y = 0;
  phases.push_back({"ctrl before change", [&] {
                      key_y = xcb_layout_test::find_keycode(
                          bed.conn, XKB_KEY_y);
                      check(key_y != 0, "found y keycode under us");
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true, XCB_MOD_MASK_CONTROL);
                      bed.send_code(key_y, false, XCB_MOD_MASK_CONTROL);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 2) return false;
                      check_key("ctrl+y before change gives Y shortcut",
                                bed.delegate.events, XKB_KEY_y - 0x20, false,
                                0, false, true);
                      return true;
                    }});
  phases.push_back({"change to de", [&] {
                      std::string why;
                      guard.set({"-layout", "de"}, &why);
                    },
                    [&] { return true; }});
  phases.push_back({"ctrl after change", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true, XCB_MOD_MASK_CONTROL);
                      bed.send_code(key_y, false, XCB_MOD_MASK_CONTROL);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 2) return false;
                      check_key("ctrl+y key after change gives Z shortcut",
                                bed.delegate.events, XKB_KEY_z - 0x20, false,
                                0, false, true);
                      return true;
                    }});
  Runner runner(std::move(phases));
  runner.run();
}

void build_plain_dead(xcb_layout_test::LayoutGuard& guard,
                      TestWindow& bed) {
  std::vector<Phase> phases;
  wait_ticks_phase(phases);
  xcb_keycode_t dead_key = 0;
  xcb_keycode_t key_e = 0;
  phases.push_back({"change to us intl", [&] {
                      std::string why;
                      guard.set({"-layout", "us", "-variant", "intl"}, &why);
                      dead_key = 0;
                      key_e = 0;
                    },
                    [&] {
                      dead_key = xcb_layout_test::find_keycode(
                          bed.conn, XKB_KEY_dead_acute);
                      key_e =
                          xcb_layout_test::find_keycode(bed.conn, XKB_KEY_e);
                      return dead_key != 0 && key_e != 0;
                    }});
  phases.push_back({"plain dead key", [&] {
                      bed.delegate.events.clear();
                      bed.send_code(dead_key, true);
                      bed.send_code(dead_key, false);
                      bed.send_code(key_e, true);
                      bed.send_code(key_e, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 5) return false;
                      check(bed.delegate.events[0].kind == KeyKind::Down &&
                                bed.delegate.events[0].vk ==
                                    XKB_KEY_dead_acute &&
                                !bed.delegate.events[0].repeat,
                            "dead key press reports dead_acute vk");
                      check(bed.delegate.events[1].kind == KeyKind::Up &&
                                bed.delegate.events[1].vk ==
                                    XKB_KEY_dead_acute,
                            "dead key release reports dead_acute vk");
                      check_key("e after dead key gives plain e",
                                std::vector<KeyEvent>(
                                    bed.delegate.events.begin() + 2,
                                    bed.delegate.events.end()),
                                XKB_KEY_e - 0x20, true, U'e');
                      bool has_accent = false;
                      for (const KeyEvent& e : bed.delegate.events)
                        if (e.kind == KeyKind::Char && e.ch == U'\u00E9')
                          has_accent = true;
                      check(!has_accent,
                            "without an input method dead key is not composed");
                      return true;
                    }});
  Runner runner(std::move(phases));
  runner.run();
}

void build_failure(xcb_layout_test::LayoutGuard& guard, TestWindow& bed) {
  std::vector<Phase> phases;
  wait_ticks_phase(phases);
  xcb_keycode_t key_y = 0;
  uint64_t count = 0;
  phases.push_back({"find y", [&] {
                      key_y = xcb_layout_test::find_keycode(
                          bed.conn, XKB_KEY_y);
                      check(key_y != 0, "found y keycode under us");
                      count =
                          kumiko::detail::xcb_keymap_rebuild_count_for_test();
                    },
                    [] { return true; }});
  phases.push_back({"keymap failure keeps old pair", [&] {
                      kumiko::detail::xcb_keymap_fail_next_rebuild_for_test(1);
                      std::string why;
                      guard.set({"-layout", "de"}, &why);
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true);
                      bed.send_code(key_y, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("keymap failure keeps us y",
                                bed.delegate.events, XKB_KEY_y - 0x20, true,
                                U'y');
                      check(kumiko::detail::xcb_keymap_rebuild_count_for_test() ==
                                count,
                            "failed keymap rebuild is not counted");
                      return true;
                    }});
  phases.push_back({"next change retries", [&] {
                      std::string why;
                      guard.set({"-layout", "de", "-variant", "nodeadkeys"},
                                &why);
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true);
                      bed.send_code(key_y, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("next change rebuilds to de nodeadkeys z",
                                bed.delegate.events, XKB_KEY_z - 0x20, true,
                                U'z');
                      count =
                          kumiko::detail::xcb_keymap_rebuild_count_for_test();
                      return true;
                    }});
  phases.push_back({"state failure keeps old pair", [&] {
                      kumiko::detail::xcb_keymap_fail_next_rebuild_for_test(2);
                      std::string why;
                      guard.set({"-layout", "us"}, &why);
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true);
                      bed.send_code(key_y, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("state failure keeps de z",
                                bed.delegate.events, XKB_KEY_z - 0x20, true,
                                U'z');
                      check(kumiko::detail::xcb_keymap_rebuild_count_for_test() ==
                                count,
                            "failed state rebuild is not counted");
                      return true;
                    }});
  phases.push_back({"next change after state failure", [&] {
                      std::string why;
                      guard.set({"-layout", "us", "-variant", "intl"}, &why);
                      bed.delegate.events.clear();
                      bed.send_code(key_y, true);
                      bed.send_code(key_y, false);
                    },
                    [&] {
                      if (bed.delegate.events.size() < 3) return false;
                      check_key("next change after state failure gives us y",
                                bed.delegate.events, XKB_KEY_y - 0x20, true,
                                U'y');
                      check(kumiko::detail::xcb_keymap_rebuild_count_for_test() ==
                                count + 1,
                            "successful rebuild is counted");
                      return true;
                    }});
  Runner runner(std::move(phases));
  runner.run();
}

}  // namespace

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  const std::string mode = argc > 1 ? argv[1] : "";
  if (mode != "usde" && mode != "burst" && mode != "held" &&
      mode != "repeat" && mode != "shift" && mode != "groups" &&
      mode != "ctrl" && mode != "plain_dead" && mode != "failure") {
    std::printf("unknown mode: %s\n", mode.c_str());
    return 1;
  }
  if (!std::getenv("DISPLAY") || !*std::getenv("DISPLAY")) {
    std::printf("no display, skipped\n");
    return kSkipped;
  }

  xcb_layout_test::LayoutGuard guard;
  std::string why;
  const auto begin = guard.begin(&why);
  if (begin == xcb_layout_test::CommandResult::Missing) {
    std::printf("setxkbmap not found: skipped\n");
    return kSkipped;
  }
  if (begin != xcb_layout_test::CommandResult::Ok) {
    std::printf("FAIL: keyboard layout setup: %s\n", why.c_str());
    return 1;
  }

  const std::vector<std::string> baseline =
      mode == "groups" ? std::vector<std::string>{"-layout", "us,de"}
                       : std::vector<std::string>{"-layout", "us"};
  if (guard.set(baseline, &why) != xcb_layout_test::CommandResult::Ok) {
    std::printf("FAIL: could not set baseline layout: %s\n", why.c_str());
    guard.restore();
    return 1;
  }

  TestWindow bed;
  if (!bed.open("kk layout test")) {
    std::printf("no display, skipped\n");
    guard.restore();
    return kSkipped;
  }

  if (mode == "usde")
    build_usde(guard, bed);
  else if (mode == "burst")
    build_burst(guard, bed);
  else if (mode == "held")
    build_held(guard, bed);
  else if (mode == "repeat")
    build_repeat(guard, bed);
  else if (mode == "shift")
    build_shift(guard, bed);
  else if (mode == "groups")
    build_groups(guard, bed);
  else if (mode == "ctrl")
    build_ctrl(guard, bed);
  else if (mode == "plain_dead")
    build_plain_dead(guard, bed);
  else if (mode == "failure")
    build_failure(guard, bed);

  const bool restored = guard.restore();
  bed.close();
  if (!restored) ++g_failures;
  if (g_failures) {
    std::printf("%d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("PASS: xcb_layout_test %s\n", mode.c_str());
  return 0;
}
