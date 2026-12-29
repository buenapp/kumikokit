// Exercises the AT-SPI bridge against a real accessibility bus. Skips with
// 77 when no accessibility bus is available. Run under dbus-run-session
// with at-spi-bus-launcher (see tests/run_atspi_runtime.sh).
#include <dbus/dbus.h>
#include <algorithm>
#if defined(KUMIKOKIT_TEST_X11)
#include <xcb/xcb.h>
#elif defined(KUMIKOKIT_TEST_WAYLAND)
#include "wayland_test_server.h"
#endif

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "kumikokit/a11y.h"
#include "kumikokit/app.h"
#include "kumikokit/ui/dialog.h"
#include "kumikokit/ui/label.h"
#include "kumikokit/ui/listview.h"
#include "kumikokit/ui/scrollview.h"
#include "kumikokit/ui/tab_strip.h"
#include "kumikokit/ui/tabs.h"
#include "kumikokit/ui/textarea.h"
#include "kumikokit/ui/textfield.h"
#include "kumikokit/ui/view.h"
#include "kumikokit/ui/widget.h"

namespace {

constexpr int kSkipped = 77;
constexpr const char* kTitle = "atspi runtime";
constexpr const char* kSecondTitle = "atspi runtime second";

constexpr const char* kAccessible = "org.a11y.atspi.Accessible";
constexpr const char* kProperties = "org.freedesktop.DBus.Properties";
constexpr const char* kObjectEvent = "org.a11y.atspi.Event.Object";
constexpr const char* kWindowEvent = "org.a11y.atspi.Event.Window";
constexpr uint32_t kStateActive = 1;
constexpr uint32_t kStateFocused = 12;
constexpr uint32_t kStateModal = 16;
constexpr uint32_t kStateSingleLine = 26;
constexpr uint32_t kStateSelectableText = 38;
constexpr uint32_t kRoleDialog = 16;
constexpr uint32_t kRoleFrame = 23;
constexpr uint32_t kRoleLabel = 29;
constexpr uint32_t kRoleList = 31;
constexpr uint32_t kRoleListItem = 32;
constexpr uint32_t kRolePageTab = 37;
constexpr uint32_t kRolePageTabList = 38;
constexpr uint32_t kRoleGroup = 39;
constexpr uint32_t kRolePasswordText = 40;
constexpr uint32_t kRoleButton = 43;
constexpr uint32_t kRoleEntry = 79;
constexpr int kFocusWaitMs = 3000;

class TestGroup final : public kumiko::View {
 public:
  bool a11y_exposed() const override { return true; }
  kumiko::a11y::Role a11y_role() const override {
    return kumiko::a11y::Role::Group;
  }
  std::string a11y_name() const override { return "group"; }
};

class TestItem final : public kumiko::View {
 public:
  bool selected = false;
  bool a11y_exposed() const override { return true; }
  kumiko::a11y::Role a11y_role() const override {
    return kumiko::a11y::Role::ListItem;
  }
  std::string a11y_name() const override { return "item"; }
  bool a11y_selected() const override { return selected; }
  void set_selected(bool value) {
    if (selected == value) return;
    selected = value;
    kumiko::a11y::notify(*this, kumiko::a11y::Change::Selected);
  }
};

class ListRowModel final : public kumiko::ListView::Model {
 public:
  std::vector<std::string> names;
  mutable std::atomic<int> select_calls{0};

  size_t row_count() const override { return names.size(); }
  float row_height(size_t, float) const override { return 20.0f; }
  float estimated_row_height(size_t, float) const override { return 20.0f; }
  void bind_row(kumiko::View& row, size_t index) override {
    auto& simple = static_cast<kumiko::SimpleListRow&>(row);
    simple.set_label(names[index]);
    simple.set_on_select([this] { select_calls.fetch_add(1); });
  }
};

class OwnRow final : public kumiko::View {
 public:
  bool selected = false;
  std::atomic<int>* selects = nullptr;
  bool a11y_exposed() const override { return true; }
  kumiko::a11y::Role a11y_role() const override {
    return kumiko::a11y::Role::ListItem;
  }
  bool a11y_selected() const override { return selected; }
  kumiko::a11y::Action a11y_actions() const override {
    return kumiko::a11y::Action::Select;
  }
  bool a11y_perform(kumiko::a11y::Action action, std::string_view,
                    double) override {
    if (action != kumiko::a11y::Action::Select) return false;
    if (selects) selects->fetch_add(1);
    selected = true;
    kumiko::a11y::notify(*this, kumiko::a11y::Change::Selected);
    return true;
  }
};

class OwnRowModel final : public kumiko::ListView::Model {
 public:
  mutable std::atomic<int> selects{0};
  size_t row_count() const override { return 4; }
  float row_height(size_t, float) const override { return 20.0f; }
  void bind_row(kumiko::View& row, size_t) override {
    static_cast<OwnRow&>(row).selects =
        const_cast<std::atomic<int>*>(&selects);
  }
};

struct CapturedEvent {
  std::string interface;
  std::string path;
  std::string member;
  std::string detail;
  std::string text;
  std::string child_bus;
  std::string child_path;
  int32_t a = 0;
  int32_t b = 0;
  bool has_text = false;
  bool has_child = false;
  std::string variant_text;
  bool has_variant_text = false;
  uint32_t variant_uint = 0;
  bool has_variant_uint = false;
};

struct EventLog {
  std::mutex mu;
  std::vector<CapturedEvent> events;

  void clear() {
    std::lock_guard<std::mutex> lock(mu);
    events.clear();
  }

  std::vector<CapturedEvent> snapshot() {
    std::lock_guard<std::mutex> lock(mu);
    return events;
  }
};

struct TestState {
  EventLog log;
  std::atomic<uint64_t> added_label_id{0};
};

struct TestWindowHandle {
  uintptr_t native = 0;
  int index = 0;
};

// Drives real platform keyboard focus. Wayland uses the in-process
// compositor; X11 sets input focus on its own connection.
class FocusController {
 public:
  bool init() {
#if defined(KUMIKOKIT_TEST_X11)
    int screen_number = 0;
    conn_ = xcb_connect(nullptr, &screen_number);
    if (!conn_ || xcb_connection_has_error(conn_)) return false;
    const xcb_setup_t* setup = xcb_get_setup(conn_);
    xcb_screen_iterator_t it = xcb_setup_roots_iterator(setup);
    if (!it.rem) return false;
    xcb_screen_t* screen = it.data;
    dummy_ = xcb_generate_id(conn_);
    uint32_t values[] = {1, XCB_EVENT_MASK_FOCUS_CHANGE};
    xcb_create_window(conn_, XCB_COPY_FROM_PARENT, dummy_, screen->root, -10,
                      -10, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
                      screen->root_visual,
                      XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK, values);
    xcb_get_window_attributes_cookie_t attributes_cookie =
        xcb_get_window_attributes(conn_, dummy_);
    xcb_get_window_attributes_reply_t* attributes =
        xcb_get_window_attributes_reply(conn_, attributes_cookie, nullptr);
    const bool override_redirect =
        attributes && attributes->override_redirect != 0;
    free(attributes);
    if (!override_redirect) return false;
    xcb_map_window(conn_, dummy_);
    free(xcb_get_input_focus_reply(conn_, xcb_get_input_focus(conn_),
                                   nullptr));
#endif
    return true;
  }

  bool focus(const TestWindowHandle& window) {
#if defined(KUMIKOKIT_TEST_WAYLAND)
    wayland_test_server::focus_window(window.index);
    return true;
#elif defined(KUMIKOKIT_TEST_X11)
    if (window.native == 0) return false;
    return set_focus_stable(static_cast<xcb_window_t>(window.native));
#else
    (void)window;
    return true;
#endif
  }

  bool blur() {
#if defined(KUMIKOKIT_TEST_WAYLAND)
    wayland_test_server::blur();
    return true;
#elif defined(KUMIKOKIT_TEST_X11)
    if (dummy_ == 0) return false;
    return set_focus_stable(dummy_);
#else
    return true;
#endif
  }

  void refocus_same(const TestWindowHandle& window) {
#if defined(KUMIKOKIT_TEST_WAYLAND)
    wayland_test_server::refocus_window(window.index);
#elif defined(KUMIKOKIT_TEST_X11)
    focus(window);
#else
    (void)window;
#endif
  }

  bool grab_keyboard(const TestWindowHandle& window) {
#if defined(KUMIKOKIT_TEST_X11)
    if (window.native == 0) return false;
    xcb_grab_keyboard_cookie_t cookie = xcb_grab_keyboard(
        conn_, 0, static_cast<xcb_window_t>(window.native), XCB_CURRENT_TIME,
        XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
    xcb_grab_keyboard_reply_t* reply =
        xcb_grab_keyboard_reply(conn_, cookie, nullptr);
    const bool ok = reply && reply->status == XCB_GRAB_STATUS_SUCCESS;
    free(reply);
    xcb_flush(conn_);
    return ok;
#else
    (void)window;
    return false;
#endif
  }

  void ungrab_keyboard() {
#if defined(KUMIKOKIT_TEST_X11)
    xcb_ungrab_keyboard(conn_, XCB_CURRENT_TIME);
    xcb_flush(conn_);
#endif
  }

 private:
#if defined(KUMIKOKIT_TEST_X11)
  bool input_focus(xcb_window_t* out) {
    xcb_get_input_focus_cookie_t cookie = xcb_get_input_focus(conn_);
    xcb_get_input_focus_reply_t* reply =
        xcb_get_input_focus_reply(conn_, cookie, nullptr);
    if (!reply) return false;
    *out = reply->focus;
    free(reply);
    return true;
  }

  // Ask for `target` until the X server reports it focused and keeps it so
  // for a settle interval, with a deadline. A window manager may move focus
  // asynchronously after a window is mapped or closed.
  bool set_focus_stable(xcb_window_t target) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(3000);
    auto stable_since = std::chrono::steady_clock::time_point{};
    while (std::chrono::steady_clock::now() < deadline) {
      xcb_window_t focus = 0;
      if (!input_focus(&focus)) return false;
      if (focus == target) {
        const auto now = std::chrono::steady_clock::now();
        if (stable_since == std::chrono::steady_clock::time_point{})
          stable_since = now;
        if (now - stable_since >= std::chrono::milliseconds(150))
          return true;
      } else {
        stable_since = std::chrono::steady_clock::time_point{};
        xcb_set_input_focus(conn_, XCB_INPUT_FOCUS_PARENT, target,
                            XCB_CURRENT_TIME);
        xcb_flush(conn_);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    return false;
  }

  xcb_connection_t* conn_ = nullptr;
  xcb_window_t dummy_ = 0;
#endif
};

FocusController g_focus;

std::string read_string(DBusMessageIter* it) {
  const char* value = "";
  if (dbus_message_iter_get_arg_type(it) == DBUS_TYPE_STRING)
    dbus_message_iter_get_basic(it, &value);
  return value ? value : "";
}

std::string read_variant_string(DBusMessageIter* it) {
  if (dbus_message_iter_get_arg_type(it) != DBUS_TYPE_VARIANT) return {};
  DBusMessageIter var;
  dbus_message_iter_recurse(it, &var);
  if (dbus_message_iter_get_arg_type(&var) != DBUS_TYPE_STRING) return {};
  return read_string(&var);
}

void read_variant_ref(DBusMessageIter* it, CapturedEvent* event) {
  if (dbus_message_iter_get_arg_type(it) != DBUS_TYPE_VARIANT) return;
  DBusMessageIter var;
  dbus_message_iter_recurse(it, &var);
  if (dbus_message_iter_get_arg_type(&var) != DBUS_TYPE_STRUCT) return;
  DBusMessageIter st;
  dbus_message_iter_recurse(&var, &st);
  event->child_bus = read_string(&st);
  if (!dbus_message_iter_next(&st)) return;
  if (dbus_message_iter_get_arg_type(&st) == DBUS_TYPE_OBJECT_PATH) {
    const char* path = nullptr;
    dbus_message_iter_get_basic(&st, &path);
    event->child_path = path ? path : "";
    event->has_child = true;
  }
}

DBusHandlerResult event_filter(DBusConnection*, DBusMessage* msg,
                               void* data) {
  if (dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_SIGNAL)
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  const char* iface = dbus_message_get_interface(msg);
  const bool object_event = iface && std::strcmp(iface, kObjectEvent) == 0;
  const bool window_event = iface && std::strcmp(iface, kWindowEvent) == 0;
  if (!object_event && !window_event)
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  CapturedEvent event;
  event.interface = iface;
  event.path =
      dbus_message_get_path(msg) ? dbus_message_get_path(msg) : "";
  event.member =
      dbus_message_get_member(msg) ? dbus_message_get_member(msg) : "";
  DBusMessageIter it;
  if (!dbus_message_iter_init(msg, &it)) return DBUS_HANDLER_RESULT_HANDLED;
  if (window_event) {
    event.detail = read_string(&it);
    if (dbus_message_iter_next(&it)) dbus_message_iter_get_basic(&it, &event.a);
    if (dbus_message_iter_next(&it)) dbus_message_iter_get_basic(&it, &event.b);
  } else if (event.member == "PropertyChange") {
    event.detail = read_string(&it);
    if (dbus_message_iter_next(&it)) dbus_message_iter_get_basic(&it, &event.a);
    if (dbus_message_iter_next(&it)) dbus_message_iter_get_basic(&it, &event.b);
    if (dbus_message_iter_next(&it) &&
        dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_VARIANT) {
      DBusMessageIter var;
      dbus_message_iter_recurse(&it, &var);
      const int type = dbus_message_iter_get_arg_type(&var);
      if (type == DBUS_TYPE_STRING) {
        event.variant_text = read_string(&var);
        event.has_variant_text = true;
      } else if (type == DBUS_TYPE_UINT32) {
        dbus_message_iter_get_basic(&var, &event.variant_uint);
        event.has_variant_uint = true;
      }
    }
  } else if (event.member == "StateChanged") {
    event.detail = read_string(&it);
    if (dbus_message_iter_next(&it)) dbus_message_iter_get_basic(&it, &event.a);
    if (dbus_message_iter_next(&it)) dbus_message_iter_get_basic(&it, &event.b);
  } else if (event.member == "ChildrenChanged") {
    event.detail = read_string(&it);
    if (dbus_message_iter_next(&it)) dbus_message_iter_get_basic(&it, &event.a);
    if (dbus_message_iter_next(&it)) dbus_message_iter_get_basic(&it, &event.b);
    if (dbus_message_iter_next(&it)) read_variant_ref(&it, &event);
  } else if (event.member == "TextChanged") {
    event.detail = read_string(&it);
    if (dbus_message_iter_next(&it)) dbus_message_iter_get_basic(&it, &event.a);
    if (dbus_message_iter_next(&it)) dbus_message_iter_get_basic(&it, &event.b);
    if (dbus_message_iter_next(&it)) {
      event.text = read_variant_string(&it);
      event.has_text = true;
    }
  } else if (event.member == "TextCaretMoved") {
    event.detail = read_string(&it);
    if (dbus_message_iter_next(&it)) dbus_message_iter_get_basic(&it, &event.a);
    if (dbus_message_iter_next(&it)) dbus_message_iter_get_basic(&it, &event.b);
  } else if (event.member == "SelectionChanged" ||
             event.member == "TextSelectionChanged") {
    event.detail = read_string(&it);
  }
  TestState* state = static_cast<TestState*>(data);
  {
    std::lock_guard<std::mutex> lock(state->log.mu);
    state->log.events.push_back(std::move(event));
  }
  return DBUS_HANDLER_RESULT_HANDLED;
}

void drain(DBusConnection* conn, int ms) {
  const auto end =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (std::chrono::steady_clock::now() < end) {
    dbus_connection_read_write(conn, 20);
    while (dbus_connection_dispatch(conn) == DBUS_DISPATCH_DATA_REMAINS) {
    }
  }
}

bool wait_for(DBusConnection* conn, EventLog& log, int timeout_ms,
              const std::function<bool(const CapturedEvent&)>& match,
              CapturedEvent* out = nullptr) {
  const auto end =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < end) {
    {
      std::lock_guard<std::mutex> lock(log.mu);
      for (const CapturedEvent& event : log.events) {
        if (match(event)) {
          if (out) *out = event;
          return true;
        }
      }
    }
    dbus_connection_read_write(conn, 20);
    while (dbus_connection_dispatch(conn) == DBUS_DISPATCH_DATA_REMAINS) {
    }
  }
  return false;
}

bool wait_for_log(
    DBusConnection* conn, EventLog& log, int timeout_ms,
    const std::function<bool(const std::vector<CapturedEvent>&)>& match) {
  const auto end =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < end) {
    {
      std::lock_guard<std::mutex> lock(log.mu);
      if (match(log.events)) return true;
    }
    dbus_connection_read_write(conn, 20);
    while (dbus_connection_dispatch(conn) == DBUS_DISPATCH_DATA_REMAINS) {
    }
  }
  std::lock_guard<std::mutex> lock(log.mu);
  return match(log.events);
}

DBusMessage* call_method(DBusConnection* conn, const char* bus,
                         const char* path, const char* iface,
                         const char* member, bool with_args,
                         const std::function<void(DBusMessageIter*)>& append,
                         int timeout_ms = 3000,
                         std::string* error_name = nullptr) {
  DBusMessage* call = dbus_message_new_method_call(bus, path, iface, member);
  if (!call) return nullptr;
  if (with_args && append) {
    DBusMessageIter it;
    dbus_message_iter_init_append(call, &it);
    append(&it);
  }
  DBusError error;
  dbus_error_init(&error);
  DBusMessage* reply = dbus_connection_send_with_reply_and_block(
      conn, call, timeout_ms, &error);
  if (!reply) {
    if (error_name) *error_name = error.name ? error.name : "";
    dbus_error_free(&error);
  }
  dbus_message_unref(call);
  return reply;
}

std::string get_property_string(DBusConnection* conn, const std::string& bus,
                                const std::string& path, const char* iface,
                                const char* prop) {
  DBusMessage* reply = call_method(
      conn, bus.c_str(), path.c_str(), kProperties, "Get", true,
      [iface, prop](DBusMessageIter* it) {
        dbus_message_iter_append_basic(it, DBUS_TYPE_STRING, &iface);
        dbus_message_iter_append_basic(it, DBUS_TYPE_STRING, &prop);
      });
  if (!reply) return {};
  DBusMessageIter it;
  std::string value;
  if (dbus_message_iter_init(reply, &it)) value = read_variant_string(&it);
  dbus_message_unref(reply);
  return value;
}

std::string get_name(DBusConnection* conn, const std::string& bus,
                     const std::string& path) {
  return get_property_string(conn, bus, path, kAccessible, "Name");
}

std::string get_description(DBusConnection* conn, const std::string& bus,
                            const std::string& path) {
  return get_property_string(conn, bus, path, kAccessible, "Description");
}

bool get_property_int32(DBusConnection* conn, const std::string& bus,
                        const std::string& path, const char* iface,
                        const char* prop, int32_t* out) {
  DBusMessage* reply = call_method(
      conn, bus.c_str(), path.c_str(), kProperties, "Get", true,
      [iface, prop](DBusMessageIter* it) {
        dbus_message_iter_append_basic(it, DBUS_TYPE_STRING, &iface);
        dbus_message_iter_append_basic(it, DBUS_TYPE_STRING, &prop);
      });
  if (!reply) return false;
  bool ok = false;
  DBusMessageIter it;
  if (dbus_message_iter_init(reply, &it) &&
      dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_VARIANT) {
    DBusMessageIter var;
    dbus_message_iter_recurse(&it, &var);
    if (dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_INT32) {
      dbus_message_iter_get_basic(&var, out);
      ok = true;
    }
  }
  dbus_message_unref(reply);
  return ok;
}

std::string get_role_name(DBusConnection* conn, const std::string& bus,
                          const std::string& path) {
  DBusMessage* reply =
      call_method(conn, bus.c_str(), path.c_str(), kAccessible, "GetRoleName",
                  false, nullptr);
  if (!reply) return {};
  DBusMessageIter it;
  std::string name;
  if (dbus_message_iter_init(reply, &it)) name = read_string(&it);
  dbus_message_unref(reply);
  return name;
}

std::string get_text_slice(DBusConnection* conn, const std::string& bus,
                           const std::string& path, int32_t start,
                           int32_t end) {
  DBusMessage* reply = call_method(
      conn, bus.c_str(), path.c_str(), "org.a11y.atspi.Text", "GetText", true,
      [start, end](DBusMessageIter* it) {
        dbus_message_iter_append_basic(it, DBUS_TYPE_INT32, &start);
        dbus_message_iter_append_basic(it, DBUS_TYPE_INT32, &end);
      });
  if (!reply) return "error";
  DBusMessageIter it;
  std::string text;
  if (dbus_message_iter_init(reply, &it)) text = read_string(&it);
  dbus_message_unref(reply);
  return text;
}

bool cache_entry_role(DBusConnection* conn, const std::string& bus,
                      const std::string& target_path, uint32_t* out_role) {
  DBusMessage* reply = call_method(
      conn, bus.c_str(), "/org/a11y/atspi/cache", "org.a11y.atspi.Cache",
      "GetItems", false, nullptr);
  if (!reply) return false;
  bool found = false;
  DBusMessageIter it;
  if (dbus_message_iter_init(reply, &it) &&
      dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
    DBusMessageIter arr;
    dbus_message_iter_recurse(&it, &arr);
    while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRUCT) {
      DBusMessageIter item;
      dbus_message_iter_recurse(&arr, &item);
      std::string path;
      if (dbus_message_iter_get_arg_type(&item) == DBUS_TYPE_STRUCT) {
        DBusMessageIter ref;
        dbus_message_iter_recurse(&item, &ref);
        read_string(&ref);
        if (dbus_message_iter_next(&ref) &&
            dbus_message_iter_get_arg_type(&ref) == DBUS_TYPE_OBJECT_PATH) {
          const char* p = nullptr;
          dbus_message_iter_get_basic(&ref, &p);
          path = p ? p : "";
        }
      }
      for (int i = 0; i < 7; ++i) dbus_message_iter_next(&item);
      if (path == target_path &&
          dbus_message_iter_get_arg_type(&item) == DBUS_TYPE_UINT32) {
        dbus_message_iter_get_basic(&item, out_role);
        found = true;
        break;
      }
      if (!dbus_message_iter_next(&arr)) break;
    }
  }
  dbus_message_unref(reply);
  return found;
}

uint32_t get_role(DBusConnection* conn, const std::string& bus,
                  const std::string& path) {
  DBusMessage* reply =
      call_method(conn, bus.c_str(), path.c_str(), kAccessible, "GetRole",
                  false, nullptr);
  if (!reply) return 0;
  DBusMessageIter it;
  uint32_t role = 0;
  if (dbus_message_iter_init(reply, &it) &&
      dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_UINT32)
    dbus_message_iter_get_basic(&it, &role);
  dbus_message_unref(reply);
  return role;
}

struct Ref {
  std::string bus;
  std::string path;
};

std::vector<Ref> get_children(DBusConnection* conn, const std::string& bus,
                              const std::string& path) {
  std::vector<Ref> out;
  DBusMessage* reply =
      call_method(conn, bus.c_str(), path.c_str(), kAccessible, "GetChildren",
                  false, nullptr);
  if (!reply) return out;
  DBusMessageIter it;
  if (dbus_message_iter_init(reply, &it) &&
      dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
    DBusMessageIter arr;
    dbus_message_iter_recurse(&it, &arr);
    while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRUCT) {
      DBusMessageIter st;
      dbus_message_iter_recurse(&arr, &st);
      Ref ref;
      ref.bus = read_string(&st);
      if (dbus_message_iter_next(&st) &&
          dbus_message_iter_get_arg_type(&st) == DBUS_TYPE_OBJECT_PATH) {
        const char* p = nullptr;
        dbus_message_iter_get_basic(&st, &p);
        ref.path = p ? p : "";
      }
      if (!ref.bus.empty() && !ref.path.empty())
        out.push_back(std::move(ref));
      if (!dbus_message_iter_next(&arr)) break;
    }
  }
  dbus_message_unref(reply);
  return out;
}

struct NodeInfo {
  std::string bus;
  std::string path;
  uint32_t role = 0;
  uint32_t parent_role = 0;
  std::string name;
};

void walk_tree(DBusConnection* conn, const std::string& bus,
               const std::string& path, int depth, uint32_t parent_role,
               std::vector<NodeInfo>& out) {
  if (depth > 12) return;
  NodeInfo node;
  node.bus = bus;
  node.path = path;
  node.role = get_role(conn, bus, path);
  node.parent_role = parent_role;
  node.name = get_name(conn, bus, path);
  out.push_back(node);
  for (const Ref& child : get_children(conn, bus, path))
    walk_tree(conn, child.bus, child.path, depth + 1, node.role, out);
}

const NodeInfo* find_node(const std::vector<NodeInfo>& nodes, uint32_t role,
                          const std::string& name = {}) {
  for (const NodeInfo& node : nodes) {
    if (node.role != role) continue;
    if (!name.empty() && node.name != name) continue;
    return &node;
  }
  return nullptr;
}

std::vector<const NodeInfo*> find_nodes(const std::vector<NodeInfo>& nodes,
                                        uint32_t role) {
  std::vector<const NodeInfo*> out;
  for (const NodeInfo& node : nodes)
    if (node.role == role) out.push_back(&node);
  return out;
}

std::string get_bus_address() {
  if (const char* env = std::getenv("AT_SPI_BUS_ADDRESS"))
    if (*env) return env;
  const char* session_env = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!session_env || !*session_env) return {};
  DBusError error;
  dbus_error_init(&error);
  DBusConnection* session =
      dbus_bus_get_private(DBUS_BUS_SESSION, &error);
  if (!session) {
    dbus_error_free(&error);
    return {};
  }
  dbus_connection_set_exit_on_disconnect(session, FALSE);
  std::string address;
  for (int attempt = 0; attempt < 30 && address.empty(); ++attempt) {
    DBusMessage* reply = call_method(
        session, "org.a11y.Bus", "/org/a11y/bus", "org.a11y.Bus",
        "GetAddress", false, nullptr, 500);
    if (reply) {
      DBusMessageIter it;
      if (dbus_message_iter_init(reply, &it) &&
          dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING)
        address = read_string(&it);
      dbus_message_unref(reply);
    }
    if (address.empty())
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  dbus_connection_close(session);
  dbus_connection_unref(session);
  return address;
}

void register_event(DBusConnection* conn, const char* event) {
  DBusMessage* reply = call_method(
      conn, "org.a11y.atspi.Registry", "/org/a11y/atspi/registry",
      "org.a11y.atspi.Registry", "RegisterEvent", true,
      [event](DBusMessageIter* it) {
        dbus_message_iter_append_basic(it, DBUS_TYPE_STRING, &event);
      });
  if (reply) dbus_message_unref(reply);
}

template <typename Fn>
bool on_ui(Fn&& fn) {
  auto done = std::make_shared<std::promise<void>>();
  auto future = done->get_future();
  auto call = std::make_shared<std::decay_t<Fn>>(std::forward<Fn>(fn));
  kumiko::post_to_ui([call, done] {
    (*call)();
    done->set_value();
  });
  if (future.wait_for(std::chrono::seconds(15)) == std::future_status::ready)
    return true;
  std::printf("FAIL: UI callback timed out\n");
  return false;
}

bool read_reply_bool(DBusMessage* reply) {
  bool value = false;
  if (!reply) return false;
  DBusMessageIter it;
  if (dbus_message_iter_init(reply, &it) &&
      dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_BOOLEAN) {
    dbus_bool_t raw = FALSE;
    dbus_message_iter_get_basic(&it, &raw);
    value = raw != FALSE;
  }
  dbus_message_unref(reply);
  return value;
}

int32_t read_reply_int32(DBusMessage* reply) {
  int32_t value = 0;
  if (!reply) return value;
  DBusMessageIter it;
  if (dbus_message_iter_init(reply, &it) &&
      dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_INT32)
    dbus_message_iter_get_basic(&it, &value);
  dbus_message_unref(reply);
  return value;
}

bool get_state(DBusConnection* conn, const std::string& bus,
               const std::string& path, uint32_t* lo, uint32_t* hi) {
  DBusMessage* reply =
      call_method(conn, bus.c_str(), path.c_str(), kAccessible, "GetState",
                  false, nullptr);
  if (!reply) return false;
  bool have_lo = false;
  bool have_hi = false;
  DBusMessageIter it;
  if (dbus_message_iter_init(reply, &it) &&
      dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
    DBusMessageIter arr;
    dbus_message_iter_recurse(&it, &arr);
    while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_UINT32) {
      uint32_t value = 0;
      dbus_message_iter_get_basic(&arr, &value);
      if (!have_lo) {
        *lo = value;
        have_lo = true;
      } else if (!have_hi) {
        *hi = value;
        have_hi = true;
        break;
      }
      if (!dbus_message_iter_next(&arr)) break;
    }
  }
  dbus_message_unref(reply);
  return have_lo && have_hi;
}

bool path_has_state(DBusConnection* conn, const std::string& bus,
                    const std::string& path, uint32_t state, bool* ok = nullptr) {
  uint32_t lo = 0;
  uint32_t hi = 0;
  const bool have = get_state(conn, bus, path, &lo, &hi);
  if (ok) *ok = have;
  if (!have) return false;
  return state < 32 ? (lo & (1u << state)) != 0
                    : (hi & (1u << (state - 32))) != 0;
}

bool wait_for_state(DBusConnection* conn, const std::string& bus,
                    const std::string& path, uint32_t state, bool expected,
                    int timeout_ms) {
  const auto end =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (true) {
    bool ok = false;
    const bool value = path_has_state(conn, bus, path, state, &ok);
    if (ok && value == expected) return true;
    if (std::chrono::steady_clock::now() >= end) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
}

bool selection_call_bool(DBusConnection* conn, const std::string& bus,
                         const std::string& path, const char* method,
                         bool with_arg = false, int32_t arg = 0) {
  DBusMessage* reply = call_method(
      conn, bus.c_str(), path.c_str(), "org.a11y.atspi.Selection", method,
      with_arg, [arg](DBusMessageIter* it) {
        dbus_message_iter_append_basic(it, DBUS_TYPE_INT32, &arg);
      });
  return read_reply_bool(reply);
}

int32_t selection_call_int(DBusConnection* conn, const std::string& bus,
                           const std::string& path, const char* method,
                           bool with_arg = false, int32_t arg = 0) {
  DBusMessage* reply = call_method(
      conn, bus.c_str(), path.c_str(), "org.a11y.atspi.Selection", method,
      with_arg, [arg](DBusMessageIter* it) {
        dbus_message_iter_append_basic(it, DBUS_TYPE_INT32, &arg);
      });
  return read_reply_int32(reply);
}

void append_empty_int_array(DBusMessageIter* it) {
  DBusMessageIter arr;
  dbus_message_iter_open_container(it, DBUS_TYPE_ARRAY, "i", &arr);
  dbus_message_iter_close_container(it, &arr);
}

void append_role_bitset(DBusMessageIter* it,
                        const std::vector<int32_t>& roles) {
  int32_t words[5] = {0, 0, 0, 0, 0};
  for (int32_t role : roles) {
    if (role >= 0 && role < 160)
      words[role / 32] |= static_cast<int32_t>(1u << (role % 32));
  }
  DBusMessageIter arr;
  dbus_message_iter_open_container(it, DBUS_TYPE_ARRAY, "i", &arr);
  for (int32_t word : words)
    dbus_message_iter_append_basic(&arr, DBUS_TYPE_INT32, &word);
  dbus_message_iter_close_container(it, &arr);
}

void append_empty_string_array(DBusMessageIter* it) {
  DBusMessageIter arr;
  dbus_message_iter_open_container(it, DBUS_TYPE_ARRAY, "s", &arr);
  dbus_message_iter_close_container(it, &arr);
}

void append_empty_string_dict(DBusMessageIter* it) {
  DBusMessageIter arr;
  dbus_message_iter_open_container(it, DBUS_TYPE_ARRAY, "{ss}", &arr);
  dbus_message_iter_close_container(it, &arr);
}

void append_rule(DBusMessageIter* it, int32_t state_match,
                 const std::vector<int32_t>& roles, int32_t role_match,
                 int32_t attr_match, int32_t iface_match) {
  DBusMessageIter st;
  dbus_message_iter_open_container(it, DBUS_TYPE_STRUCT, nullptr, &st);
  append_empty_int_array(&st);
  dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &state_match);
  append_empty_string_dict(&st);
  dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &attr_match);
  append_role_bitset(&st, roles);
  dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &role_match);
  append_empty_string_array(&st);
  dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &iface_match);
  dbus_bool_t invert = FALSE;
  dbus_message_iter_append_basic(&st, DBUS_TYPE_BOOLEAN, &invert);
  dbus_message_iter_close_container(it, &st);
  uint32_t sort = 0;
  dbus_message_iter_append_basic(it, DBUS_TYPE_UINT32, &sort);
  int32_t count = 0;
  dbus_message_iter_append_basic(it, DBUS_TYPE_INT32, &count);
  dbus_bool_t traverse = TRUE;
  dbus_message_iter_append_basic(it, DBUS_TYPE_BOOLEAN, &traverse);
}

int collection_match_count(DBusConnection* conn, const std::string& bus,
                           const std::string& path, int32_t state_match,
                           const std::vector<int32_t>& roles,
                           int32_t role_match, int32_t attr_match,
                           int32_t iface_match) {
  DBusMessage* reply = call_method(
      conn, bus.c_str(), path.c_str(), "org.a11y.atspi.Collection",
      "GetMatches", true,
      [&](DBusMessageIter* it) {
        append_rule(it, state_match, roles, role_match, attr_match,
                    iface_match);
      });
  int count = 0;
  if (!reply) return -1;
  DBusMessageIter it;
  if (dbus_message_iter_init(reply, &it) &&
      dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
    DBusMessageIter arr;
    dbus_message_iter_recurse(&it, &arr);
    while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRUCT) {
      ++count;
      if (!dbus_message_iter_next(&arr)) break;
    }
  }
  dbus_message_unref(reply);
  return count;
}

bool has_event(EventLog& log, const std::string& path,
               const std::string& member, const std::string& detail = {}) {
  for (const CapturedEvent& event : log.snapshot()) {
    if (!path.empty() && event.path != path) continue;
    if (event.member != member) continue;
    if (!detail.empty() && event.detail != detail) continue;
    return true;
  }
  return false;
}

struct Ui {
  std::unique_ptr<kumiko::Widget> widget;
  kumiko::TextField* field = nullptr;
  kumiko::Tabs* tabs = nullptr;
  kumiko::TabStrip* strip = nullptr;
  TestGroup* group = nullptr;
  TestItem* item = nullptr;
  ListRowModel simple_model;
  OwnRowModel own_model;
  kumiko::ListView* simple_list = nullptr;
  kumiko::ListView* own_list = nullptr;
  TestWindowHandle main_window;
  std::unique_ptr<kumiko::Widget> second;
  kumiko::TextField* second_field = nullptr;
  kumiko::TextField* second_other = nullptr;
  TestWindowHandle second_window;
  kumiko::TextField* password_field = nullptr;
  kumiko::TextField* name_field = nullptr;
  kumiko::TextArea* notes_area = nullptr;
  kumiko::DialogLayer* confirm_dialog = nullptr;
};

bool build_ui(Ui* ui) {
  kumiko::WindowDesc desc;
  desc.title = kTitle;
  desc.width = 620;
  desc.height = 420;
  ui->widget = kumiko::Widget::create(desc);
  if (!ui->widget) return false;
  auto* box =
      ui->widget->set_contents(std::make_unique<kumiko::View>());
  ui->field = box->add_child(std::make_unique<kumiko::TextField>());
  ui->field->set_placeholder("Name");
  ui->field->set_bounds({10, 10, 160, 28});
  ui->tabs = box->add_child(std::make_unique<kumiko::Tabs>());
  ui->tabs->set_bounds({10, 46, 200, 90});
  ui->tabs->add_tab("One", std::make_unique<kumiko::View>());
  ui->tabs->add_tab("Two", std::make_unique<kumiko::View>());
  ui->group = box->add_child(std::make_unique<TestGroup>());
  ui->group->set_bounds({220, 10, 150, 90});
  ui->item = box->add_child(std::make_unique<TestItem>());
  ui->item->set_bounds({220, 110, 150, 28});

  auto* simple_scroll = box->add_child(std::make_unique<kumiko::ScrollView>());
  simple_scroll->set_bounds({10, 150, 180, 160});
  ui->simple_list = static_cast<kumiko::ListView*>(
      simple_scroll->set_contents(std::make_unique<kumiko::ListView>()));
  ui->simple_model.names = {"row0", "row1", "row2", "row3"};
  ui->simple_list->set_model(&ui->simple_model);
  ui->simple_list->set_row_factory(
      [] { return std::make_unique<kumiko::SimpleListRow>(); });
  simple_scroll->layout();

  auto* own_scroll = box->add_child(std::make_unique<kumiko::ScrollView>());
  own_scroll->set_bounds({210, 150, 180, 160});
  ui->own_list = static_cast<kumiko::ListView*>(
      own_scroll->set_contents(std::make_unique<kumiko::ListView>()));
  ui->own_list->set_model(&ui->own_model);
  ui->own_list->set_row_factory([] { return std::make_unique<OwnRow>(); });
  own_scroll->layout();

  ui->strip = box->add_child(std::make_unique<kumiko::TabStrip>());
  ui->strip->set_bounds({10, 320, 260, 34});
  ui->strip->set_accessible_name("Document tabs");
  ui->strip->set_items({"Doc One", "Doc Two"});

  ui->password_field = box->add_child(std::make_unique<kumiko::TextField>());
  ui->password_field->set_placeholder("Password placeholder");
  ui->password_field->set_accessible_name("Password");
  ui->password_field->set_text("Hidden-密碼-42");
  ui->password_field->set_bounds({10, 360, 200, 28});
  ui->name_field = box->add_child(std::make_unique<kumiko::TextField>());
  ui->name_field->set_accessible_name("Account name");
  ui->name_field->set_bounds({220, 360, 200, 28});
  ui->notes_area = box->add_child(std::make_unique<kumiko::TextArea>());
  ui->notes_area->set_placeholder("Notes placeholder");
  ui->notes_area->set_bounds({10, 400, 260, 60});

  ui->widget->show();
  ui->main_window.native = ui->widget->window()->native_handle();
  ui->main_window.index = 0;
  return true;
}

bool create_second_window(Ui* ui) {
  kumiko::WindowDesc desc;
  desc.title = kSecondTitle;
  desc.width = 360;
  desc.height = 160;
  ui->second = kumiko::Widget::create(desc);
  if (!ui->second) return false;
  auto* box = ui->second->set_contents(std::make_unique<kumiko::View>());
  ui->second_field = box->add_child(std::make_unique<kumiko::TextField>());
  ui->second_field->set_placeholder("Second field");
  ui->second_field->set_bounds({10, 10, 200, 28});
  ui->second_other = box->add_child(std::make_unique<kumiko::TextField>());
  ui->second_other->set_placeholder("Second other");
  ui->second_other->set_bounds({10, 50, 200, 28});
  ui->second->show();
  ui->second_window.native = ui->second->window()->native_handle();
  ui->second_window.index = 1;
  return true;
}

int run_client(TestState* state, Ui& ui) {
  const std::string address = get_bus_address();
  if (address.empty()) {
    std::printf("no accessibility bus, skipped\n");
    return kSkipped;
  }
  DBusError error;
  dbus_error_init(&error);
  DBusConnection* conn =
      dbus_connection_open_private(address.c_str(), &error);
  if (!conn) {
    dbus_error_free(&error);
    std::printf("no accessibility bus, skipped\n");
    return kSkipped;
  }
  dbus_connection_set_exit_on_disconnect(conn, FALSE);
  if (!dbus_bus_register(conn, &error)) {
    dbus_error_free(&error);
    dbus_connection_close(conn);
    dbus_connection_unref(conn);
    std::printf("no accessibility bus, skipped\n");
    return kSkipped;
  }
  dbus_connection_add_filter(conn, &event_filter, state, nullptr);
  for (const char* match :
       {"type='signal',interface='org.a11y.atspi.Event.Object'",
        "type='signal',interface='org.a11y.atspi.Event.Window'"}) {
    dbus_bus_add_match(conn, match, &error);
    dbus_error_free(&error);
  }

  // Find our application through the registry's desktop object.
  std::vector<NodeInfo> nodes;
  const NodeInfo* field = nullptr;
  const NodeInfo* tabs = nullptr;
  const NodeInfo* group = nullptr;
  const NodeInfo* item = nullptr;
  std::vector<const NodeInfo*> lists;
  std::string app_bus;
  std::string app_path;
  for (int attempt = 0; attempt < 50 && !field; ++attempt) {
    auto apps = get_children(conn, "org.a11y.atspi.Registry",
                             "/org/a11y/atspi/accessible/root");
    for (const Ref& app : apps) {
      nodes.clear();
      walk_tree(conn, app.bus, app.path, 0, 0, nodes);
      field = find_node(nodes, kRoleEntry);
      tabs = find_node(nodes, kRolePageTabList);
      group = find_node(nodes, kRoleGroup);
      item = nullptr;
      for (const NodeInfo& node : nodes) {
        if (node.role == kRoleListItem && node.parent_role != kRoleList) {
          item = &node;
          break;
        }
      }
      lists = find_nodes(nodes, kRoleList);
      if (field && tabs && group && item && lists.size() >= 2) {
        app_bus = app.bus;
        app_path = app.path;
        break;
      }
      field = nullptr;
    }
    if (!field)
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  if (!field || !tabs || !group || !item || lists.size() < 2) {
    std::printf("FAIL: application did not appear on the accessibility bus "
                "(nodes=%zu)\n",
                nodes.size());
    for (const NodeInfo& node : nodes)
      std::printf("  node role=%u parent=%u name='%s' path=%s\n", node.role,
                  node.parent_role, node.name.c_str(), node.path.c_str());
    dbus_connection_close(conn);
    dbus_connection_unref(conn);
    return 1;
  }
  const NodeInfo* main_frame = find_node(nodes, kRoleFrame, kTitle);
  const NodeInfo* strip = find_node(nodes, kRolePageTabList, "Document tabs");
  const std::string field_path = field->path;
  const std::string tabs_path = tabs->path;
  const std::string group_path = group->path;
  const std::string item_path = item->path;
  const std::string simple_list_path = lists[0]->path;
  const std::string own_list_path = lists[1]->path;
  const std::string main_path = main_frame ? main_frame->path : "";
  const std::string strip_path = strip ? strip->path : "";
  const NodeInfo* password_node = find_node(nodes, kRoleEntry, "Password");
  const NodeInfo* name_node = find_node(nodes, kRoleEntry, "Account name");
  const NodeInfo* notes_node =
      find_node(nodes, kRoleEntry, "Notes placeholder");
  const std::string password_path = password_node ? password_node->path : "";
  const std::string name_path = name_node ? name_node->path : "";
  const std::string notes_path = notes_node ? notes_node->path : "";
  int failures = 0;
  if (password_path.empty() || name_path.empty() || notes_path.empty()) {
    std::printf("FAIL: named or password fields not found in application "
                "tree\n");
    ++failures;
  }
  if (main_path.empty()) {
    std::printf("FAIL: main frame not found in application tree\n");
    for (const NodeInfo& node : nodes)
      std::printf("  node role=%u parent=%u name='%s' path=%s\n", node.role,
                  node.parent_role, node.name.c_str(), node.path.c_str());
    ++failures;
  }
  if (strip_path.empty()) {
    std::printf("FAIL: document tab strip not found in application tree\n");
    ++failures;
  }

  // Without any registered listener no object events are emitted.
  drain(conn, 150);
  state->log.clear();
  if (!on_ui([&] { ui.field->set_text("Pre"); })) {
    std::printf("FAIL: UI did not run text mutation\n");
    dbus_connection_close(conn);
    dbus_connection_unref(conn);
    return 1;
  }
  drain(conn, 400);
  if (!state->log.snapshot().empty()) {
    const auto events = state->log.snapshot();
    std::printf("FAIL: %zu event(s) sent with no listener (first %s %s)\n",
                events.size(), events[0].member.c_str(),
                events[0].detail.c_str());
    dbus_connection_close(conn);
    dbus_connection_unref(conn);
    return 1;
  }

  // Window focus updates the active state even with no listener, and sends
  // no window events.
  if (!main_path.empty()) {
    state->log.clear();
    g_focus.focus(ui.main_window);
    drain(conn, 300);
    if (!wait_for_state(conn, app_bus, main_path, kStateActive, true,
                        kFocusWaitMs)) {
      std::printf("FAIL: focused window did not report active state\n");
      ++failures;
    }
    if (path_has_state(conn, app_bus, app_path, kStateActive)) {
      std::printf("FAIL: application root reported active state\n");
      ++failures;
    }
    if (!state->log.snapshot().empty()) {
      std::printf("FAIL: window focus sent events with no listener\n");
      ++failures;
    }
    g_focus.blur();
    drain(conn, 300);
    if (!wait_for_state(conn, app_bus, main_path, kStateActive, false,
                        kFocusWaitMs)) {
      std::printf("FAIL: blurred window kept active state\n");
      ++failures;
    }
    if (!state->log.snapshot().empty()) {
      std::printf("FAIL: window blur sent events with no listener\n");
      ++failures;
    }
  }

  // Register the events a screen reader listens to.
  for (const char* event :
       {"object:property-change", "object:state-changed",
        "object:selection-changed", "object:children-changed",
        "object:text-changed", "object:text-caret-moved",
        "window:activate", "window:deactivate"}) {
    register_event(conn, event);
    drain(conn, 60);
  }
  drain(conn, 150);
  if (!on_ui([&] { ui.field->set_text(""); })) {
    std::printf("FAIL: UI did not run text reset\n");
    dbus_connection_close(conn);
    dbus_connection_unref(conn);
    return 1;
  }
  drain(conn, 350);
  state->log.clear();

  // Text insert, delivered without stalling the UI thread on the bus.
  const auto insert_start = std::chrono::steady_clock::now();
  if (!on_ui([&] { ui.field->set_text("Hello"); })) ++failures;
  CapturedEvent event;
  if (!wait_for(conn, state->log, 10000,
                [&](const CapturedEvent& e) {
                  return e.path == field_path && e.member == "TextChanged" &&
                         e.detail == "insert";
                },
                &event)) {
    std::printf("FAIL: set_text sent no text-changed:insert\n");
    ++failures;
  } else if (!event.has_text || event.text != "Hello" || event.a != 0 ||
             event.b != 5) {
    std::printf("FAIL: text-changed:insert had start=%d length=%d text='%s'\n",
                event.a, event.b, event.text.c_str());
    ++failures;
  }
  const auto insert_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - insert_start)
          .count();
  if (insert_ms > 3000) {
    std::printf("FAIL: UI event round trip took %lldms\n",
                static_cast<long long>(insert_ms));
    ++failures;
  }
  state->log.clear();

  // Caret move.
  if (!on_ui([&] { ui.field->set_caret(2, false); })) ++failures;
  if (!wait_for(conn, state->log, 10000,
                [&](const CapturedEvent& e) {
                  return e.path == field_path &&
                         e.member == "TextCaretMoved" && e.a == 2;
                },
                &event)) {
    std::printf("FAIL: caret move sent no text-caret-moved position 2\n");
    ++failures;
  }
  drain(conn, 120);
  for (const CapturedEvent& e : state->log.snapshot()) {
    if (e.path == field_path && e.member == "PropertyChange" &&
        e.detail == "accessible-value") {
      std::printf("FAIL: caret move sent a value change\n");
      ++failures;
      break;
    }
  }
  state->log.clear();

  // Text delete.
  if (!on_ui([&] { ui.field->set_text(""); })) ++failures;
  if (!wait_for(conn, state->log, 10000,
                [&](const CapturedEvent& e) {
                  return e.path == field_path && e.member == "TextChanged" &&
                         e.detail == "delete";
                },
                &event)) {
    std::printf("FAIL: set_text clear sent no text-changed:delete\n");
    ++failures;
  } else if (!event.has_text || event.text != "Hello" || event.a != 0 ||
             event.b != 5) {
    std::printf("FAIL: text-changed:delete had start=%d length=%d text='%s'\n",
                event.a, event.b, event.text.c_str());
    ++failures;
  }
  state->log.clear();

  // Container selection changes are selection-changed, not state-changed.
  if (!on_ui([&] { ui.tabs->set_selected(1); })) ++failures;
  if (!wait_for(conn, state->log, 10000,
                [&](const CapturedEvent& e) {
                  return e.path == tabs_path &&
                         e.member == "SelectionChanged";
                })) {
    std::printf("FAIL: tab selection sent no selection-changed\n");
    ++failures;
  }
  if (has_event(state->log, tabs_path, "StateChanged", "selected")) {
    std::printf("FAIL: tab selection sent state-changed:selected on list\n");
    ++failures;
  }
  state->log.clear();

  // A row's own selected state stays a state-changed:selected on the row.
  if (!on_ui([&] { ui.item->set_selected(true); })) ++failures;
  if (!wait_for(conn, state->log, 10000,
                [&](const CapturedEvent& e) {
                  return e.path == item_path && e.member == "StateChanged" &&
                         e.detail == "selected" && e.a == 1;
                })) {
    std::printf("FAIL: row selection sent no state-changed:selected\n");
    ++failures;
  }
  state->log.clear();

  // Structure changes carry add/remove and the child reference and index.
  if (!on_ui([&] {
        auto* label = ui.group->add_child(
            std::make_unique<kumiko::Label>("Added"));
        label->set_bounds({0, 0, 60, 20});
        state->added_label_id.store(label->a11y_id());
      })) {
    ++failures;
  }
  const std::string added_path =
      "/org/a11y/atspi/accessible/n" +
      std::to_string(state->added_label_id.load());
  if (!wait_for(conn, state->log, 10000,
                [&](const CapturedEvent& e) {
                  return e.path == group_path &&
                         e.member == "ChildrenChanged" &&
                         e.detail == "add" && e.a == 0 &&
                         e.has_child && e.child_path == added_path;
                },
                &event)) {
    std::printf("FAIL: adding a child sent no children-changed:add\n");
    ++failures;
  }
  state->log.clear();
  if (!on_ui([&] {
        if (ui.group->children().empty()) return;
        auto removed =
            ui.group->remove_child(ui.group->children().front().get());
        removed.reset();
      })) {
    ++failures;
  }
  if (!wait_for(conn, state->log, 10000,
                [&](const CapturedEvent& e) {
                  return e.path == group_path &&
                         e.member == "ChildrenChanged" &&
                         e.detail == "remove" && e.a == 0 &&
                         e.has_child && e.child_path == added_path;
                },
                &event)) {
    std::printf("FAIL: removing a child sent no children-changed:remove\n");
    ++failures;
  }
  state->log.clear();

  auto wait_until = [&](const std::function<bool()>& predicate,
                        int timeout_ms) {
    const auto end = std::chrono::steady_clock::now() +
                     std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < end) {
      if (predicate()) return true;
      dbus_connection_read_write(conn, 20);
      while (dbus_connection_dispatch(conn) == DBUS_DISPATCH_DATA_REMAINS) {
      }
    }
    return predicate();
  };

  // Selection.SelectChild must reach the row's own Select action, so the
  // app's on_select callback runs for a SimpleListRow list.
  const int calls_before = ui.simple_model.select_calls.load();
  if (!selection_call_bool(conn, app_bus, simple_list_path, "SelectChild",
                           true, 2)) {
    std::printf("FAIL: SelectChild(2) returned false\n");
    ++failures;
  }
  if (!wait_until(
          [&] {
            return ui.simple_model.select_calls.load() > calls_before;
          },
          10000)) {
    std::printf("FAIL: SelectChild did not invoke the row's Select action "
                "(before=%d now=%d selected=%d)\n",
                calls_before, ui.simple_model.select_calls.load(),
                ui.simple_list->selected_row()
                    ? static_cast<int>(*ui.simple_list->selected_row())
                    : -1);
    ++failures;
  }
  if (!wait_until(
          [&] {
            return selection_call_int(conn, app_bus, simple_list_path,
                                      "GetNSelectedChildren") == 1 &&
                   selection_call_bool(conn, app_bus, simple_list_path,
                                       "IsChildSelected", true, 2);
          },
          10000)) {
    std::printf("FAIL: selected row not reported by Selection\n");
    ++failures;
  }

  // ClearSelection and DeselectChild perform the work.
  if (!selection_call_bool(conn, app_bus, simple_list_path,
                           "ClearSelection")) {
    std::printf("FAIL: ClearSelection returned false\n");
    ++failures;
  }
  if (!wait_until(
          [&] {
            return selection_call_int(conn, app_bus, simple_list_path,
                                      "GetNSelectedChildren") == 0;
          },
          10000)) {
    std::printf("FAIL: ClearSelection did not clear the selection\n");
    ++failures;
  }
  if (!selection_call_bool(conn, app_bus, simple_list_path, "SelectChild",
                           true, 1)) {
    std::printf("FAIL: SelectChild(1) returned false\n");
    ++failures;
  }
  wait_until(
      [&] {
        return selection_call_int(conn, app_bus, simple_list_path,
                                  "GetNSelectedChildren") == 1;
      },
      10000);
  if (!selection_call_bool(conn, app_bus, simple_list_path, "DeselectChild",
                           true, 1)) {
    std::printf("FAIL: DeselectChild returned false\n");
    ++failures;
  }
  if (!wait_until(
          [&] {
            return selection_call_int(conn, app_bus, simple_list_path,
                                      "GetNSelectedChildren") == 0;
          },
          10000)) {
    std::printf("FAIL: DeselectChild did not deselect the child\n");
    ++failures;
  }
  if (!selection_call_bool(conn, app_bus, simple_list_path, "SelectChild",
                           true, 0)) {
    std::printf("FAIL: SelectChild(0) returned false\n");
    ++failures;
  }
  wait_until(
      [&] {
        return selection_call_int(conn, app_bus, simple_list_path,
                                  "GetNSelectedChildren") == 1;
      },
      10000);
  if (!selection_call_bool(conn, app_bus, simple_list_path,
                           "DeselectSelectedChild", true, 0)) {
    std::printf("FAIL: DeselectSelectedChild returned false\n");
    ++failures;
  }
  if (!wait_until(
          [&] {
            return selection_call_int(conn, app_bus, simple_list_path,
                                      "GetNSelectedChildren") == 0;
          },
          10000)) {
    std::printf(
        "FAIL: DeselectSelectedChild did not deselect the child\n");
    ++failures;
  }

  // A list whose rows bring their own Select action is told directly.
  const int own_before = ui.own_model.selects.load();
  if (!selection_call_bool(conn, app_bus, own_list_path, "SelectChild", true,
                           2)) {
    std::printf("FAIL: own-row SelectChild returned false\n");
    ++failures;
  }
  if (!wait_until(
          [&] { return ui.own_model.selects.load() > own_before; }, 10000)) {
    std::printf("FAIL: own-row SelectChild did not reach the row action\n");
    ++failures;
  }
  if (!wait_until(
          [&] {
            return selection_call_bool(conn, app_bus, own_list_path,
                                       "IsChildSelected", true, 2);
          },
          10000)) {
    std::printf("FAIL: own selected row not reported by Selection\n");
    ++failures;
  }

  // Collection rules treat an empty group as no constraint for ANY/NONE.
  const int items_any = collection_match_count(
      conn, app_bus, simple_list_path, 2, {kRoleListItem}, 2, 2, 2);
  if (items_any != 4) {
    std::printf("FAIL: GetMatches empty states ANY returned %d items\n",
                items_any);
    ++failures;
  }
  const int empty_any =
      collection_match_count(conn, app_bus, simple_list_path, 2, {}, 2, 2, 2);
  if (empty_any != 4) {
    std::printf("FAIL: GetMatches all-empty ANY returned %d items\n",
                empty_any);
    ++failures;
  }
  const int empty_none =
      collection_match_count(conn, app_bus, simple_list_path, 3, {}, 3, 3, 3);
  if (empty_none != 4) {
    std::printf("FAIL: GetMatches all-empty NONE returned %d items\n",
                empty_none);
    ++failures;
  }
  std::string collection_error;
  DBusMessage* matches_from = call_method(
      conn, app_bus.c_str(), simple_list_path.c_str(),
      "org.a11y.atspi.Collection", "GetMatchesFrom", false, nullptr, 3000,
      &collection_error);
  if (matches_from) dbus_message_unref(matches_from);
  if (matches_from || collection_error != DBUS_ERROR_UNKNOWN_METHOD) {
    std::printf("FAIL: GetMatchesFrom did not report unknown method\n");
    ++failures;
  }
  collection_error.clear();
  DBusMessage* matches_to = call_method(
      conn, app_bus.c_str(), simple_list_path.c_str(),
      "org.a11y.atspi.Collection", "GetMatchesTo", false, nullptr, 3000,
      &collection_error);
  if (matches_to) dbus_message_unref(matches_to);
  if (matches_to || collection_error != DBUS_ERROR_UNKNOWN_METHOD) {
    std::printf("FAIL: GetMatchesTo did not report unknown method\n");
    ++failures;
  }

  // Another client registering the same events and then leaving must not
  // clear this client's registrations.
  DBusError second_error;
  dbus_error_init(&second_error);
  DBusConnection* second =
      dbus_connection_open_private(address.c_str(), &second_error);
  if (!second || !dbus_bus_register(second, &second_error)) {
    dbus_error_free(&second_error);
    if (second) {
      dbus_connection_close(second);
      dbus_connection_unref(second);
    }
    std::printf("FAIL: could not open second accessibility client\n");
    ++failures;
  } else {
    register_event(second, "object:state-changed");
    register_event(second, "object:property-change");
    register_event(second, "object:text-selection-changed");
    drain(conn, 200);
    state->log.clear();
    if (!on_ui([&] {
          ui.field->set_text("After");
          ui.field->select_all();
        })) {
      ++failures;
    }
    if (!wait_for(conn, state->log, 10000,
                  [&](const CapturedEvent& e) {
                    return e.path == field_path &&
                           e.member == "TextSelectionChanged";
                  })) {
      std::printf("FAIL: second client's selection event was not emitted\n");
      ++failures;
    }
    state->log.clear();
    if (!on_ui([&] { ui.field->set_caret(0, false); })) ++failures;
    drain(conn, 300);
    state->log.clear();
    dbus_connection_close(second);
    dbus_connection_unref(second);
    drain(conn, 500);
    if (!on_ui([&] { ui.field->select_all(); })) ++failures;
    drain(conn, 600);
    if (has_event(state->log, field_path, "TextSelectionChanged")) {
      std::printf("FAIL: leaving client's event registration was kept\n");
      ++failures;
    }
    state->log.clear();
    if (!on_ui([&] { ui.item->set_selected(false); })) ++failures;
    if (!wait_for(conn, state->log, 10000,
                  [&](const CapturedEvent& e) {
                    return e.path == item_path &&
                           e.member == "StateChanged" &&
                           e.detail == "selected" && e.a == 0;
                  })) {
      std::printf("FAIL: another client leaving silenced state events\n");
      ++failures;
    }
    state->log.clear();
    if (!on_ui([&] { ui.field->set_text("After2"); })) ++failures;
    if (!wait_for(conn, state->log, 10000,
                  [&](const CapturedEvent& e) {
                    return e.path == field_path &&
                           e.member == "PropertyChange" &&
                           e.detail == "accessible-value";
                  })) {
      std::printf("FAIL: another client leaving silenced value events\n");
      ++failures;
    }
    state->log.clear();
  }

  // --- Window activation, focus speech and GrabFocus ---------------------

  auto is_window_event = [](const CapturedEvent& e, const std::string& path,
                            const char* member) {
    return e.interface == kWindowEvent && e.path == path &&
           e.member == member;
  };
  auto is_state_event = [](const CapturedEvent& e, const std::string& path,
                           const char* detail, int32_t value) {
    return e.interface == kObjectEvent && e.path == path &&
           e.member == "StateChanged" && e.detail == detail &&
           e.a == value;
  };
  auto count_events = [](const std::vector<CapturedEvent>& events,
                         const auto& predicate) {
    int count = 0;
    for (const CapturedEvent& event : events)
      if (predicate(event)) ++count;
    return count;
  };
  auto first_event_index = [](const std::vector<CapturedEvent>& events,
                              const auto& predicate) {
    for (size_t i = 0; i < events.size(); ++i)
      if (predicate(events[i])) return static_cast<int>(i);
    return -1;
  };
  auto window_change_count = [&](const std::vector<CapturedEvent>& events,
                                 const std::string& path, bool active) {
    return count_events(events, [&](const CapturedEvent& e) {
      return active ? is_window_event(e, path, "Activate")
                    : is_window_event(e, path, "Deactivate");
    });
  };
  auto state_active_count = [&](const std::vector<CapturedEvent>& events,
                                const std::string& path, int32_t value) {
    return count_events(events, [&](const CapturedEvent& e) {
      return is_state_event(e, path, "active", value);
    });
  };
  // Each active change sends StateChanged active followed by the matching
  // Window event. Extra activate/deactivate pairs are allowed (a window
  // manager can move focus in between), but they must alternate and end in
  // the expected state.
  auto valid_window_focus_sequence =
      [&](const std::vector<CapturedEvent>& events, const std::string& path,
          bool starts_active, bool ends_active) {
        bool active = starts_active;
        bool have_pending_state = false;
        bool pending_active = false;
        int transitions = 0;
        for (const CapturedEvent& e : events) {
          if (e.path != path) continue;
          const bool state_active =
              e.interface == kObjectEvent && e.member == "StateChanged" &&
              e.detail == "active";
          const bool window_change =
              e.interface == kWindowEvent &&
              (e.member == "Activate" || e.member == "Deactivate");
          if (!state_active && !window_change) continue;
          if (state_active) {
            if (have_pending_state) return false;
            const bool next = e.a != 0;
            if (next == active) return false;
            have_pending_state = true;
            pending_active = next;
          } else {
            const bool next = e.member == "Activate";
            if (!have_pending_state || next != pending_active) return false;
            active = next;
            have_pending_state = false;
            ++transitions;
          }
        }
        return !have_pending_state && transitions > 0 &&
               active == ends_active;
      };
  auto first_transition_index = [&](const std::vector<CapturedEvent>& events,
                                    const std::string& path, bool active) {
    int state_idx = -1;
    int window_idx = -1;
    for (size_t i = 0; i < events.size(); ++i) {
      if (is_state_event(events[i], path, "active", active ? 1 : 0)) {
        if (state_idx < 0) state_idx = static_cast<int>(i);
      }
      if (active ? is_window_event(events[i], path, "Activate")
                 : is_window_event(events[i], path, "Deactivate")) {
        if (state_idx >= 0) {
          window_idx = static_cast<int>(i);
          break;
        }
      }
    }
    if (state_idx < 0 || window_idx < 0) return -1;
    return std::max(state_idx, window_idx);
  };
  auto last_transition_index = [&](const std::vector<CapturedEvent>& events,
                                   const std::string& path, bool active) {
    int state_idx = -1;
    int window_idx = -1;
    for (size_t i = 0; i < events.size(); ++i) {
      if (is_state_event(events[i], path, "active", active ? 1 : 0))
        state_idx = static_cast<int>(i);
      if (active ? is_window_event(events[i], path, "Activate")
                 : is_window_event(events[i], path, "Deactivate"))
        window_idx = static_cast<int>(i);
    }
    if (state_idx < 0 || window_idx < 0) return -1;
    return std::max(state_idx, window_idx);
  };
  // A focused control may only report focus while its frame is active, no
  // earlier than its first activation, and the last activation is followed
  // by exactly one focused event for that control.
  auto valid_active_focus_speech =
      [&](const std::vector<CapturedEvent>& events,
          const std::string& window_path, const std::string& control_path) {
        if (!valid_window_focus_sequence(events, window_path, false, true))
          return false;
        const int first_activation =
            first_transition_index(events, window_path, true);
        const int last_activation =
            last_transition_index(events, window_path, true);
        if (first_activation < 0 || last_activation < 0) return false;
        bool active = false;
        int first_focus = -1;
        int last_focus_count = 0;
        for (size_t i = 0; i < events.size(); ++i) {
          const CapturedEvent& e = events[i];
          if (is_window_event(e, window_path, "Activate"))
            active = true;
          else if (is_window_event(e, window_path, "Deactivate"))
            active = false;
          if (is_state_event(e, control_path, "focused", 1)) {
            if (!active) return false;
            if (first_focus < 0) first_focus = static_cast<int>(i);
            if (static_cast<int>(i) > last_activation) ++last_focus_count;
          }
        }
        return first_focus > first_activation && last_focus_count == 1;
      };

  if (!main_path.empty()) {
    // One window: active state, activation signal, and focused control
    // speech after the frame became active, never before it.
    if (!on_ui([&] { ui.widget->root().set_focus(ui.field); })) ++failures;
    drain(conn, 200);
    state->log.clear();
    g_focus.focus(ui.main_window);
    const auto has_one_window_activation =
        [&](const std::vector<CapturedEvent>& events) {
          return valid_active_focus_speech(events, main_path, field_path);
        };
    if (!wait_for_log(conn, state->log, kFocusWaitMs,
                      has_one_window_activation)) {
      std::printf("FAIL: focusing one window did not send activate, active "
                  "and focused events\n");
      ++failures;
    }
    drain(conn, 120);
    {
      const auto events = state->log.snapshot();
      const int activate_count = window_change_count(events, main_path, true);
      const int deactivate_count =
          window_change_count(events, main_path, false);
      const int active_count = state_active_count(events, main_path, 1);
      const int focused_count = count_events(events, [&](const auto& e) {
        return is_state_event(e, field_path, "focused", 1);
      });
      if (!valid_active_focus_speech(events, main_path, field_path) ||
          active_count != activate_count) {
        std::printf("FAIL: one-window activation sent wrong event sequence\n");
        ++failures;
      }
      if (deactivate_count == 0) {
        if (activate_count != 1 || active_count != 1 ||
            focused_count != 1) {
          std::printf("FAIL: one-window activation sent wrong event "
                      "counts\n");
          ++failures;
        }
        const int activate_idx = first_event_index(events, [&](const auto& e) {
          return is_window_event(e, main_path, "Activate");
        });
        const int active_idx = first_event_index(events, [&](const auto& e) {
          return is_state_event(e, main_path, "active", 1);
        });
        const int focused_idx = first_event_index(events, [&](const auto& e) {
          return is_state_event(e, field_path, "focused", 1);
        });
        if (focused_idx < 0 || activate_idx < 0 || active_idx < 0 ||
            focused_idx <= std::max(activate_idx, active_idx)) {
          std::printf("FAIL: focused control event preceded active frame "
                      "events\n");
          ++failures;
        }
      }
    }
    if (!wait_for_state(conn, app_bus, main_path, kStateActive, true,
                        kFocusWaitMs)) {
      std::printf("FAIL: active frame state not set on focus gain\n");
      ++failures;
    }
    if (path_has_state(conn, app_bus, app_path, kStateActive)) {
      std::printf("FAIL: application root active while frame focused\n");
      ++failures;
    }

#if defined(KUMIKOKIT_TEST_WAYLAND)
    // Extra leave+enter for the already focused surface must not announce a
    // deactivate/activate pair or drop the active state.
    state->log.clear();
    g_focus.refocus_same(ui.main_window);
    drain(conn, 300);
    {
      const auto events = state->log.snapshot();
      if (count_events(events, [&](const auto& e) {
            return is_window_event(e, main_path, "Activate") ||
                   is_window_event(e, main_path, "Deactivate") ||
                   is_state_event(e, main_path, "active", 1) ||
                   is_state_event(e, main_path, "active", 0);
          }) != 0) {
        std::printf("FAIL: refocusing the same window sent extra activation "
                    "events\n");
        ++failures;
      }
    }
    if (!path_has_state(conn, app_bus, main_path, kStateActive)) {
      std::printf("FAIL: refocusing the same window lost active state\n");
      ++failures;
    }
#elif defined(KUMIKOKIT_TEST_X11)
    // A keyboard grab (popup menu) sends focus events with Grab/Ungrab mode
    // and must not deactivate the window.
    const auto has_no_active_change =
        [&](const std::vector<CapturedEvent>& events) {
          return count_events(events, [&](const auto& e) {
                   return is_window_event(e, main_path, "Activate") ||
                          is_window_event(e, main_path, "Deactivate") ||
                          is_state_event(e, main_path, "active", 1) ||
                          is_state_event(e, main_path, "active", 0);
                 }) == 0;
        };
    state->log.clear();
    if (!g_focus.grab_keyboard(ui.main_window)) {
      std::printf("FAIL: could not grab keyboard for focus test\n");
      ++failures;
    } else {
      drain(conn, 250);
      if (!has_no_active_change(state->log.snapshot())) {
        std::printf("FAIL: keyboard grab changed window active state\n");
        ++failures;
      }
      if (!path_has_state(conn, app_bus, main_path, kStateActive)) {
        std::printf("FAIL: keyboard grab cleared active state\n");
        ++failures;
      }
      g_focus.ungrab_keyboard();
      drain(conn, 200);
      if (!has_no_active_change(state->log.snapshot())) {
        std::printf("FAIL: keyboard ungrab changed window active state\n");
        ++failures;
      }
      if (!path_has_state(conn, app_bus, main_path, kStateActive)) {
        std::printf("FAIL: keyboard ungrab cleared active state\n");
        ++failures;
      }

      // Moving focus away from the grabbed Kit window is a real
      // WhileGrabbed focus change. It must deactivate once, and the
      // following ungrab must add nothing.
      state->log.clear();
      if (!g_focus.grab_keyboard(ui.main_window)) {
        std::printf("FAIL: could not grab keyboard for focus loss test\n");
        ++failures;
      } else {
        g_focus.blur();
        if (!wait_for_log(conn, state->log, kFocusWaitMs,
                          [&](const std::vector<CapturedEvent>& events) {
                            return count_events(events, [&](const auto& e) {
                                     return is_window_event(e, main_path,
                                                            "Deactivate");
                                   }) == 1 &&
                                   count_events(events, [&](const auto& e) {
                                     return is_state_event(e, main_path,
                                                           "active", 0);
                                   }) == 1;
                          })) {
          std::printf("FAIL: focus loss during keyboard grab did not send "
                      "deactivate and active false events\n");
          ++failures;
        }
        if (!wait_for_state(conn, app_bus, main_path, kStateActive, false,
                            kFocusWaitMs)) {
          std::printf("FAIL: window stayed active after focus loss during "
                      "keyboard grab\n");
          ++failures;
        }
        g_focus.ungrab_keyboard();
        drain(conn, 150);
        const auto events = state->log.snapshot();
        if (count_events(events, [&](const auto& e) {
              return is_window_event(e, main_path, "Deactivate");
            }) != 1 ||
            count_events(events, [&](const auto& e) {
              return is_state_event(e, main_path, "active", 0);
            }) != 1 ||
            count_events(events, [&](const auto& e) {
              return is_window_event(e, main_path, "Activate") ||
                     is_state_event(e, main_path, "active", 1);
            }) != 0) {
          std::printf("FAIL: focus loss during keyboard grab sent wrong "
                      "window events\n");
          ++failures;
        }
        if (path_has_state(conn, app_bus, main_path, kStateActive)) {
          std::printf("FAIL: window active after focus lost during grab\n");
          ++failures;
        }
      }

      // Moving focus back to the inactive Kit window during a grab is a
      // real WhileGrabbed focus change. It must activate once and announce
      // the remembered focused control once, then ungrab adds nothing.
      state->log.clear();
      if (!g_focus.grab_keyboard(ui.main_window)) {
        std::printf("FAIL: could not grab keyboard for focus gain test\n");
        ++failures;
      } else {
        g_focus.focus(ui.main_window);
        const auto has_grab_activation =
            [&](const std::vector<CapturedEvent>& events) {
              return count_events(events, [&](const auto& e) {
                       return is_window_event(e, main_path, "Activate");
                     }) == 1 &&
                     count_events(events, [&](const auto& e) {
                       return is_state_event(e, main_path, "active", 1);
                     }) == 1 &&
                     count_events(events, [&](const auto& e) {
                       return is_state_event(e, field_path, "focused", 1);
                     }) == 1;
            };
        if (!wait_for_log(conn, state->log, kFocusWaitMs,
                          has_grab_activation)) {
          std::printf("FAIL: focus gain during keyboard grab did not send "
                      "activate, active and focused events\n");
          ++failures;
        }
        if (!wait_for_state(conn, app_bus, main_path, kStateActive, true,
                            kFocusWaitMs)) {
          std::printf("FAIL: window not active after focus gain during "
                      "keyboard grab\n");
          ++failures;
        }
        g_focus.ungrab_keyboard();
        drain(conn, 150);
        const auto events = state->log.snapshot();
        if (!has_grab_activation(events)) {
          std::printf("FAIL: ungrab changed activation event counts after "
                      "focus gain during keyboard grab\n");
          ++failures;
        }
        if (count_events(events, [&](const auto& e) {
              return is_window_event(e, main_path, "Deactivate") ||
                     is_state_event(e, main_path, "active", 0);
            }) != 0) {
          std::printf("FAIL: focus gain during keyboard grab sent "
                      "deactivation events\n");
          ++failures;
        }
        const int activate_idx =
            first_event_index(events, [&](const auto& e) {
              return is_window_event(e, main_path, "Activate");
            });
        const int active_idx =
            first_event_index(events, [&](const auto& e) {
              return is_state_event(e, main_path, "active", 1);
            });
        const int focused_idx =
            first_event_index(events, [&](const auto& e) {
              return is_state_event(e, field_path, "focused", 1);
            });
        if (focused_idx < 0 || activate_idx < 0 || active_idx < 0 ||
            focused_idx <= std::max(activate_idx, active_idx)) {
          std::printf("FAIL: focused control preceded active frame after "
                      "focus gain during keyboard grab\n");
          ++failures;
        }
        if (!path_has_state(conn, app_bus, main_path, kStateActive)) {
          std::printf("FAIL: window lost active state at ungrab after "
                      "focus gain during grab\n");
          ++failures;
        }
      }
    }
#endif

    // Focus loss: deactivate signal and active false. Extra alternating
    // pairs are allowed if a window manager moves focus in between; without
    // such movement it must be exactly one pair.
    state->log.clear();
    g_focus.blur();
    if (!wait_for_log(conn, state->log, kFocusWaitMs,
                      [&](const std::vector<CapturedEvent>& events) {
                        return valid_window_focus_sequence(
                            events, main_path, true, false);
                      })) {
      std::printf("FAIL: losing window focus did not send deactivate and "
                  "active false events\n");
      ++failures;
    }
    drain(conn, 120);
    {
      const auto events = state->log.snapshot();
      const int activate_count = window_change_count(events, main_path, true);
      const int deactivate_count =
          window_change_count(events, main_path, false);
      if (!valid_window_focus_sequence(events, main_path, true, false)) {
        std::printf("FAIL: focus loss sent wrong window events\n");
        ++failures;
      } else if (activate_count == 0 &&
                 (deactivate_count != 1 ||
                  state_active_count(events, main_path, 0) != 1)) {
        std::printf("FAIL: focus loss sent wrong window event counts\n");
        ++failures;
      }
    }
    if (!wait_for_state(conn, app_bus, main_path, kStateActive, false,
                        kFocusWaitMs)) {
      std::printf("FAIL: window kept active state after focus loss\n");
      ++failures;
    }
    if (path_has_state(conn, app_bus, app_path, kStateActive)) {
      std::printf("FAIL: application root active after focus loss\n");
      ++failures;
    }

    // Two windows: old window deactivates before the new one activates,
    // the new frame is active before its focused control event, and
    // switching back repeats the sequence.
    bool second_created = false;
    if (!on_ui([&] { second_created = create_second_window(&ui); })) {
      ++failures;
    }
    if (!second_created) {
      std::printf("FAIL: could not create second window\n");
      ++failures;
    } else {
      std::string second_path;
      auto find_frame = [&](const std::string& title) -> std::string {
        for (const Ref& frame : get_children(conn, app_bus, app_path))
          if (get_name(conn, frame.bus, frame.path) == title)
            return frame.path;
        return {};
      };
      wait_until(
          [&] {
            second_path = find_frame(kSecondTitle);
            return !second_path.empty();
          },
          5000);
      std::string second_field_path;
      std::string second_other_path;
      wait_until(
          [&] {
            if (second_path.empty()) return false;
            std::vector<NodeInfo> second_nodes;
            walk_tree(conn, app_bus, second_path, 0, 0, second_nodes);
            const NodeInfo* f1 =
                find_node(second_nodes, kRoleEntry, "Second field");
            const NodeInfo* f2 =
                find_node(second_nodes, kRoleEntry, "Second other");
            if (!f1 || !f2) return false;
            second_field_path = f1->path;
            second_other_path = f2->path;
            return true;
          },
          5000);
      if (second_path.empty() || second_field_path.empty() ||
          second_other_path.empty()) {
        std::printf("FAIL: second window did not appear on accessibility "
                    "bus\n");
        ++failures;
      }

      if (!second_path.empty() && !second_field_path.empty()) {
        // A window manager may focus a newly mapped window. Make the first
        // window active and wait until the second is inactive before
        // testing control focus in an inactive window.
        g_focus.focus(ui.main_window);
        if (!wait_for_state(conn, app_bus, second_path, kStateActive, false,
                            kFocusWaitMs) ||
            !wait_for_state(conn, app_bus, main_path, kStateActive, true,
                            kFocusWaitMs)) {
          std::printf("FAIL: could not make second window inactive before "
                      "inactive focus test\n");
          ++failures;
        }
        drain(conn, 150);
        state->log.clear();
        if (!on_ui([&] {
              ui.second->root().set_focus(ui.second_field);
            })) {
          ++failures;
        }
        if (!wait_for_state(conn, app_bus, second_field_path, kStateFocused,
                            true, kFocusWaitMs)) {
          std::printf("FAIL: inactive window did not update focused control "
                      "state\n");
          ++failures;
        }
        drain(conn, 150);
        {
          const auto events = state->log.snapshot();
          if (count_events(events, [&](const auto& e) {
                return is_state_event(e, second_field_path, "focused", 1);
              }) != 0) {
            std::printf("FAIL: focused control event sent for inactive "
                        "window\n");
            ++failures;
          }
        }
        state->log.clear();

        // Deactivate the first window, then reactivating it speaks its
        // remembered focused control again after the frame is active.
        state->log.clear();
        g_focus.blur();
        if (!wait_for_log(conn, state->log, kFocusWaitMs,
                          [&](const std::vector<CapturedEvent>& events) {
                            return valid_window_focus_sequence(
                                events, main_path, true, false);
                          }) ||
            !wait_for_state(conn, app_bus, main_path, kStateActive, false,
                            kFocusWaitMs)) {
          std::printf("FAIL: first window did not deactivate before "
                      "reactivation test\n");
          ++failures;
        }
        drain(conn, 120);
        {
          const auto events = state->log.snapshot();
          if (!valid_window_focus_sequence(events, main_path, true, false)) {
            std::printf("FAIL: first window deactivation sent wrong "
                        "events\n");
            ++failures;
          }
        }
        state->log.clear();
        g_focus.focus(ui.main_window);
        if (!wait_for_log(conn, state->log, kFocusWaitMs,
                          [&](const std::vector<CapturedEvent>& events) {
                            return valid_active_focus_speech(
                                events, main_path, field_path);
                          })) {
          std::printf("FAIL: reactivating window did not announce focused "
                      "control\n");
          ++failures;
        }
        drain(conn, 150);
        {
          const auto events = state->log.snapshot();
          const int deactivate_count =
              window_change_count(events, main_path, false);
          const int activate_count =
              window_change_count(events, main_path, true);
          const int focused_count = count_events(events, [&](const auto& e) {
            return is_state_event(e, field_path, "focused", 1);
          });
          if (!valid_active_focus_speech(events, main_path, field_path) ||
              (deactivate_count == 0 &&
               (activate_count != 1 || focused_count != 1))) {
            std::printf("FAIL: reactivating window sent wrong activation "
                        "events\n");
            ++failures;
          }
        }
        state->log.clear();

        // Switch main -> second. Extra alternating pairs are allowed if a
        // window manager moves focus in between; without such movement each
        // window must transition exactly once.
        g_focus.focus(ui.second_window);
        const auto has_switch_to_second =
            [&](const std::vector<CapturedEvent>& events) {
              if (!valid_window_focus_sequence(events, main_path, true,
                                               false) ||
                  !valid_active_focus_speech(events, second_path,
                                             second_field_path))
                return false;
              const int old_last =
                  last_transition_index(events, main_path, false);
              const int new_last =
                  last_transition_index(events, second_path, true);
              return old_last >= 0 && new_last >= 0 && old_last < new_last;
            };
        if (!wait_for_log(conn, state->log, kFocusWaitMs,
                          has_switch_to_second)) {
          std::printf("FAIL: switching to second window did not send "
                      "deactivate/activate/focused events\n");
          ++failures;
        }
        drain(conn, 150);
        {
          const auto events = state->log.snapshot();
          const bool main_sequence = valid_window_focus_sequence(
              events, main_path, true, false);
          const bool second_speech = valid_active_focus_speech(
              events, second_path, second_field_path);
          const int old_last =
              last_transition_index(events, main_path, false);
          const int new_last =
              last_transition_index(events, second_path, true);
          if (!main_sequence || !second_speech || old_last < 0 ||
              new_last < 0) {
            std::printf("FAIL: two-window switch missed expected events\n");
            ++failures;
          } else if (old_last >= new_last) {
            std::printf("FAIL: new window signals preceded old window "
                        "signals\n");
            ++failures;
          }
          const int second_activations =
              window_change_count(events, second_path, true);
          const int second_deactivations =
              window_change_count(events, second_path, false);
          const int second_focus_count = count_events(events, [&](const auto& e) {
            return is_state_event(e, second_field_path, "focused", 1);
          });
          if (second_deactivations == 0 &&
              (second_activations != 1 || second_focus_count != 1)) {
            std::printf("FAIL: focused control announced more than once on "
                        "window switch\n");
            ++failures;
          }
        }
        if (!wait_for_state(conn, app_bus, second_path, kStateActive, true,
                            kFocusWaitMs) ||
            path_has_state(conn, app_bus, main_path, kStateActive) ||
            path_has_state(conn, app_bus, app_path, kStateActive)) {
          std::printf("FAIL: active state did not move to second window\n");
          ++failures;
        }

        // A real control focus change while active emits one focused event
        // and no extra synthetic announcement.
        state->log.clear();
        if (!on_ui([&] {
              ui.second->root().set_focus(ui.second_other);
            })) {
          ++failures;
        }
        const auto has_second_other_focus =
            [&](const std::vector<CapturedEvent>& events) {
              return count_events(events, [&](const auto& e) {
                       return is_state_event(e, second_other_path, "focused",
                                             1);
                     }) == 1;
            };
        if (!wait_for_log(conn, state->log, kFocusWaitMs,
                          has_second_other_focus)) {
          std::printf("FAIL: focusing another control sent no focused "
                      "event\n");
          ++failures;
        }
        drain(conn, 150);
        {
          const auto events = state->log.snapshot();
          if (count_events(events, [&](const auto& e) {
                return is_state_event(e, second_other_path, "focused", 1);
              }) != 1 ||
              count_events(events, [&](const auto& e) {
                return is_state_event(e, second_field_path, "focused", 1);
              }) != 0) {
            std::printf("FAIL: control focus change announced twice\n");
            ++failures;
          }
        }

        // Switch second -> main: old signals precede new, and main's
        // remembered control is announced after activation.
        state->log.clear();
        g_focus.focus(ui.main_window);
        const auto has_switch_to_main =
            [&](const std::vector<CapturedEvent>& events) {
              if (!valid_window_focus_sequence(events, second_path, true,
                                               false) ||
                  !valid_active_focus_speech(events, main_path, field_path))
                return false;
              const int old_last =
                  last_transition_index(events, second_path, false);
              const int new_last =
                  last_transition_index(events, main_path, true);
              return old_last >= 0 && new_last >= 0 && old_last < new_last;
            };
        if (!wait_for_log(conn, state->log, kFocusWaitMs,
                          has_switch_to_main)) {
          std::printf("FAIL: switching back to first window missed expected "
                      "events\n");
          ++failures;
        }
        drain(conn, 150);
        {
          const auto events = state->log.snapshot();
          const bool old_sequence = valid_window_focus_sequence(
              events, second_path, true, false);
          const bool new_speech =
              valid_active_focus_speech(events, main_path, field_path);
          const int old_last =
              last_transition_index(events, second_path, false);
          const int new_last =
              last_transition_index(events, main_path, true);
          if (!old_sequence || !new_speech || old_last < 0 ||
              new_last < 0) {
            std::printf("FAIL: switching back had wrong signal order\n");
            ++failures;
          } else if (old_last >= new_last) {
            std::printf("FAIL: switching back had wrong signal order\n");
            ++failures;
          }
          const int main_activations =
              window_change_count(events, main_path, true);
          const int main_deactivations =
              window_change_count(events, main_path, false);
          const int main_focus_count = count_events(events, [&](const auto& e) {
            return is_state_event(e, field_path, "focused", 1);
          });
          if (main_deactivations == 0 &&
              (main_activations != 1 || main_focus_count != 1)) {
            std::printf("FAIL: switching back sent wrong activation "
                        "counts\n");
            ++failures;
          }
        }
        if (!wait_for_state(conn, app_bus, main_path, kStateActive, true,
                            kFocusWaitMs) ||
            path_has_state(conn, app_bus, second_path, kStateActive)) {
          std::printf("FAIL: active state did not return to first window\n");
          ++failures;
        }

        // A late-starting screen reader sees the active frame without
        // receiving any events.
        DBusError late_error;
        dbus_error_init(&late_error);
        DBusConnection* late =
            dbus_connection_open_private(address.c_str(), &late_error);
        if (!late || !dbus_bus_register(late, &late_error)) {
          dbus_error_free(&late_error);
          if (late) {
            dbus_connection_close(late);
            dbus_connection_unref(late);
          }
          std::printf("FAIL: could not open late accessibility client\n");
          ++failures;
        } else {
          std::string late_app_bus;
          std::string late_app_path;
          std::string late_main_path;
          std::string late_second_path;
          for (int attempt = 0; attempt < 50; ++attempt) {
            late_main_path.clear();
            late_second_path.clear();
            for (const Ref& app : get_children(
                     late, "org.a11y.atspi.Registry",
                     "/org/a11y/atspi/accessible/root")) {
              std::vector<NodeInfo> late_nodes;
              walk_tree(late, app.bus, app.path, 0, 0, late_nodes);
              const NodeInfo* m = find_node(late_nodes, kRoleFrame, kTitle);
              const NodeInfo* s =
                  find_node(late_nodes, kRoleFrame, kSecondTitle);
              if (m && s) {
                late_app_bus = app.bus;
                late_app_path = app.path;
                late_main_path = m->path;
                late_second_path = s->path;
                break;
              }
            }
            if (!late_main_path.empty() && !late_second_path.empty()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
          }
          if (late_main_path.empty() || late_second_path.empty()) {
            std::printf("FAIL: late client did not find both frames\n");
            ++failures;
          } else {
            bool ok = false;
            const bool main_active =
                path_has_state(late, late_app_bus, late_main_path,
                               kStateActive, &ok);
            if (!ok || !main_active) {
              std::printf("FAIL: late client did not see active frame\n");
              ++failures;
            }
            const bool second_active = path_has_state(
                late, late_app_bus, late_second_path, kStateActive);
            if (second_active) {
              std::printf("FAIL: late client saw inactive frame active\n");
              ++failures;
            }
            const bool root_active = path_has_state(
                late, late_app_bus, late_app_path, kStateActive);
            if (root_active) {
              std::printf("FAIL: late client saw application root active\n");
              ++failures;
            }
          }
          dbus_connection_close(late);
          dbus_connection_unref(late);
        }

        // GrabFocus on a document tab must report false because the virtual
        // tab has no Focus action; focus stays in the text field. A
        // focusable field returns true and takes focus.
        if (!strip_path.empty()) {
          std::vector<NodeInfo> strip_nodes;
          walk_tree(conn, app_bus, strip_path, 0, 0, strip_nodes);
          const NodeInfo* doc_tab =
              find_node(strip_nodes, kRolePageTab, "Doc One");
          if (!doc_tab) {
            std::printf("FAIL: document tab node not found\n");
            ++failures;
          } else {
            const std::string tab_path = doc_tab->path;
            if (!on_ui([&] { ui.widget->root().set_focus(ui.field); }))
              ++failures;
            if (!wait_for_state(conn, app_bus, field_path, kStateFocused,
                                true, kFocusWaitMs)) {
              std::printf("FAIL: field did not regain focus before "
                          "GrabFocus test\n");
              ++failures;
            }
            DBusMessage* grab_tab = call_method(
                conn, app_bus.c_str(), tab_path.c_str(),
                "org.a11y.atspi.Component", "GrabFocus", false, nullptr);
            const bool tab_grab = read_reply_bool(grab_tab);
            if (tab_grab) {
              std::printf("FAIL: GrabFocus on document tab returned true\n");
              ++failures;
            }
            if (!path_has_state(conn, app_bus, field_path, kStateFocused) ||
                path_has_state(conn, app_bus, tab_path, kStateFocused)) {
              std::printf("FAIL: rejected tab GrabFocus moved focus\n");
              ++failures;
            }
            if (!on_ui([&] { ui.widget->root().set_focus(ui.strip); }))
              ++failures;
            if (!wait_for_state(conn, app_bus, tab_path, kStateFocused, true,
                                kFocusWaitMs)) {
              std::printf("FAIL: document tab did not take focus\n");
              ++failures;
            }
            DBusMessage* grab_field = call_method(
                conn, app_bus.c_str(), field_path.c_str(),
                "org.a11y.atspi.Component", "GrabFocus", false, nullptr);
            const bool field_grab = read_reply_bool(grab_field);
            if (!field_grab) {
              std::printf("FAIL: GrabFocus on text field returned false\n");
              ++failures;
            } else if (!wait_for_state(conn, app_bus, field_path,
                                       kStateFocused, true, kFocusWaitMs) ||
                       path_has_state(conn, app_bus, tab_path,
                                      kStateFocused)) {
              std::printf("FAIL: field GrabFocus did not move focus\n");
              ++failures;
            }
          }
        }

        // Closing the focused second window clears active state; focusing
        // the first window again makes it active without stale state.
        if (!g_focus.focus(ui.second_window) ||
            !wait_for_state(conn, app_bus, second_path, kStateActive, true,
                            kFocusWaitMs)) {
          std::printf("FAIL: second window did not become active before "
                      "close test\n");
          ++failures;
        }
        drain(conn, 150);
        state->log.clear();
        if (!on_ui([&] {
              ui.second.reset();
              ui.second_field = nullptr;
              ui.second_other = nullptr;
            })) {
          ++failures;
        }
        wait_until(
            [&] { return find_frame(kSecondTitle).empty(); }, 5000);
        if (path_has_state(conn, app_bus, app_path, kStateActive)) {
          std::printf("FAIL: closing focused window left root active\n");
          ++failures;
        }
        // A window manager may return focus to the first window on close,
        // and may move it again while handling the destroy. Keep asking
        // until the server reports the main window focused and stable.
        if (!g_focus.focus(ui.main_window)) {
          std::printf("FAIL: first window focus did not settle after "
                      "closing focused window\n");
          ++failures;
        }
        if (!wait_for_log(conn, state->log, kFocusWaitMs,
                          [&](const std::vector<CapturedEvent>& events) {
                            return valid_active_focus_speech(
                                events, main_path, field_path);
                          }) ||
            !wait_for_state(conn, app_bus, main_path, kStateActive, true,
                            kFocusWaitMs)) {
          std::printf("FAIL: focus did not return to first window after "
                      "closing focused window\n");
          ++failures;
        }
        drain(conn, 150);
        {
          const auto events = state->log.snapshot();
          const int activate_count = window_change_count(events, main_path, true);
          const int deactivate_count =
              window_change_count(events, main_path, false);
          const int active_count = state_active_count(events, main_path, 1);
          const int focused_count = count_events(events, [&](const auto& e) {
            return is_state_event(e, field_path, "focused", 1);
          });
          if (!valid_active_focus_speech(events, main_path, field_path) ||
              active_count != activate_count) {
            std::printf("FAIL: focus return after closing focused window "
                        "sent wrong events\n");
            ++failures;
          } else if (deactivate_count == 0 &&
                     (activate_count != 1 || active_count != 1 ||
                      focused_count != 1)) {
            std::printf("FAIL: focus return after closing focused window "
                        "sent wrong event counts\n");
            ++failures;
          }
        }
        if (path_has_state(conn, app_bus, app_path, kStateActive)) {
          std::printf("FAIL: root active after focus returned\n");
          ++failures;
        }
      }
    }
  }

  auto wait_for_dialog = [&](const std::string& wanted_name,
                             std::string* path_out) -> bool {
    for (int attempt = 0; attempt < 60; ++attempt) {
      std::vector<NodeInfo> tree;
      walk_tree(conn, app_bus, main_path, 0, 0, tree);
      for (const NodeInfo& node : tree) {
        if (node.role != kRoleDialog) continue;
        if (!wanted_name.empty() && node.name != wanted_name) continue;
        *path_out = node.path;
        return true;
      }
      drain(conn, 50);
    }
    return false;
  };
  auto wait_for_dialog_gone = [&]() -> bool {
    for (int attempt = 0; attempt < 60; ++attempt) {
      std::vector<NodeInfo> tree;
      walk_tree(conn, app_bus, main_path, 0, 0, tree);
      bool any = false;
      for (const NodeInfo& node : tree)
        if (node.role == kRoleDialog) any = true;
      if (!any) return true;
      drain(conn, 50);
    }
    return false;
  };

  // --- Dialog role, name, description and modal state --------------------
  if (!main_path.empty()) {
    std::string confirm_path;
    state->log.clear();
    if (!on_ui([&] {
          ui.confirm_dialog = kumiko::show_confirm(
              ui.widget->root(), "Confirm delete",
              "Delete key session:abc123?",
              {.ok_label = "Delete", .cancel_label = "Cancel"});
        })) {
      ++failures;
    }
    if (!wait_for_dialog("Confirm delete", &confirm_path)) {
      std::printf("FAIL: confirm dialog did not appear on accessibility "
                  "bus\n");
      ++failures;
    } else {
      if (get_role(conn, app_bus, confirm_path) != kRoleDialog ||
          get_role_name(conn, app_bus, confirm_path) != "dialog") {
        std::printf("FAIL: confirm dialog role was not dialog\n");
        ++failures;
      }
      if (get_name(conn, app_bus, confirm_path) != "Confirm delete") {
        std::printf("FAIL: confirm dialog name missing\n");
        ++failures;
      }
      if (get_description(conn, app_bus, confirm_path) !=
          "Delete key session:abc123?") {
        std::printf("FAIL: confirm dialog description missing\n");
        ++failures;
      }
      if (!path_has_state(conn, app_bus, confirm_path, kStateModal)) {
        std::printf("FAIL: confirm dialog not modal\n");
        ++failures;
      }
      std::string delete_button;
      for (const Ref& child : get_children(conn, app_bus, confirm_path)) {
        if (get_role(conn, child.bus, child.path) == kRoleButton &&
            get_name(conn, child.bus, child.path) == "Delete") {
          delete_button = child.path;
        }
      }
      if (delete_button.empty() ||
          !wait_for_state(conn, app_bus, delete_button, kStateFocused, true,
                          kFocusWaitMs) ||
          !wait_for(conn, state->log, 10000,
                    [&](const CapturedEvent& e) {
                      return e.path == delete_button &&
                             e.member == "StateChanged" &&
                             e.detail == "focused" && e.a == 1;
                    })) {
        std::printf("FAIL: confirm dialog button did not receive focus\n");
        ++failures;
      }
    }
    if (!on_ui([&] {
          if (ui.confirm_dialog) ui.confirm_dialog->close();
          ui.confirm_dialog = nullptr;
        })) {
      ++failures;
    }
    wait_for_dialog_gone();
    drain(conn, 100);
    state->log.clear();

    std::string custom_path;
    kumiko::DialogLayer* custom_dialog = nullptr;
    if (!on_ui([&] {
          kumiko::DialogLayer::Options opts;
          opts.panel_size = {220, 100};
          opts.name = "Custom dialog";
          opts.description = "Custom description";
          custom_dialog = kumiko::DialogLayer::show(
              ui.widget->root(), std::make_unique<kumiko::View>(), opts);
        })) {
      ++failures;
    }
    if (!wait_for_dialog("Custom dialog", &custom_path)) {
      std::printf("FAIL: custom dialog did not appear on accessibility bus\n");
      ++failures;
    } else {
      if (get_name(conn, app_bus, custom_path) != "Custom dialog" ||
          get_description(conn, app_bus, custom_path) !=
              "Custom description" ||
          !path_has_state(conn, app_bus, custom_path, kStateModal) ||
          !path_has_state(conn, app_bus, custom_path, kStateFocused)) {
        std::printf("FAIL: custom dialog properties or state wrong\n");
        ++failures;
      }
      state->log.clear();
      if (!on_ui([&] {
            if (!custom_dialog) return;
            custom_dialog->set_accessible_name("Renamed dialog");
            custom_dialog->set_accessible_description("Renamed description");
          })) {
        ++failures;
      }
      const bool got_name = wait_for(
          conn, state->log, 10000, [&](const CapturedEvent& e) {
            return e.path == custom_path &&
                   e.member == "PropertyChange" &&
                   e.detail == "accessible-name" &&
                   e.has_variant_text &&
                   e.variant_text == "Renamed dialog";
          });
      const bool got_desc = wait_for(
          conn, state->log, 10000, [&](const CapturedEvent& e) {
            return e.path == custom_path &&
                   e.member == "PropertyChange" &&
                   e.detail == "accessible-description" &&
                   e.has_variant_text &&
                   e.variant_text == "Renamed description";
          });
      if (!got_name || !got_desc) {
        std::printf("FAIL: dialog name or description property change "
                    "missing\n");
        ++failures;
      }
      if (get_name(conn, app_bus, custom_path) != "Renamed dialog" ||
          get_description(conn, app_bus, custom_path) !=
              "Renamed description") {
        std::printf("FAIL: renamed dialog properties not updated\n");
        ++failures;
      }
    }
    if (!on_ui([&] {
          if (custom_dialog) custom_dialog->close();
        })) {
      ++failures;
    }
    wait_for_dialog_gone();
    drain(conn, 100);
    state->log.clear();

    std::string unnamed_path;
    kumiko::DialogLayer* unnamed_dialog = nullptr;
    if (!on_ui([&] {
          unnamed_dialog = kumiko::DialogLayer::show(
              ui.widget->root(), std::make_unique<kumiko::View>(),
              kumiko::DialogLayer::Options{});
        })) {
      ++failures;
    }
    if (!wait_for_dialog("", &unnamed_path)) {
      std::printf("FAIL: unnamed dialog did not appear on accessibility bus\n");
      ++failures;
    } else if (get_role(conn, app_bus, unnamed_path) != kRoleDialog ||
               !get_name(conn, app_bus, unnamed_path).empty() ||
               !get_description(conn, app_bus, unnamed_path).empty() ||
               !path_has_state(conn, app_bus, unnamed_path, kStateModal)) {
      std::printf("FAIL: unnamed dialog role, name, description or modal "
                  "state wrong\n");
      ++failures;
    }
    if (!on_ui([&] {
          if (unnamed_dialog) unnamed_dialog->close();
        })) {
      ++failures;
    }
    wait_for_dialog_gone();
    drain(conn, 100);
    state->log.clear();

    std::string outer_path;
    std::string inner_path;
    kumiko::DialogLayer* outer_dialog = nullptr;
    kumiko::DialogLayer* inner_dialog = nullptr;
    if (!on_ui([&] {
          kumiko::DialogLayer::Options outer_opts;
          outer_opts.panel_size = {240, 120};
          outer_opts.name = "Outer dialog";
          outer_opts.description = "Outer description";
          outer_dialog = kumiko::DialogLayer::show(
              ui.widget->root(), std::make_unique<kumiko::View>(), outer_opts);
          kumiko::DialogLayer::Options inner_opts;
          inner_opts.panel_size = {180, 80};
          inner_opts.name = "Inner dialog";
          inner_opts.description = "Inner description";
          inner_dialog = kumiko::DialogLayer::show(
              ui.widget->root(), std::make_unique<kumiko::View>(), inner_opts);
        })) {
      ++failures;
    }
    if (!wait_for_dialog("Outer dialog", &outer_path) ||
        !wait_for_dialog("Inner dialog", &inner_path)) {
      std::printf("FAIL: nested dialogs did not both appear\n");
      ++failures;
    } else if (get_role(conn, app_bus, outer_path) != kRoleDialog ||
               get_role(conn, app_bus, inner_path) != kRoleDialog ||
               get_description(conn, app_bus, outer_path) !=
                   "Outer description" ||
               get_description(conn, app_bus, inner_path) !=
                   "Inner description" ||
               !path_has_state(conn, app_bus, inner_path, kStateFocused)) {
      std::printf("FAIL: nested dialog roles, descriptions or focus wrong\n");
      ++failures;
    }
    if (!on_ui([&] {
          if (inner_dialog) inner_dialog->close();
          if (outer_dialog) outer_dialog->close();
        })) {
      ++failures;
    }
    wait_for_dialog_gone();
    drain(conn, 100);
    state->log.clear();
  }

  // --- Password state, hidden text, and field names ----------------------
  const std::string password_secret = "Hidden-密碼-42";
  const std::string new_password = "Changed-密碼-99";
  if (!password_path.empty()) {
    if (get_name(conn, app_bus, password_path) != "Password" ||
        get_name(conn, app_bus, name_path) != "Account name" ||
        get_name(conn, app_bus, notes_path) != "Notes placeholder") {
      std::printf("FAIL: field accessible names did not match\n");
      ++failures;
    }
    state->log.clear();
    if (!on_ui([&] { ui.password_field->set_password(true); })) ++failures;
    if (!wait_for(conn, state->log, 10000,
                  [&](const CapturedEvent& e) {
                    return e.path == password_path &&
                           e.member == "PropertyChange" &&
                           e.detail == "accessible-role" &&
                           e.has_variant_uint &&
                           e.variant_uint == kRolePasswordText;
                  })) {
      std::printf("FAIL: password switch sent no accessible-role change\n");
      ++failures;
    }
    const bool got_delete = wait_for(
        conn, state->log, 10000, [&](const CapturedEvent& e) {
          return e.path == password_path && e.member == "TextChanged" &&
                 e.detail == "delete";
        });
    drain(conn, 150);
    if (!got_delete) {
      std::printf("FAIL: password switch sent no text-changed delete\n");
      ++failures;
    }
    if (get_role(conn, app_bus, password_path) != kRolePasswordText ||
        get_role_name(conn, app_bus, password_path) != "password text") {
      std::printf("FAIL: password field role or role name wrong\n");
      ++failures;
    }
    uint32_t cached_role = 0;
    if (!cache_entry_role(conn, app_bus, password_path, &cached_role) ||
        cached_role != kRolePasswordText) {
      std::printf("FAIL: cache did not report password text role\n");
      ++failures;
    }
    if (!path_has_state(conn, app_bus, password_path, kStateSingleLine) ||
        path_has_state(conn, app_bus, password_path, kStateSelectableText)) {
      std::printf("FAIL: password field states wrong\n");
      ++failures;
    }
    int32_t char_count = -1;
    int32_t caret_offset = -1;
    if (get_text_slice(conn, app_bus, password_path, 0, 1000) != "" ||
        !get_property_int32(conn, app_bus, password_path,
                            "org.a11y.atspi.Text", "CharacterCount",
                            &char_count) ||
        char_count != 0 ||
        !get_property_int32(conn, app_bus, password_path,
                            "org.a11y.atspi.Text", "CaretOffset",
                            &caret_offset) ||
        caret_offset != 0) {
      std::printf("FAIL: password text or length exposed through Text\n");
      ++failures;
    }
    for (const CapturedEvent& e : state->log.snapshot()) {
      if ((e.has_text && e.text.find(password_secret) != std::string::npos) ||
          (e.has_variant_text &&
           e.variant_text.find(password_secret) != std::string::npos) ||
          (e.path == password_path && e.member == "TextCaretMoved") ||
          (e.path == password_path && e.member == "TextSelectionChanged")) {
        std::printf("FAIL: password switch event leaked text or selection\n");
        ++failures;
        break;
      }
      if (e.path == password_path && e.member == "TextChanged" &&
          e.detail == "delete" && (!e.has_text || !e.text.empty())) {
        std::printf("FAIL: password delete event carried removed text\n");
        ++failures;
        break;
      }
    }
    state->log.clear();
    DBusMessage* set_reply = call_method(
        conn, app_bus.c_str(), password_path.c_str(),
        "org.a11y.atspi.EditableText", "SetTextContents", true,
        [&](DBusMessageIter* it) {
          const char* value = new_password.c_str();
          dbus_message_iter_append_basic(it, DBUS_TYPE_STRING, &value);
        });
    if (!read_reply_bool(set_reply)) {
      std::printf("FAIL: EditableText.SetTextContents failed on password\n");
      ++failures;
    }
    drain(conn, 250);
    std::string field_text;
    if (!on_ui([&] { field_text = ui.password_field->text(); }) ||
        field_text != new_password) {
      std::printf("FAIL: password SetTextContents did not update field\n");
      ++failures;
    }
    if (get_text_slice(conn, app_bus, password_path, 0, 1000) != "" ||
        get_role(conn, app_bus, password_path) != kRolePasswordText) {
      std::printf("FAIL: password field exposed value after SetTextContents\n");
      ++failures;
    }
    for (const CapturedEvent& e : state->log.snapshot()) {
      if ((e.has_text && e.text.find(new_password) != std::string::npos) ||
          (e.has_variant_text &&
           e.variant_text.find(new_password) != std::string::npos) ||
          (e.path == password_path && e.member == "TextChanged" &&
           e.has_text && !e.text.empty()) ||
          (e.path == password_path &&
           (e.member == "TextCaretMoved" ||
            e.member == "TextSelectionChanged"))) {
        std::printf("FAIL: password edit event leaked text or selection\n");
        ++failures;
        break;
      }
    }
    state->log.clear();
    if (!on_ui([&] { ui.password_field->set_password(false); })) ++failures;
    if (!wait_for(conn, state->log, 10000,
                  [&](const CapturedEvent& e) {
                    return e.path == password_path &&
                           e.member == "PropertyChange" &&
                           e.detail == "accessible-role" &&
                           e.has_variant_uint &&
                           e.variant_uint == kRoleEntry;
                  })) {
      std::printf("FAIL: leaving password mode sent no role change\n");
      ++failures;
    }
    drain(conn, 120);
    if (get_role(conn, app_bus, password_path) != kRoleEntry ||
        get_role_name(conn, app_bus, password_path) != "entry" ||
        get_text_slice(conn, app_bus, password_path, 0, 1000) !=
            new_password) {
      std::printf("FAIL: visible field after password mode wrong\n");
      ++failures;
    }
    state->log.clear();

    if (!on_ui([&] { ui.name_field->set_accessible_name("Renamed account"); }))
      ++failures;
    if (!wait_for(conn, state->log, 10000,
                  [&](const CapturedEvent& e) {
                    return e.path == name_path &&
                           e.member == "PropertyChange" &&
                           e.detail == "accessible-name" &&
                           e.has_variant_text &&
                           e.variant_text == "Renamed account";
                  }) ||
        get_name(conn, app_bus, name_path) != "Renamed account") {
      std::printf("FAIL: TextField accessible name did not update\n");
      ++failures;
    }
    drain(conn, 120);
    state->log.clear();
    if (!on_ui([&] {
          ui.notes_area->set_accessible_name("Message notes");
        }))
      ++failures;
    if (!wait_for(conn, state->log, 10000,
                  [&](const CapturedEvent& e) {
                    return e.path == notes_path &&
                           e.member == "PropertyChange" &&
                           e.detail == "accessible-name" &&
                           e.has_variant_text &&
                           e.variant_text == "Message notes";
                  }) ||
        get_name(conn, app_bus, notes_path) != "Message notes") {
      std::printf("FAIL: TextArea accessible name did not update\n");
      ++failures;
    }
    drain(conn, 120);
    state->log.clear();
    if (!on_ui([&] {
          ui.notes_area->set_placeholder("Other notes");
        }))
      ++failures;
    drain(conn, 250);
    if (has_event(state->log, notes_path, "PropertyChange",
                  "accessible-name") ||
        get_name(conn, app_bus, notes_path) != "Message notes") {
      std::printf("FAIL: placeholder change below set name notified\n");
      ++failures;
    }
    state->log.clear();
    if (!on_ui([&] { ui.notes_area->set_accessible_name(""); })) ++failures;
    if (!wait_for(conn, state->log, 10000,
                  [&](const CapturedEvent& e) {
                    return e.path == notes_path &&
                           e.member == "PropertyChange" &&
                           e.detail == "accessible-name" &&
                           e.has_variant_text &&
                           e.variant_text == "Other notes";
                  }) ||
        get_name(conn, app_bus, notes_path) != "Other notes") {
      std::printf("FAIL: clearing accessible name did not restore "
                  "placeholder\n");
      ++failures;
    }
    drain(conn, 120);
    state->log.clear();
  }

  // A window title change updates the frame name once and announces it once.
  if (!main_path.empty()) {
    const std::string new_title = "Документ 42";
    state->log.clear();
    if (!on_ui([&] { ui.widget->window()->set_title(new_title); })) {
      ++failures;
    }
    if (!wait_for(conn, state->log, 10000,
                  [&](const CapturedEvent& e) {
                    return e.path == main_path &&
                           e.member == "PropertyChange" &&
                           e.detail == "accessible-name" &&
                           e.has_variant_text &&
                           e.variant_text == new_title;
                  }) ||
        get_name(conn, app_bus, main_path) != new_title) {
      std::printf("FAIL: window title did not update frame name\n");
      ++failures;
    }
    drain(conn, 150);
    size_t title_events = 0;
    for (const CapturedEvent& e : state->log.snapshot()) {
      if (e.path == main_path && e.member == "PropertyChange" &&
          e.detail == "accessible-name")
        ++title_events;
    }
    if (title_events != 1) {
      std::printf("FAIL: window title sent %zu name changes, expected 1\n",
                  title_events);
      ++failures;
    }
    state->log.clear();
    if (!on_ui([&] { ui.widget->window()->set_title(new_title); })) {
      ++failures;
    }
    drain(conn, 150);
    if (has_event(state->log, main_path, "PropertyChange",
                  "accessible-name") ||
        get_name(conn, app_bus, main_path) != new_title) {
      std::printf("FAIL: repeated window title announced again\n");
      ++failures;
    }
  }

  if (!on_ui([&] { ui.field->set_text("Before"); })) ++failures;
  drain(conn, 250);
  state->log.clear();
  if (!on_ui([&] {
        kumiko::post_to_ui([&] { ui.widget->window()->set_title("Edited"); });
        ui.field->set_text("Before and after");
      }))
    ++failures;
  if (!wait_for(conn, state->log, 2000, [&](const CapturedEvent& e) {
        return e.member == "TextChanged";
      })) {
    std::printf("FAIL: title change swallowed a text change\n");
    ++failures;
  }

  dbus_connection_close(conn);
  dbus_connection_unref(conn);
  if (failures == 0) std::printf("atspi runtime: all checks passed\n");
  return failures == 0 ? 0 : 1;
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
#if defined(KUMIKOKIT_TEST_WAYLAND)
  unsetenv("WAYLAND_DISPLAY");
  if (!wayland_test_server::start()) {
    std::printf("FAIL: Wayland test server did not start\n");
    return 1;
  }
#endif
  Ui ui;
  if (!build_ui(&ui)) {
    std::printf("no display, skipped\n");
    return kSkipped;
  }
  if (!g_focus.init()) {
    std::printf("FAIL: focus controller did not start\n");
    return 1;
  }
  TestState state;
  int client_rc = 1;
  std::thread client([&] {
    client_rc = run_client(&state, ui);
    kumiko::post_to_ui([] { kumiko::quit(); });
  });
  kumiko::run();
  client.join();
  return client_rc;
}
