// X11 IME integration test over a private D-Bus session with a fake IBus
// service. Requires DISPLAY; exits 77 when no display is available.
// The first argument "plain" runs the no-IBus key regression mode.
//
// Covers plain keys unchanged with no active IM target, preedit without
// commit, consumed keys not inserted twice, exact UTF-8 commit once with
// preedit cleared, caret location updates and focus-out cancellation.

#include <xcb/xcb.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <dbus/dbus.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/ime.h"
#include "kumikokit/window.h"

namespace {

constexpr int kSkipped = 77;

struct TestField final : kumiko::IMETarget {
  int begins = 0;
  int updates = 0;
  int commits = 0;
  int cancels = 0;
  bool composing = false;
  bool password = false;
  std::string text;
  std::string preedit;
  size_t caret = 0;

  void ime_composition_begin() override {
    ++begins;
    composing = true;
  }
  void ime_composition_update(
      const kumiko::IMEComposition& comp) override {
    ++updates;
    composing = true;
    preedit = comp.text;
    caret = comp.caret;
  }
  void ime_composition_commit(std::string_view utf8) override {
    ++commits;
    composing = false;
    preedit.clear();
    text.append(utf8);
  }
  void ime_composition_cancel() override {
    ++cancels;
    composing = false;
    preedit.clear();
  }
  bool ime_composing() const override { return composing; }
  const kumiko::IMEComposition& ime_composition() const override {
    static const kumiko::IMEComposition empty;
    return empty;
  }
  kumiko::Rect ime_caret_rect() const override {
    if (composing) return {18.0f, 8.0f, 1.0f, 20.0f};
    return {6.0f, 4.0f, 1.0f, 18.0f};
  }
  bool ime_is_password() const override { return password; }
};

struct TestDelegate final : public kumiko::WindowDelegate {
  TestField field;
  bool target_enabled = false;
  std::vector<std::string> keys;

  void on_paint(kumiko::Canvas&) override {}
  void on_key(const kumiko::KeyEvent& e) override {
    if (e.kind == kumiko::KeyKind::Char) {
      keys.push_back("char:" + std::string(1, static_cast<char>(e.ch)));
    } else {
      keys.push_back(std::string(e.kind == kumiko::KeyKind::Down ? "down:"
                                                                 : "up:") +
                      std::to_string(e.vk));
    }
  }
  kumiko::IMETarget* ime_target() override {
    return target_enabled ? &field : nullptr;
  }
};

struct FakeIbus {
  struct KeyCall {
    uint32_t keyval = 0;
    uint32_t keycode = 0;
    uint32_t state = 0;
  };
  struct CursorCall {
    int32_t x = 0, y = 0, w = 0, h = 0;
  };

  DBusConnection* conn = nullptr;
  DBusObjectPathVTable root_table{};
  DBusObjectPathVTable context_table{};
  std::string context_path = "/org/freedesktop/IBus/InputContext_1";
  std::string client_sender;
  DBusMessage* pending_key_call = nullptr;
  int create_count = 0;
  uint32_t caps = 0;
  int focus_in_count = 0;
  int focus_out_count = 0;
  int reset_count = 0;
  std::vector<KeyCall> keys;
  std::vector<CursorCall> cursors;
  bool broken = false;
  bool client_commit_preedit = false;
  bool refuse_client_commit_preedit = false;
  bool hold_reset_reply = false;
  int commit_preedit_set_count = 0;
  bool preedit_visible = false;
  uint32_t preedit_mode = 0;
  std::string preedit_text;

  bool finish_init() {
    dbus_connection_set_exit_on_disconnect(conn, FALSE);
    DBusError err;
    dbus_error_init(&err);
    const int owner = dbus_bus_request_name(
        conn, "org.freedesktop.IBus", DBUS_NAME_FLAG_DO_NOT_QUEUE, &err);
    if (owner != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
      if (dbus_error_is_set(&err)) dbus_error_free(&err);
      return false;
    }
    root_table.message_function = &FakeIbus::root_message;
    context_table.message_function = &FakeIbus::context_message;
    if (!dbus_connection_register_object_path(
            conn, "/org/freedesktop/IBus", &root_table, this) ||
        !dbus_connection_register_object_path(conn, context_path.c_str(),
                                              &context_table, this)) {
      return false;
    }
    return true;
  }

  bool init() {
    DBusError err;
    dbus_error_init(&err);
    conn = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
    if (!conn) {
      if (dbus_error_is_set(&err)) dbus_error_free(&err);
      return false;
    }
    return finish_init();
  }

  bool init_at(const std::string& address) {
    DBusError err;
    dbus_error_init(&err);
    conn = dbus_connection_open_private(address.c_str(), &err);
    if (!conn) {
      if (dbus_error_is_set(&err)) dbus_error_free(&err);
      return false;
    }
    dbus_connection_set_exit_on_disconnect(conn, FALSE);
    if (!dbus_bus_register(conn, &err)) {
      if (dbus_error_is_set(&err)) dbus_error_free(&err);
      dbus_connection_close(conn);
      dbus_connection_unref(conn);
      conn = nullptr;
      return false;
    }
    return finish_init();
  }

  ~FakeIbus() {
    if (pending_key_call) dbus_message_unref(pending_key_call);
    if (conn) {
      dbus_connection_close(conn);
      dbus_connection_unref(conn);
    }
  }

  void send(DBusMessage* msg) {
    if (!msg) return;
    if (!dbus_connection_send(conn, msg, nullptr)) broken = true;
    dbus_message_unref(msg);
  }

  void send_return(DBusMessage* call) {
    if (!call || dbus_message_get_no_reply(call)) return;
    send(dbus_message_new_method_return(call));
  }

  void send_error(DBusMessage* call, const char* name, const char* message) {
    if (!call || dbus_message_get_no_reply(call)) return;
    send(dbus_message_new_error(call, name, message));
  }

  void clear_preedit() {
    preedit_visible = false;
    preedit_mode = 0;
    preedit_text.clear();
  }

  void maybe_commit_on_end() {
    if (!client_commit_preedit && preedit_visible && preedit_mode == 1 &&
        !preedit_text.empty())
      send_commit_signal(preedit_text);
    clear_preedit();
  }

  void send_commit_signal(const std::string& text) {
    DBusMessage* msg = dbus_message_new_signal(
        context_path.c_str(), "org.freedesktop.IBus.InputContext",
        "CommitText");
    if (!msg) return;
    if (!client_sender.empty())
      dbus_message_set_destination(msg, client_sender.c_str());
    DBusMessageIter it;
    dbus_message_iter_init_append(msg, &it);
    append_ibus_text(&it, text);
    send(msg);
  }

  void dispatch() {
    if (!conn) return;
    if (!dbus_connection_read_write(conn, 0)) {
      broken = true;
      return;
    }
    while (dbus_connection_get_dispatch_status(conn) ==
           DBUS_DISPATCH_DATA_REMAINS) {
      if (dbus_connection_dispatch(conn) == DBUS_DISPATCH_NEED_MEMORY) break;
    }
  }

  static DBusHandlerResult root_message(DBusConnection*, DBusMessage* msg,
                                        void* data) {
    return static_cast<FakeIbus*>(data)->handle_root(msg);
  }

  static DBusHandlerResult context_message(DBusConnection*, DBusMessage* msg,
                                           void* data) {
    return static_cast<FakeIbus*>(data)->handle_context(msg);
  }

  DBusHandlerResult handle_root(DBusMessage* msg) {
    if (dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_METHOD_CALL)
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    const char* member = dbus_message_get_member(msg);
    if (member && std::strcmp(member, "CreateInputContext") == 0) {
      ++create_count;
      const char* sender = dbus_message_get_sender(msg);
      if (sender) client_sender = sender;
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      const char* path = context_path.c_str();
      dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &path);
      send(reply);
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  }

  DBusHandlerResult handle_context(DBusMessage* msg) {
    if (dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_METHOD_CALL)
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    const char* member = dbus_message_get_member(msg);
    const char* iface = dbus_message_get_interface(msg);
    if (!member) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    if (iface &&
        std::strcmp(iface, "org.freedesktop.DBus.Properties") == 0 &&
        std::strcmp(member, "Set") == 0) {
      DBusMessageIter it, var, st;
      const char* prop_iface = nullptr;
      const char* prop_name = nullptr;
      bool value = false;
      bool parsed = false;
      if (dbus_message_iter_init(msg, &it) &&
          dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
        dbus_message_iter_get_basic(&it, &prop_iface);
        if (dbus_message_iter_next(&it) &&
            dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
          dbus_message_iter_get_basic(&it, &prop_name);
          if (dbus_message_iter_next(&it) &&
              dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_VARIANT) {
            dbus_message_iter_recurse(&it, &var);
            if (dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_STRUCT) {
              dbus_message_iter_recurse(&var, &st);
              if (dbus_message_iter_get_arg_type(&st) == DBUS_TYPE_BOOLEAN) {
                dbus_bool_t b = FALSE;
                dbus_message_iter_get_basic(&st, &b);
                value = b != FALSE;
                parsed = true;
              }
            }
          }
        }
      }
      if (!parsed || !prop_iface || !prop_name ||
          std::strcmp(prop_iface, "org.freedesktop.IBus.InputContext") != 0 ||
          std::strcmp(prop_name, "ClientCommitPreedit") != 0) {
        send_error(msg, "org.freedesktop.DBus.Error.UnknownProperty",
                   "unknown property");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      ++commit_preedit_set_count;
      if (refuse_client_commit_preedit) {
        send_error(msg, "org.freedesktop.DBus.Error.UnknownMethod",
                   "property not supported");
      } else {
        client_commit_preedit = value;
        send_return(msg);
      }
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (std::strcmp(member, "SetCapabilities") == 0) {
      uint32_t value = 0;
      if (dbus_message_get_args(msg, nullptr, DBUS_TYPE_UINT32, &value,
                                DBUS_TYPE_INVALID))
        caps = value;
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (std::strcmp(member, "FocusIn") == 0) {
      ++focus_in_count;
      send_return(msg);
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (std::strcmp(member, "FocusOut") == 0) {
      ++focus_out_count;
      maybe_commit_on_end();
      send_return(msg);
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (std::strcmp(member, "Reset") == 0) {
      ++reset_count;
      if (!hold_reset_reply) {
        maybe_commit_on_end();
        send_return(msg);
      }
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (std::strcmp(member, "SetCursorLocation") == 0) {
      int32_t x = 0, y = 0, w = 0, h = 0;
      if (dbus_message_get_args(msg, nullptr, DBUS_TYPE_INT32, &x,
                                DBUS_TYPE_INT32, &y, DBUS_TYPE_INT32, &w,
                                DBUS_TYPE_INT32, &h, DBUS_TYPE_INVALID))
        cursors.push_back({x, y, w, h});
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (std::strcmp(member, "ProcessKeyEvent") == 0) {
      KeyCall call;
      if (dbus_message_get_args(msg, nullptr, DBUS_TYPE_UINT32, &call.keyval,
                                DBUS_TYPE_UINT32, &call.keycode,
                                DBUS_TYPE_UINT32, &call.state,
                                DBUS_TYPE_INVALID))
        keys.push_back(call);
      if (pending_key_call) dbus_message_unref(pending_key_call);
      pending_key_call = dbus_message_ref(msg);
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    return DBUS_HANDLER_RESULT_HANDLED;
  }

  static void append_ibus_text(DBusMessageIter* it, const std::string& text) {
    DBusMessageIter var, st, dict, attrs_var;
    dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "(sa{sv}sv)",
                                     &var);
    dbus_message_iter_open_container(&var, DBUS_TYPE_STRUCT, nullptr, &st);
    const char* type_name = "IBusText";
    dbus_message_iter_append_basic(&st, DBUS_TYPE_STRING, &type_name);
    dbus_message_iter_open_container(&st, DBUS_TYPE_ARRAY, "{sv}", &dict);
    dbus_message_iter_close_container(&st, &dict);
    const char* value = text.c_str();
    dbus_message_iter_append_basic(&st, DBUS_TYPE_STRING, &value);
    const char* attrs_name = "s";
    dbus_message_iter_open_container(&st, DBUS_TYPE_VARIANT, attrs_name,
                                     &attrs_var);
    const char* attrs_value = "";
    dbus_message_iter_append_basic(&attrs_var, DBUS_TYPE_STRING,
                                   &attrs_value);
    dbus_message_iter_close_container(&st, &attrs_var);
    dbus_message_iter_close_container(&var, &st);
    dbus_message_iter_close_container(it, &var);
  }

  void emit_preedit(const std::string& text, uint32_t cursor, bool visible) {
    DBusMessage* msg = dbus_message_new_signal(
        context_path.c_str(), "org.freedesktop.IBus.InputContext",
        "UpdatePreeditText");
    if (!msg) return;
    if (!client_sender.empty())
      dbus_message_set_destination(msg, client_sender.c_str());
    DBusMessageIter it;
    dbus_message_iter_init_append(msg, &it);
    append_ibus_text(&it, text);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &cursor);
    dbus_bool_t vis = visible ? TRUE : FALSE;
    dbus_message_iter_append_basic(&it, DBUS_TYPE_BOOLEAN, &vis);
    preedit_visible = visible && !text.empty();
    preedit_mode = 0;
    preedit_text = preedit_visible ? text : "";
    send(msg);
  }

  void emit_preedit_with_mode(const std::string& text, uint32_t cursor,
                              bool visible, uint32_t mode) {
    DBusMessage* msg = dbus_message_new_signal(
        context_path.c_str(), "org.freedesktop.IBus.InputContext",
        "UpdatePreeditTextWithMode");
    if (!msg) return;
    if (!client_sender.empty())
      dbus_message_set_destination(msg, client_sender.c_str());
    DBusMessageIter it;
    dbus_message_iter_init_append(msg, &it);
    append_ibus_text(&it, text);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &cursor);
    dbus_bool_t vis = visible ? TRUE : FALSE;
    dbus_message_iter_append_basic(&it, DBUS_TYPE_BOOLEAN, &vis);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &mode);
    preedit_visible = visible && !text.empty();
    preedit_mode = mode;
    preedit_text = preedit_visible ? text : "";
    send(msg);
  }

  void emit_hide_preedit() {
    clear_preedit();
    DBusMessage* msg = dbus_message_new_signal(
        context_path.c_str(), "org.freedesktop.IBus.InputContext",
        "HidePreeditText");
    if (!msg) return;
    if (!client_sender.empty())
      dbus_message_set_destination(msg, client_sender.c_str());
    send(msg);
  }

  void emit_commit(const std::string& text) {
    clear_preedit();
    send_commit_signal(text);
  }

  void emit_forward_key(uint32_t keyval, uint32_t keycode, uint32_t state) {
    DBusMessage* msg = dbus_message_new_signal(
        context_path.c_str(), "org.freedesktop.IBus.InputContext",
        "ForwardKeyEvent");
    if (!msg) return;
    if (!client_sender.empty())
      dbus_message_set_destination(msg, client_sender.c_str());
    dbus_message_append_args(msg, DBUS_TYPE_UINT32, &keyval, DBUS_TYPE_UINT32,
                             &keycode, DBUS_TYPE_UINT32, &state,
                             DBUS_TYPE_INVALID);
    send(msg);
  }

  void reply_key(bool handled) {
    if (!pending_key_call) return;
    DBusMessage* reply = dbus_message_new_method_return(pending_key_call);
    dbus_message_unref(pending_key_call);
    pending_key_call = nullptr;
    DBusMessageIter it;
    dbus_message_iter_init_append(reply, &it);
    dbus_bool_t value = handled ? TRUE : FALSE;
    dbus_message_iter_append_basic(&it, DBUS_TYPE_BOOLEAN, &value);
    send(reply);
  }
};

xcb_keycode_t find_keycode(xcb_connection_t* conn, xkb_keysym_t sym) {
  const xcb_setup_t* setup = xcb_get_setup(conn);
  const int count = setup->max_keycode - setup->min_keycode + 1;
  xcb_get_keyboard_mapping_cookie_t ck = xcb_get_keyboard_mapping(
      conn, setup->min_keycode, static_cast<uint8_t>(count));
  xcb_get_keyboard_mapping_reply_t* reply =
      xcb_get_keyboard_mapping_reply(conn, ck, nullptr);
  if (!reply) return 0;
  const xcb_keysym_t* keys = xcb_get_keyboard_mapping_keysyms(reply);
  xcb_keycode_t found = 0;
  for (int i = 0; i < count && !found; ++i) {
    for (int c = 0; c < reply->keysyms_per_keycode; ++c) {
      if (keys[i * reply->keysyms_per_keycode + c] == sym) {
        found = static_cast<xcb_keycode_t>(setup->min_keycode + i);
        break;
      }
    }
  }
  free(reply);
  return found;
}

struct Test {
  explicit Test(bool plain) : plain_(plain) {}

  ~Test() {
    if (timer_) kumiko::cancel_timer(timer_);
    if (window_) window_->close();
    window_.reset();
    if (xconn_) xcb_disconnect(xconn_);
    if (!plain_tmp_.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(plain_tmp_, ec);
    }
  }

  bool start();
  void tick();
  void finish() {
    if (timer_) {
      kumiko::cancel_timer(timer_);
      timer_ = 0;
    }
    kumiko::quit();
  }
  void check(bool cond, const char* what) {
    if (cond) {
      std::printf("PASS: %s\n", what);
    } else {
      std::printf("FAIL: %s\n", what);
      ++failures_;
    }
  }
  void send_key(xcb_keycode_t kc, bool press);
  void send_focus_out();

  bool plain_ = false;
  FakeIbus fake_;
  TestDelegate delegate_;
  std::unique_ptr<kumiko::Window> window_;
  xcb_connection_t* xconn_ = nullptr;
  xcb_window_t root_ = 0;
  xcb_keycode_t key_a_ = 0, key_b_ = 0, key_c_ = 0;
  kumiko::TimerId timer_ = 0;
  int stage_ = 0;
  int stage_ticks_ = 0;
  int total_ticks_ = 0;
  int failures_ = 0;
  std::chrono::steady_clock::time_point started_;
  bool stage_done_ = false;
  std::string plain_tmp_;
};

bool Test::start() {
  if (!std::getenv("DISPLAY")) {
    std::printf("no display, skipped\n");
    return false;
  }
  const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!bus || !*bus) {
    std::printf("no session bus, skipped\n");
    return false;
  }
  if (!plain_) {
    dbus_threads_init_default();
    if (!fake_.init()) {
      std::printf("fake IBus service setup failed\n");
      ++failures_;
      return false;
    }
    setenv("IBUS_ADDRESS", bus, 1);
  } else {
    unsetenv("IBUS_ADDRESS");
    unsetenv("IBUS_ADDRESS_FILE");
    const char* tmp = std::getenv("TMPDIR");
    std::filesystem::path base =
        (tmp && *tmp) ? std::filesystem::path(tmp)
                      : std::filesystem::temp_directory_path();
    std::error_code ec;
    std::filesystem::create_directories(base, ec);
    const std::string tmpl = (base / "kk-xcb-plain-XXXXXX").string();
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    if (char* made = mkdtemp(buf.data())) {
      setenv("XDG_CONFIG_HOME", made, 1);
      plain_tmp_ = made;
    }
  }

  xconn_ = xcb_connect(nullptr, nullptr);
  if (!xconn_ || xcb_connection_has_error(xconn_)) {
    std::printf("no display, skipped\n");
    return false;
  }
  const xcb_setup_t* setup = xcb_get_setup(xconn_);
  xcb_screen_iterator_t it = xcb_setup_roots_iterator(setup);
  if (!it.rem) return false;
  root_ = it.data->root;
  key_a_ = find_keycode(xconn_, XKB_KEY_a);
  key_b_ = find_keycode(xconn_, XKB_KEY_b);
  key_c_ = find_keycode(xconn_, XKB_KEY_c);

  delegate_.target_enabled = plain_;
  kumiko::WindowDesc desc;
  desc.title = "kk xcb ibus test";
  desc.width = 320;
  desc.height = 200;
  window_ = kumiko::Window::create(desc, delegate_);
  if (!window_) {
    std::printf("no display, skipped\n");
    return false;
  }
  window_->show();
  const uint32_t position[2] = {120, 80};
  xcb_configure_window(xconn_,
                       static_cast<xcb_window_t>(window_->native_handle()),
                       XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y, position);
  xcb_set_input_focus(xconn_, XCB_INPUT_FOCUS_PARENT,
                      static_cast<xcb_window_t>(window_->native_handle()),
                      XCB_CURRENT_TIME);
  xcb_flush(xconn_);
  started_ = std::chrono::steady_clock::now();
  timer_ = kumiko::set_timer(
      std::chrono::milliseconds(10), [this] { tick(); }, true);
  return true;
}

void Test::send_key(xcb_keycode_t kc, bool press) {
  if (!kc) return;
  xcb_key_press_event_t ev{};
  ev.response_type = press ? XCB_KEY_PRESS : XCB_KEY_RELEASE;
  ev.detail = kc;
  ev.event = static_cast<xcb_window_t>(window_->native_handle());
  ev.root = root_;
  ev.time = XCB_CURRENT_TIME;
  ev.state = 0;
  ev.same_screen = 1;
  xcb_send_event(xconn_, 0,
                 static_cast<xcb_window_t>(window_->native_handle()),
                 press ? XCB_EVENT_MASK_KEY_PRESS : XCB_EVENT_MASK_KEY_RELEASE,
                 reinterpret_cast<const char*>(&ev));
  xcb_flush(xconn_);
}

void Test::send_focus_out() {
  xcb_set_input_focus(xconn_, XCB_INPUT_FOCUS_NONE, XCB_NONE,
                      XCB_CURRENT_TIME);
  xcb_flush(xconn_);
}

void Test::tick() {
  if (!plain_) fake_.dispatch();
  ++total_ticks_;
  if (++stage_ticks_ > 500) {
    check(false, "test timed out waiting for the next stage");
    finish();
    return;
  }
  if (std::chrono::steady_clock::now() - started_ > std::chrono::seconds(15)) {
    check(false, "test timed out overall");
    finish();
    return;
  }

  if (plain_) {
    if (stage_ == 0 && total_ticks_ > 20) {
      send_key(key_a_, true);
      send_key(key_a_, false);
      stage_ = 1;
      stage_ticks_ = 0;
      return;
    }
    if (stage_ == 1 && delegate_.keys.size() >= 3) {
      check(delegate_.keys ==
                std::vector<std::string>{"down:65", "char:a", "up:65"},
            "plain key input unchanged without an input method");
      finish();
    }
    return;
  }

  switch (stage_) {
    case 0:
      if (fake_.create_count >= 1 && fake_.caps == (1u | 8u)) {
        check(fake_.focus_in_count == 0,
              "no IM focus while no IMETarget is focused");
        send_key(key_a_, true);
        send_key(key_a_, false);
        stage_ = 1;
        stage_ticks_ = 0;
      }
      break;
    case 1:
      if (delegate_.keys.size() >= 3) {
        check(delegate_.keys ==
                  std::vector<std::string>{"down:65", "char:a", "up:65"},
              "plain key input unchanged while IBus has no IM target");
        check(fake_.keys.empty() && fake_.focus_in_count == 0,
              "keys bypass IBus when no IM target is focused");
        delegate_.target_enabled = true;
        stage_ = 2;
        stage_ticks_ = 0;
      }
      break;
    case 2:
      if (fake_.focus_in_count >= 1 && !fake_.cursors.empty()) {
        check(true, "IBus receives FocusIn and cursor location");
        check(fake_.caps == (1u | 8u),
              "IBus capabilities include focus and preedit");
        send_key(key_a_, true);
        stage_ = 3;
        stage_ticks_ = 0;
      }
      break;
    case 3:
      if (fake_.keys.size() >= 1) {
        check(fake_.keys[0].keyval == XKB_KEY_a,
              "ProcessKeyEvent receives the keysym");
        check(fake_.keys[0].keycode ==
                  static_cast<uint32_t>(key_a_ >= 8 ? key_a_ - 8 : key_a_),
              "ProcessKeyEvent receives evdev keycode");
        fake_.emit_preedit("ni", 2, true);
        fake_.reply_key(true);
        stage_ = 4;
        stage_ticks_ = 0;
      }
      break;
    case 4:
      if (delegate_.field.updates >= 1) {
        check(delegate_.field.composing && delegate_.field.begins >= 1,
              "preedit begins and updates composition");
        check(delegate_.field.preedit == "ni" && delegate_.field.caret == 2,
              "preedit text and caret position reach IMETarget");
        check(delegate_.field.text.empty() && delegate_.field.commits == 0,
              "preedit does not commit widget text");
        check(delegate_.keys.size() == 3,
              "key consumed by preedit is not inserted twice");
        stage_ = 5;
        stage_ticks_ = 0;
      }
      break;
    case 5:
      if (fake_.cursors.size() >= 2) {
        const FakeIbus::CursorCall& c = fake_.cursors.back();
        xcb_translate_coordinates_cookie_t ck = xcb_translate_coordinates(
            xconn_, static_cast<xcb_window_t>(window_->native_handle()),
            root_, 0, 0);
        xcb_translate_coordinates_reply_t* origin =
            xcb_translate_coordinates_reply(xconn_, ck, nullptr);
        const int origin_x = origin ? origin->dst_x : 0;
        const int origin_y = origin ? origin->dst_y : 0;
        free(origin);
        check(c.x == origin_x + 18 && c.y == origin_y + 8 && c.w == 1 &&
                  c.h == 20,
              "caret location updates for preedit");
        send_key(key_b_, true);
        stage_ = 6;
        stage_ticks_ = 0;
      }
      break;
    case 6:
      if (fake_.keys.size() >= 2) {
        check(fake_.keys[1].keyval == XKB_KEY_b,
              "second key reaches ProcessKeyEvent in order");
        fake_.emit_commit("\xE3\x81\xAB");  // U+306B, HIRAGANA NI
        fake_.emit_hide_preedit();
        fake_.reply_key(true);
        stage_ = 7;
        stage_ticks_ = 0;
      }
      break;
    case 7:
      if (delegate_.field.commits >= 1) {
        check(delegate_.field.text == "\xE3\x81\xAB" &&
                  delegate_.field.commits == 1,
              "commit delivers exact UTF-8 once");
        check(!delegate_.field.composing && delegate_.field.preedit.empty(),
              "commit clears preedit");
        check(delegate_.keys.size() == 3,
              "committed key is not inserted twice as literal input");
        send_key(key_c_, true);
        stage_ = 8;
        stage_ticks_ = 0;
      }
      break;
    case 8:
      if (fake_.keys.size() >= 3) {
        fake_.emit_preedit("ka", 1, true);
        fake_.reply_key(true);
        stage_ = 9;
        stage_ticks_ = 0;
      }
      break;
    case 9:
      if (delegate_.field.composing &&
          delegate_.field.preedit == "ka" && delegate_.field.caret == 1) {
        send_focus_out();
        stage_ = 10;
        stage_ticks_ = 0;
      }
      break;
    case 10:
      if (fake_.focus_out_count >= 1) {
        check(delegate_.field.cancels >= 1 && !delegate_.field.composing &&
                  delegate_.field.preedit.empty(),
              "focus out cancels and clears composition");
        check(delegate_.field.text == "\xE3\x81\xAB" &&
                  delegate_.field.commits == 1,
              "focus out does not commit pending preedit");
        check(fake_.reset_count >= 1,
              "focus out resets IBus context");
        finish();
        stage_ = 11;
      }
      break;
    default:
      break;
  }
}

}  // namespace

int main(int argc, char** argv) {
  const bool plain = argc > 1 && std::strcmp(argv[1], "plain") == 0;
  auto test = std::make_unique<Test>(plain);
  if (!test->start()) {
    const int rc = test->failures_ ? 1 : kSkipped;
    return rc;
  }
  kumiko::run();
  std::printf("RESULT: %s\n", test->failures_ ? "FAIL" : "OK");
  return test->failures_ ? 1 : 0;
}
