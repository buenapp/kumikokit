#include "ibus_ime.h"

#include <algorithm>
#include <deque>
#include <map>
#include <utility>

#if defined(KUMIKOKIT_HAVE_IBUS)

#include <dbus/dbus.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <fstream>
#include <string>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/inotify.h>
#else
#include <sys/event.h>
#endif

#include "kumikokit/app.h"

namespace kumiko::platform::ibus {

namespace {

void close_connection(DBusConnection* connection) {
  if (!connection) return;
  dbus_connection_close(connection);
  dbus_connection_unref(connection);
}

constexpr const char* kService = "org.freedesktop.IBus";
constexpr const char* kPath = "/org/freedesktop/IBus";
constexpr const char* kInterface = "org.freedesktop.IBus";
constexpr const char* kInputInterface = "org.freedesktop.IBus.InputContext";
constexpr uint32_t kCapabilities = 1u | 8u;  // PREEDIT_TEXT | FOCUS

std::string env_value(const char* name) {
  const char* value = std::getenv(name);
  return value ? value : "";
}

std::string default_address_file_path() {
  std::string host = "unix";
  std::string display_number;
  const std::string wayland = env_value("WAYLAND_DISPLAY");
  if (!wayland.empty()) {
    display_number = wayland;
  } else {
    std::string display = env_value("DISPLAY");
    if (display.empty()) display = ":0.0";
    const size_t colon = display.find(':');
    if (colon == std::string::npos) return {};
    host = display.substr(0, colon);
    if (host.empty()) host = "unix";
    std::string tail = display.substr(colon + 1);
    const size_t dot = tail.find('.');
    if (dot != std::string::npos) tail.resize(dot);
    display_number = tail;
  }

  DBusError err;
  dbus_error_init(&err);
  char* machine_id = dbus_try_get_local_machine_id(&err);
  if (!machine_id) {
    if (dbus_error_is_set(&err)) dbus_error_free(&err);
    return {};
  }
  std::string config;
  const std::string xdg = env_value("XDG_CONFIG_HOME");
  if (!xdg.empty()) {
    config = xdg;
  } else {
    const std::string home = env_value("HOME");
    if (home.empty()) {
      dbus_free(machine_id);
      return {};
    }
    config = home + "/.config";
  }
  std::string path = config + "/ibus/bus/" + machine_id + "-" + host + "-" +
                     display_number;
  dbus_free(machine_id);
  return path;
}

std::string address_file_path() {
  if (!env_value("IBUS_ADDRESS").empty()) return {};
  const std::string configured = env_value("IBUS_ADDRESS_FILE");
  if (!configured.empty()) return configured;
  return default_address_file_path();
}

std::string resolve_address() {
  const std::string direct = env_value("IBUS_ADDRESS");
  if (!direct.empty()) return direct;

  const std::string path = address_file_path();
  if (path.empty()) return {};
  std::ifstream in(path);
  if (!in) return {};
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.rfind("IBUS_ADDRESS=", 0) == 0)
      return line.substr(sizeof("IBUS_ADDRESS=") - 1);
  }
  return {};
}

std::string parent_directory(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  if (slash == std::string::npos) return ".";
  if (slash == 0) return "/";
  return path.substr(0, slash);
}

std::string existing_directory(const std::string& path) {
  std::string dir = parent_directory(path);
  while (!dir.empty()) {
    struct stat st {};
    if (stat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) return dir;
    const std::string up = parent_directory(dir);
    if (up == dir) break;
    dir = up;
  }
  return {};
}

// Watches the IBus address file and its nearest existing ancestor directory
// with kqueue vnodes or inotify so reconnect is event-driven, never polled.
class AddressWatcher {
 public:
  AddressWatcher() = default;
  AddressWatcher(const AddressWatcher&) = delete;
  AddressWatcher& operator=(const AddressWatcher&) = delete;
  ~AddressWatcher() { close(); }

  bool start(const std::string& path) {
    close();
    if (path.empty()) return false;
#if defined(__linux__)
    fd_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
#else
    fd_ = kqueue();
#endif
    if (fd_ < 0) return false;
#if !defined(__linux__)
    fcntl(fd_, F_SETFD, FD_CLOEXEC);
#endif
    path_ = path;
    refresh();
    return true;
  }

  int fd() const { return fd_; }

  void close() {
    if (fd_ >= 0) {
#if defined(__linux__)
      if (wd_dir_ >= 0) inotify_rm_watch(fd_, wd_dir_);
      if (wd_file_ >= 0) inotify_rm_watch(fd_, wd_file_);
      wd_dir_ = wd_file_ = -1;
#else
      close_watched_fds();
#endif
      ::close(fd_);
      fd_ = -1;
    }
    path_.clear();
  }

  // Reads queued events; re-arms on current paths when anything meaningful
  // happened. Returns true when callers should re-resolve the address.
  bool drain() {
    if (fd_ < 0) return false;
    bool any = false;
#if defined(__linux__)
    alignas(struct inotify_event) char buf[4096];
    for (;;) {
      const ssize_t n = ::read(fd_, buf, sizeof(buf));
      if (n > 0) {
        size_t off = 0;
        while (off + sizeof(struct inotify_event) <= static_cast<size_t>(n)) {
          auto* ev = reinterpret_cast<struct inotify_event*>(buf + off);
          const uint32_t mask = ev->mask;
          if (mask & (IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO |
                      IN_CLOSE_WRITE | IN_MODIFY | IN_ATTRIB |
                      IN_DELETE_SELF | IN_MOVE_SELF | IN_Q_OVERFLOW))
            any = true;
          off += sizeof(struct inotify_event) + ev->len;
        }
        continue;
      }
      if (n < 0 && errno == EINTR) continue;
      break;
    }
#else
    for (;;) {
      struct kevent events[8];
      struct timespec timeout{};
      const int n = kevent(fd_, nullptr, 0, events, 8, &timeout);
      if (n > 0) {
        any = true;
        continue;
      }
      if (n < 0 && errno == EINTR) continue;
      break;
    }
#endif
    if (any) refresh();
    return any;
  }

 private:
  void refresh() {
    if (fd_ < 0) return;
#if defined(__linux__)
    if (wd_file_ >= 0) {
      inotify_rm_watch(fd_, wd_file_);
      wd_file_ = -1;
    }
    for (int attempt = 0; attempt < 4; ++attempt) {
      if (wd_dir_ >= 0) {
        inotify_rm_watch(fd_, wd_dir_);
        wd_dir_ = -1;
      }
      const std::string watched = existing_directory(path_);
      if (!watched.empty()) {
        const uint32_t mask =
            IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO |
            IN_CLOSE_WRITE | IN_MODIFY | IN_ATTRIB | IN_DELETE_SELF |
            IN_MOVE_SELF;
        wd_dir_ = inotify_add_watch(fd_, watched.c_str(), mask);
      }
      // Catch a directory created between choosing the watch and arming it.
      if (existing_directory(path_) == watched) break;
    }
    struct stat st {};
    if (stat(path_.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
      const uint32_t mask = IN_CLOSE_WRITE | IN_MODIFY | IN_ATTRIB |
                            IN_DELETE_SELF | IN_MOVE_SELF;
      wd_file_ = inotify_add_watch(fd_, path_.c_str(), mask);
    }
#else
    std::string dir;
    for (int attempt = 0; attempt < 4; ++attempt) {
      close_watched_fds();
      dir = existing_directory(path_);
      if (!dir.empty()) {
        const int d = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (d >= 0) {
          struct kevent change;
          EV_SET(&change, d, EVFILT_VNODE, EV_ADD | EV_CLEAR,
                 NOTE_WRITE | NOTE_EXTEND | NOTE_ATTRIB | NOTE_RENAME |
                     NOTE_DELETE | NOTE_REVOKE,
                 0, nullptr);
          if (kevent(fd_, &change, 1, nullptr, 0, nullptr) == 0)
            dir_fd_ = d;
          else
            ::close(d);
        }
      }
      // Catch a directory created between choosing the watch and arming it.
      if (existing_directory(path_) == dir) break;
    }
    int f = ::open(path_.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (f >= 0) {
      struct stat st {};
      if (fstat(f, &st) == 0 && S_ISREG(st.st_mode)) {
        struct kevent change;
        EV_SET(&change, f, EVFILT_VNODE, EV_ADD | EV_CLEAR,
               NOTE_WRITE | NOTE_EXTEND | NOTE_ATTRIB | NOTE_RENAME |
                   NOTE_DELETE | NOTE_REVOKE | NOTE_LINK,
               0, nullptr);
        if (kevent(fd_, &change, 1, nullptr, 0, nullptr) == 0)
          file_fd_ = f;
        else
          ::close(f);
      } else {
        ::close(f);
      }
    }
#endif
  }

#if !defined(__linux__)
  void close_watched_fds() {
    if (dir_fd_ >= 0) {
      ::close(dir_fd_);
      dir_fd_ = -1;
    }
    if (file_fd_ >= 0) {
      ::close(file_fd_);
      file_fd_ = -1;
    }
  }
#endif

  std::string path_;
  int fd_ = -1;
#if defined(__linux__)
  int wd_dir_ = -1;
  int wd_file_ = -1;
#else
  int dir_fd_ = -1;
  int file_fd_ = -1;
#endif
};

size_t utf8_byte_for_codepoint(const std::string& text, size_t codepoint) {
  size_t i = 0;
  size_t count = 0;
  while (i < text.size() && count < codepoint) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    size_t len = 1;
    if ((c & 0xE0) == 0xC0)
      len = 2;
    else if ((c & 0xF0) == 0xE0)
      len = 3;
    else if ((c & 0xF8) == 0xF0)
      len = 4;
    if (i + len > text.size()) len = 1;
    i += len;
    ++count;
  }
  return i;
}

bool read_ibus_text(DBusMessageIter* arg, std::string* out) {
  if (dbus_message_iter_get_arg_type(arg) != DBUS_TYPE_VARIANT) return false;
  DBusMessageIter var;
  dbus_message_iter_recurse(arg, &var);
  if (dbus_message_iter_get_arg_type(&var) != DBUS_TYPE_STRUCT) return false;
  DBusMessageIter st;
  dbus_message_iter_recurse(&var, &st);
  if (dbus_message_iter_get_arg_type(&st) != DBUS_TYPE_STRING) return false;
  const char* type_name = nullptr;
  dbus_message_iter_get_basic(&st, &type_name);
  if (!type_name || std::strncmp(type_name, "IBusText", 8) != 0) return false;
  // attachments a{sv}
  if (!dbus_message_iter_next(&st)) return false;
  // text s
  if (!dbus_message_iter_next(&st)) return false;
  if (dbus_message_iter_get_arg_type(&st) != DBUS_TYPE_STRING) return false;
  const char* text = nullptr;
  dbus_message_iter_get_basic(&st, &text);
  if (!text) return false;
  *out = text;
  return true;
}

const char* default_client_name = "kumikokit";

}  // namespace

struct Ime::Impl {
  KeyHandler key_handler;
  PreeditHandler preedit_handler;
  CommitHandler commit_handler;
  ForwardHandler forward_handler;
  KeyAllowedHandler key_allowed;
  std::function<void(int)> watch_removed;

  bool started = false;
  bool shutting_down = false;
  bool reconnect_requested = false;
  AddressWatcher address_watcher;
  std::string setup_address;

  DBusConnection* conn = nullptr;
  std::string context_path;
  bool dead = false;
  enum class SetupPhase {
    None,
    Hello,
    InputContext,
    WaitingService,
    Ready
  };
  SetupPhase setup_phase = SetupPhase::None;
  DBusPendingCall* setup_pending = nullptr;
  DBusPendingCall* property_pending = nullptr;
  std::vector<DBusPendingCall*> barrier_pending;
  size_t ignored_signals = 0;
  bool service_appeared = false;
  bool service_lost = false;
  DBusWatch* watches[8] = {};
  size_t watch_count = 0;

  bool cursor_valid = false;
  int cursor_x = 0, cursor_y = 0, cursor_w = 0, cursor_h = 0;

  std::deque<KeyRequest> key_queue;
  DBusPendingCall* key_pending = nullptr;
  KeyRequest pending_request;
  bool pending_valid = false;
  bool key_in_flight = false;
  bool unresponsive = false;
  TimerId key_timer = 0;
  // Press-time repeat state for ForwardKeyEvent, which can arrive after the
  // request has left pending_request.
  std::map<std::pair<uint32_t, uint32_t>, bool> press_repeat;

  bool available() const {
    return conn && !dead && !shutting_down &&
           setup_phase == SetupPhase::Ready && !context_path.empty();
  }

  static dbus_bool_t add_watch(DBusWatch* watch, void* data) {
    auto* self = static_cast<Impl*>(data);
    if (self->watch_count >= 8) return FALSE;
    self->watches[self->watch_count++] = watch;
    return TRUE;
  }

  static void remove_watch(DBusWatch* watch, void* data) {
    auto* self = static_cast<Impl*>(data);
    const int fd = dbus_watch_get_unix_fd(watch);
    bool removed = false;
    for (size_t i = 0; i < self->watch_count; ++i) {
      if (self->watches[i] == watch) {
        for (size_t j = i + 1; j < self->watch_count; ++j)
          self->watches[j - 1] = self->watches[j];
        --self->watch_count;
        self->watches[self->watch_count] = nullptr;
        removed = true;
        break;
      }
    }
    if (!removed || fd < 0) return;
    for (size_t i = 0; i < self->watch_count; ++i) {
      if (self->watches[i] &&
          dbus_watch_get_unix_fd(self->watches[i]) == fd)
        return;
    }
    if (self->watch_removed) self->watch_removed(fd);
  }

  static void toggle_watch(DBusWatch*, void*) {}

  static void setup_reply(DBusPendingCall* pending, void* data) {
    static_cast<Impl*>(data)->handle_setup_reply(pending);
  }

  static void property_reply(DBusPendingCall* pending, void* data) {
    static_cast<Impl*>(data)->handle_property_reply(pending);
  }

  static void barrier_reply(DBusPendingCall* pending, void* data) {
    static_cast<Impl*>(data)->handle_barrier_reply(pending);
  }

  static DBusHandlerResult filter(DBusConnection*, DBusMessage* msg,
                                  void* data) {
    return static_cast<Impl*>(data)->filter_message(msg);
  }

  bool send_context_call(
      const char* member,
      const std::function<void(DBusMessageIter&)>& append = {}) {
    if (!available()) return false;
    DBusMessage* msg = dbus_message_new_method_call(
        kService, context_path.c_str(), kInputInterface, member);
    if (!msg) return false;
    dbus_message_set_no_reply(msg, TRUE);
    dbus_message_set_auto_start(msg, FALSE);
    if (append) {
      DBusMessageIter it;
      dbus_message_iter_init_append(msg, &it);
      append(it);
    }
    const dbus_bool_t ok = dbus_connection_send(conn, msg, nullptr);
    dbus_message_unref(msg);
    if (!ok) {
      mark_dead();
      return false;
    }
    return true;
  }

  // Reset and FocusOut are barriers: signals the daemon emits while handling
  // them arrive before the reply and are ignored until every barrier reply
  // has been dispatched.
  void send_context_barrier(const char* member) {
    if (!available()) return;
    DBusMessage* msg = dbus_message_new_method_call(
        kService, context_path.c_str(), kInputInterface, member);
    if (!msg) return;
    dbus_message_set_auto_start(msg, FALSE);
    DBusPendingCall* call = nullptr;
    const dbus_bool_t sent = dbus_connection_send_with_reply(
        conn, msg, &call, DBUS_TIMEOUT_INFINITE);
    dbus_message_unref(msg);
    if (!sent || !call) {
      if (call) dbus_pending_call_unref(call);
      mark_dead();
      return;
    }
    if (!dbus_pending_call_set_notify(call, &Impl::barrier_reply, this,
                                      nullptr)) {
      dbus_pending_call_unref(call);
      mark_dead();
      return;
    }
    barrier_pending.push_back(call);
    ++ignored_signals;
  }

  void send_client_commit_preedit() {
    if (!conn || dead) return;
    cancel_connection_pending(property_pending);
    DBusMessage* msg = dbus_message_new_method_call(
        kService, context_path.c_str(), "org.freedesktop.DBus.Properties",
        "Set");
    if (!msg) return;
    dbus_message_set_auto_start(msg, FALSE);
    DBusMessageIter it, var, st;
    dbus_message_iter_init_append(msg, &it);
    const char* iface = kInputInterface;
    const char* prop = "ClientCommitPreedit";
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &iface);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &prop);
    dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "(b)", &var);
    dbus_message_iter_open_container(&var, DBUS_TYPE_STRUCT, nullptr, &st);
    dbus_bool_t value = TRUE;
    dbus_message_iter_append_basic(&st, DBUS_TYPE_BOOLEAN, &value);
    dbus_message_iter_close_container(&var, &st);
    dbus_message_iter_close_container(&it, &var);
    DBusPendingCall* call = nullptr;
    const dbus_bool_t sent = dbus_connection_send_with_reply(
        conn, msg, &call, DBUS_TIMEOUT_INFINITE);
    dbus_message_unref(msg);
    if (!sent || !call ||
        !dbus_pending_call_set_notify(call, &Impl::property_reply, this,
                                      nullptr)) {
      if (call) dbus_pending_call_unref(call);
      mark_dead();
      return;
    }
    property_pending = call;
  }

  void reset_cursor_cache() { cursor_valid = false; }

  void set_cursor_location(int x, int y, int w, int h) {
    if (!available()) return;
    if (cursor_valid && cursor_x == x && cursor_y == y && cursor_w == w &&
        cursor_h == h)
      return;
    const int32_t values[4] = {x, y, w, h};
    if (send_context_call("SetCursorLocation", [&](DBusMessageIter& it) {
          for (int32_t value : values)
            dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &value);
        })) {
      cursor_valid = true;
      cursor_x = x;
      cursor_y = y;
      cursor_w = w;
      cursor_h = h;
    }
  }

  void focus_in() {
    if (!available()) return;
    reset_cursor_cache();
    send_context_call("FocusIn");
  }

  void focus_out() {
    if (!available()) return;
    reset_cursor_cache();
    send_context_barrier("FocusOut");
    send_context_barrier("Reset");
  }

  void reset() {
    if (!available()) return;
    reset_cursor_cache();
    send_context_barrier("Reset");
  }

  void deliver_key(const KeyRequest& request) {
    if (!key_handler) return;
    key_handler(request.window, request.event, request.text);
  }

  void deliver_queued_keys() {
    std::deque<KeyRequest> queued;
    queued.swap(key_queue);
    while (!queued.empty()) {
      KeyRequest request = std::move(queued.front());
      queued.pop_front();
      deliver_key(request);
    }
  }

  void cancel_key_timeout() {
    if (key_timer) {
      kumiko::cancel_timer(key_timer);
      key_timer = 0;
    }
  }

  void fail_pending_keys() {
    cancel_key_timeout();
    if (key_pending) {
      dbus_pending_call_cancel(key_pending);
      dbus_pending_call_unref(key_pending);
      key_pending = nullptr;
    }
    key_in_flight = false;
    unresponsive = false;
    KeyRequest pending = std::move(pending_request);
    const bool had_pending = pending_valid;
    pending_request = {};
    pending_valid = false;
    if (had_pending) deliver_key(pending);
    deliver_queued_keys();
  }

  void mark_dead() {
    if (dead) return;
    const bool was_ready =
        setup_phase == SetupPhase::Ready && !context_path.empty();
    dead = true;
    reset_signal_barrier();
    fail_pending_keys();
    if (was_ready && !shutting_down) reconnect_requested = true;
  }

  static void key_reply(DBusPendingCall* pending, void* data) {
    static_cast<Impl*>(data)->handle_key_reply(pending);
  }

  void handle_key_reply(DBusPendingCall* pending) {
    cancel_key_timeout();
    DBusMessage* reply = dbus_pending_call_steal_reply(pending);
    bool handled = false;
    bool parsed = false;
    if (reply && dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_METHOD_RETURN) {
      DBusError err;
      dbus_error_init(&err);
      dbus_bool_t value = FALSE;
      if (dbus_message_get_args(reply, &err, DBUS_TYPE_BOOLEAN, &value,
                                DBUS_TYPE_INVALID)) {
        handled = value != FALSE;
        parsed = true;
      }
      if (dbus_error_is_set(&err)) dbus_error_free(&err);
    }
    const bool had_reply = reply != nullptr;
    if (reply) dbus_message_unref(reply);
    if (key_pending == pending) key_pending = nullptr;
    dbus_pending_call_unref(pending);
    key_in_flight = false;
    if (had_reply) unresponsive = false;
    if (!pending_valid) {
      pending_request = {};
      send_next_key();
      return;
    }
    KeyRequest request = std::move(pending_request);
    pending_request = {};
    pending_valid = false;
    if (!(parsed && handled)) deliver_key(request);
    send_next_key();
  }

  void key_timeout() {
    key_timer = 0;
    if (!key_in_flight || !key_pending || !pending_valid) return;
    pending_valid = false;
    unresponsive = true;
    KeyRequest request = std::move(pending_request);
    pending_request = {};
    deliver_key(request);
    deliver_queued_keys();
  }

  bool has_pending_keys() const {
    return pending_valid || !key_queue.empty();
  }

  void send_next_key() {
    if (key_in_flight || key_queue.empty()) return;
    if (!available() || unresponsive || !key_allowed || !key_allowed()) {
      deliver_queued_keys();
      return;
    }
    KeyRequest request = std::move(key_queue.front());
    key_queue.pop_front();
    DBusMessage* msg = dbus_message_new_method_call(
        kService, context_path.c_str(), kInputInterface, "ProcessKeyEvent");
    if (!msg) {
      deliver_key(request);
      send_next_key();
      return;
    }
    DBusMessageIter it;
    dbus_message_iter_init_append(msg, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &request.keyval);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &request.keycode);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &request.state);
    DBusPendingCall* pending = nullptr;
    const dbus_bool_t ok = dbus_connection_send_with_reply(
        conn, msg, &pending, DBUS_TIMEOUT_INFINITE);
    dbus_message_unref(msg);
    if (!ok || !pending) {
      deliver_key(request);
      send_next_key();
      return;
    }
    key_pending = pending;
    pending_request = std::move(request);
    pending_valid = true;
    key_in_flight = true;
    if (!dbus_pending_call_set_notify(pending, &Impl::key_reply, this, nullptr)) {
      dbus_pending_call_unref(pending);
      key_pending = nullptr;
      key_in_flight = false;
      KeyRequest failed = std::move(pending_request);
      pending_request = {};
      pending_valid = false;
      deliver_key(failed);
      send_next_key();
      return;
    }
    if (key_timer) kumiko::cancel_timer(key_timer);
    key_timer = kumiko::set_timer(
        std::chrono::milliseconds(1000), [this] { key_timeout(); }, false);
  }

  void queue_key(KeyRequest request) {
    if (request.event.kind == KeyKind::Down)
      press_repeat[{request.keycode, request.keyval}] = request.event.repeat;
    key_queue.push_back(std::move(request));
    if (!available() || unresponsive) {
      deliver_queued_keys();
      return;
    }
    if (!key_in_flight) send_next_key();
  }

  void collect_fds(std::vector<unix::UnixLoopFdWatch>& out) {
    if (shutting_down) return;
    if (dead && conn) teardown_connection();
    if (reconnect_requested && !shutting_down) {
      reconnect_requested = false;
      begin_setup();
    }
    if (address_watcher.fd() >= 0) {
      unix::UnixLoopFdWatch entry;
      entry.fd = address_watcher.fd();
      entry.read = true;
      out.push_back(entry);
    }
    if (!conn || dead) return;
    for (size_t i = 0; i < watch_count; ++i) {
      DBusWatch* watch = watches[i];
      if (!watch || !dbus_watch_get_enabled(watch)) continue;
      const int fd = dbus_watch_get_unix_fd(watch);
      if (fd < 0) continue;
      const unsigned int flags = dbus_watch_get_flags(watch);
      unix::UnixLoopFdWatch entry;
      entry.fd = fd;
      entry.read = (flags & DBUS_WATCH_READABLE) != 0;
      entry.write = (flags & DBUS_WATCH_WRITABLE) != 0;
      if (entry.read || entry.write) out.push_back(entry);
    }
  }

  void dispatch_messages() {
    if (!conn || dead) return;
    for (;;) {
      if (dead) break;
      const DBusDispatchStatus status = dbus_connection_dispatch(conn);
      if (status == DBUS_DISPATCH_COMPLETE ||
          status == DBUS_DISPATCH_NEED_MEMORY)
        break;
    }
    if (!dead && conn && !dbus_connection_get_is_connected(conn))
      mark_dead();
  }

  void fd_ready(int fd, bool readable, bool writable) {
    if (shutting_down) return;
    if (address_watcher.fd() >= 0 && fd == address_watcher.fd()) {
      if (address_watcher.drain()) on_address_event();
      return;
    }
    if (!conn || dead) return;
    bool failed = false;
    std::vector<DBusWatch*> candidates;
    candidates.reserve(watch_count);
    for (size_t i = 0; i < watch_count; ++i) {
      DBusWatch* watch = watches[i];
      if (!watch || !dbus_watch_get_enabled(watch)) continue;
      if (dbus_watch_get_unix_fd(watch) != fd) continue;
      candidates.push_back(watch);
    }
    for (DBusWatch* watch : candidates) {
      if (dead || !conn) break;
      bool live = false;
      for (size_t i = 0; i < watch_count; ++i) {
        if (watches[i] == watch) {
          live = true;
          break;
        }
      }
      if (!live) continue;
      if (!dbus_watch_get_enabled(watch)) continue;
      if (dbus_watch_get_unix_fd(watch) != fd) continue;
      const unsigned int flags = dbus_watch_get_flags(watch);
      unsigned int handle = 0;
      if (readable && (flags & DBUS_WATCH_READABLE))
        handle |= DBUS_WATCH_READABLE;
      if (writable && (flags & DBUS_WATCH_WRITABLE))
        handle |= DBUS_WATCH_WRITABLE;
      if (handle && !dbus_watch_handle(watch, handle)) {
        failed = true;
        break;
      }
    }
    if (failed) {
      mark_dead();
      if (conn) teardown_connection();
      return;
    }
    dispatch_messages();
    if (!shutting_down && conn && !dead) handle_service_change();
    if (dead && conn) teardown_connection();
  }

  void handle_service_change() {
    if (service_lost) {
      service_lost = false;
      if (setup_phase == SetupPhase::Ready) {
        reset_signal_barrier();
        cancel_connection_pending(property_pending);
        context_path.clear();
        setup_phase = SetupPhase::WaitingService;
        fail_pending_keys();
      }
    }
    if (!service_appeared) return;
    if (setup_phase == SetupPhase::WaitingService) {
      service_appeared = false;
      send_create_context();
    } else if (setup_phase == SetupPhase::Ready) {
      service_appeared = false;
      reset_signal_barrier();
      cancel_connection_pending(property_pending);
      context_path.clear();
      setup_phase = SetupPhase::WaitingService;
      fail_pending_keys();
      send_create_context();
    }
  }

  DBusHandlerResult filter_message(DBusMessage* msg) {
    if (dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_SIGNAL)
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    const char* iface = dbus_message_get_interface(msg);
    const char* member = dbus_message_get_member(msg);
    if (!iface || !member)
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    if (std::strcmp(iface, "org.freedesktop.DBus") == 0 &&
        std::strcmp(member, "NameOwnerChanged") == 0) {
      const char* name = nullptr;
      const char* old_owner = nullptr;
      const char* new_owner = nullptr;
      if (dbus_message_get_args(msg, nullptr, DBUS_TYPE_STRING, &name,
                                DBUS_TYPE_STRING, &old_owner, DBUS_TYPE_STRING,
                                &new_owner, DBUS_TYPE_INVALID) &&
          name && std::strcmp(name, kService) == 0) {
        if (new_owner && *new_owner)
          service_appeared = true;
        else
          service_lost = true;
      }
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (std::strcmp(iface, kInputInterface) != 0)
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    if (ignored_signals > 0) return DBUS_HANDLER_RESULT_HANDLED;
    if (std::strcmp(member, "CommitText") == 0) {
      DBusMessageIter it;
      std::string text;
      if (dbus_message_iter_init(msg, &it) && read_ibus_text(&it, &text)) {
        const bool drop_space =
            text == " " && pending_valid &&
            pending_request.drop_space_repeat &&
            !pending_request.ime_touched;
        if (pending_valid) pending_request.drop_space_repeat = false;
        if (!drop_space && commit_handler) commit_handler(text);
      }
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (std::strcmp(member, "UpdatePreeditText") == 0 ||
        std::strcmp(member, "UpdatePreeditTextWithMode") == 0) {
      if (pending_valid) pending_request.ime_touched = true;
      DBusMessageIter it;
      if (!dbus_message_iter_init(msg, &it)) return DBUS_HANDLER_RESULT_HANDLED;
      std::string text;
      if (!read_ibus_text(&it, &text)) return DBUS_HANDLER_RESULT_HANDLED;
      uint32_t cursor = 0;
      dbus_bool_t visible = TRUE;
      if (!dbus_message_iter_next(&it) ||
          dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_UINT32)
        return DBUS_HANDLER_RESULT_HANDLED;
      dbus_message_iter_get_basic(&it, &cursor);
      if (!dbus_message_iter_next(&it) ||
          dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_BOOLEAN)
        return DBUS_HANDLER_RESULT_HANDLED;
      dbus_message_iter_get_basic(&it, &visible);
      uint32_t mode = 0;
      if (std::strcmp(member, "UpdatePreeditTextWithMode") == 0) {
        if (dbus_message_iter_next(&it) &&
            dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_UINT32)
          dbus_message_iter_get_basic(&it, &mode);
      }
      if (preedit_handler)
        preedit_handler(visible != FALSE, text,
                        utf8_byte_for_codepoint(text, cursor), mode);
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (std::strcmp(member, "HidePreeditText") == 0) {
      if (pending_valid) pending_request.ime_touched = true;
      if (preedit_handler) preedit_handler(false, {}, 0, 0);
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (std::strcmp(member, "ForwardKeyEvent") == 0) {
      uint32_t keyval = 0, keycode = 0, state = 0;
      if (dbus_message_get_args(msg, nullptr, DBUS_TYPE_UINT32, &keyval,
                                DBUS_TYPE_UINT32, &keycode, DBUS_TYPE_UINT32,
                                &state, DBUS_TYPE_INVALID) &&
          forward_handler) {
        const bool pressed = (state & (1u << 30)) == 0;
        const auto key = std::make_pair(keycode, keyval);
        bool repeat = false;
        if (pressed) {
          if (pending_valid && pending_request.keyval == keyval &&
              pending_request.keycode == keycode &&
              pending_request.event.kind == KeyKind::Down) {
            repeat = pending_request.event.repeat;
          } else if (const auto it = press_repeat.find(key);
                     it != press_repeat.end()) {
            repeat = it->second;
          }
        } else {
          press_repeat.erase(key);
        }
        forward_handler(keyval, keycode, state, repeat);
      }
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (std::strcmp(member, "ShowPreeditText") == 0 ||
        std::strcmp(member, "UpdateLookupTable") == 0 ||
        std::strcmp(member, "HideLookupTable") == 0 ||
        std::strcmp(member, "UpdateAuxiliaryText") == 0 ||
        std::strcmp(member, "HideAuxiliaryText") == 0 ||
        std::strcmp(member, "ShowAuxiliaryText") == 0)
      return DBUS_HANDLER_RESULT_HANDLED;
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  }

  void cancel_connection_pending(DBusPendingCall*& pending) {
    if (!pending) return;
    dbus_pending_call_cancel(pending);
    dbus_pending_call_unref(pending);
    pending = nullptr;
  }

  void reset_signal_barrier() {
    ignored_signals = 0;
    std::vector<DBusPendingCall*> calls;
    calls.swap(barrier_pending);
    for (DBusPendingCall* call : calls) {
      dbus_pending_call_cancel(call);
      dbus_pending_call_unref(call);
    }
  }

  void handle_barrier_reply(DBusPendingCall* pending) {
    const auto it =
        std::find(barrier_pending.begin(), barrier_pending.end(), pending);
    if (it == barrier_pending.end()) return;
    barrier_pending.erase(it);
    if (ignored_signals > 0) --ignored_signals;
    DBusMessage* reply = dbus_pending_call_steal_reply(pending);
    if (reply) dbus_message_unref(reply);
    dbus_pending_call_unref(pending);
  }

  void handle_property_reply(DBusPendingCall* pending) {
    if (property_pending != pending) return;
    property_pending = nullptr;
    DBusMessage* reply = dbus_pending_call_steal_reply(pending);
    if (reply) dbus_message_unref(reply);
    dbus_pending_call_unref(pending);
  }

  void teardown_connection() {
    reset_signal_barrier();
    cancel_connection_pending(property_pending);
    cancel_connection_pending(setup_pending);
    context_path.clear();
    setup_address.clear();
    setup_phase = SetupPhase::None;
    service_appeared = false;
    service_lost = false;
    if (!conn) {
      watch_count = 0;
      return;
    }
    DBusConnection* old = conn;
    conn = nullptr;
    std::vector<int> fds;
    for (size_t i = 0; i < watch_count; ++i) {
      DBusWatch* watch = watches[i];
      if (!watch) continue;
      const int fd = dbus_watch_get_unix_fd(watch);
      if (fd < 0) continue;
      if (std::find(fds.begin(), fds.end(), fd) == fds.end()) fds.push_back(fd);
    }
    watch_count = 0;
    if (watch_removed)
      for (int fd : fds) watch_removed(fd);
    dbus_connection_remove_filter(old, &Impl::filter, this);
    dbus_connection_set_watch_functions(old, nullptr, nullptr, nullptr,
                                        nullptr, nullptr);
    close_connection(old);
  }

  void send_add_match() {
    if (!conn || dead) return;
    const char* rules[] = {
        "type='signal',interface='org.freedesktop.IBus.InputContext'",
        "type='signal',sender='org.freedesktop.DBus',"
        "interface='org.freedesktop.DBus',member='NameOwnerChanged',"
        "arg0='org.freedesktop.IBus'"};
    for (const char* rule : rules) {
      DBusMessage* msg = dbus_message_new_method_call(
          DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "AddMatch");
      if (!msg) {
        mark_dead();
        return;
      }
      DBusMessageIter it;
      dbus_message_iter_init_append(msg, &it);
      dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &rule);
      dbus_message_set_no_reply(msg, TRUE);
      const dbus_bool_t ok = dbus_connection_send(conn, msg, nullptr);
      dbus_message_unref(msg);
      if (!ok) {
        mark_dead();
        return;
      }
    }
  }

  void send_create_context() {
    if (!conn || dead) return;
    cancel_connection_pending(property_pending);
    setup_phase = SetupPhase::InputContext;
    DBusMessage* create = dbus_message_new_method_call(
        kService, kPath, kInterface, "CreateInputContext");
    if (!create) {
      mark_dead();
      return;
    }
    DBusMessageIter it;
    dbus_message_iter_init_append(create, &it);
    const char* client = default_client_name;
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &client);
    DBusPendingCall* call = nullptr;
    const dbus_bool_t sent = dbus_connection_send_with_reply(
        conn, create, &call, DBUS_TIMEOUT_INFINITE);
    dbus_message_unref(create);
    if (!sent || !call ||
        !dbus_pending_call_set_notify(call, &Impl::setup_reply, this,
                                      nullptr)) {
      if (call) dbus_pending_call_unref(call);
      mark_dead();
      return;
    }
    setup_pending = call;
  }

  void handle_setup_reply(DBusPendingCall* pending) {
    if (setup_pending != pending) return;
    setup_pending = nullptr;
    DBusMessage* reply = dbus_pending_call_steal_reply(pending);
    dbus_pending_call_unref(pending);
    if (shutting_down || !conn || dead) {
      if (reply) dbus_message_unref(reply);
      return;
    }
    const bool is_return =
        reply && dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_METHOD_RETURN;

    if (setup_phase == SetupPhase::Hello) {
      DBusError err;
      dbus_error_init(&err);
      const char* unique = nullptr;
      bool ok = is_return &&
                dbus_message_get_args(reply, &err, DBUS_TYPE_STRING, &unique,
                                      DBUS_TYPE_INVALID) &&
                unique;
      if (dbus_error_is_set(&err)) dbus_error_free(&err);
      if (reply) dbus_message_unref(reply);
      if (!ok || !dbus_bus_set_unique_name(conn, unique)) {
        mark_dead();
        return;
      }
      send_add_match();
      if (dead) return;
      send_create_context();
      return;
    }

    if (setup_phase == SetupPhase::InputContext) {
      DBusError err;
      dbus_error_init(&err);
      const char* path = nullptr;
      bool ok = is_return &&
                dbus_message_get_args(reply, &err, DBUS_TYPE_OBJECT_PATH, &path,
                                      DBUS_TYPE_INVALID) &&
                path;
      const char* error_name =
          (reply && !is_return) ? dbus_message_get_error_name(reply) : nullptr;
      const bool service_missing =
          error_name &&
          (std::strcmp(error_name, DBUS_ERROR_SERVICE_UNKNOWN) == 0 ||
           std::strcmp(error_name, DBUS_ERROR_NAME_HAS_NO_OWNER) == 0);
      if (dbus_error_is_set(&err)) dbus_error_free(&err);
      std::string context = ok ? path : "";
      if (reply) dbus_message_unref(reply);
      if (context.empty()) {
        if (service_missing) {
          setup_phase = SetupPhase::WaitingService;
        } else {
          mark_dead();
        }
        return;
      }
      context_path = std::move(context);
      setup_phase = SetupPhase::Ready;
      dead = false;
      unresponsive = false;
      service_appeared = false;
      service_lost = false;
      reset_signal_barrier();
      reset_cursor_cache();
      send_client_commit_preedit();
      const uint32_t capabilities = kCapabilities;
      send_context_call("SetCapabilities", [&](DBusMessageIter& it) {
        dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &capabilities);
      });
      return;
    }
    if (reply) dbus_message_unref(reply);
  }

  void start_connection(const std::string& address) {
    if (shutting_down || address.empty()) return;
    if (conn) teardown_connection();
    reset_signal_barrier();
    cancel_connection_pending(property_pending);
    setup_address = address;

    DBusError err;
    dbus_error_init(&err);
    DBusConnection* connection =
        dbus_connection_open_private(address.c_str(), &err);
    if (!connection) {
      if (dbus_error_is_set(&err)) dbus_error_free(&err);
      setup_address.clear();
      return;
    }
    dbus_connection_set_exit_on_disconnect(connection, FALSE);
    conn = connection;
    context_path.clear();
    dead = false;
    setup_phase = SetupPhase::Hello;
    service_appeared = false;
    service_lost = false;
    watch_count = 0;
    if (!dbus_connection_add_filter(conn, &Impl::filter, this, nullptr)) {
      teardown_connection();
      return;
    }
    if (!dbus_connection_set_watch_functions(
            conn, &Impl::add_watch, &Impl::remove_watch, &Impl::toggle_watch,
            this, nullptr)) {
      teardown_connection();
      return;
    }

    DBusMessage* hello = dbus_message_new_method_call(
        DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "Hello");
    if (!hello) {
      teardown_connection();
      return;
    }
    DBusPendingCall* call = nullptr;
    const dbus_bool_t sent = dbus_connection_send_with_reply(
        conn, hello, &call, DBUS_TIMEOUT_INFINITE);
    dbus_message_unref(hello);
    if (!sent || !call ||
        !dbus_pending_call_set_notify(call, &Impl::setup_reply, this,
                                      nullptr)) {
      if (call) dbus_pending_call_unref(call);
      teardown_connection();
      return;
    }
    setup_pending = call;
  }

  void begin_setup() {
    if (shutting_down) return;
    if (conn) teardown_connection();
    const std::string address = resolve_address();
    if (address.empty()) return;
    start_connection(address);
  }

  void on_address_event() {
    if (shutting_down) return;
    if (dead && conn) teardown_connection();
    const std::string address = resolve_address();
    if (address.empty()) return;
    if (conn && !dead && setup_address == address) return;
    if (conn) teardown_connection();
    start_connection(address);
  }

  void start() {
    if (shutting_down) return;
    const std::string path = address_file_path();
    if (!path.empty()) address_watcher.start(path);
    const std::string address = resolve_address();
    if (!address.empty()) start_connection(address);
  }

  void shutdown() {
    if (shutting_down) return;
    shutting_down = true;
    dead = true;
    reconnect_requested = false;
    cancel_key_timeout();
    cancel_connection_pending(setup_pending);
    if (key_pending) {
      dbus_pending_call_cancel(key_pending);
      dbus_pending_call_unref(key_pending);
      key_pending = nullptr;
    }
    key_in_flight = false;
    pending_valid = false;
    pending_request = {};
    key_queue.clear();
    press_repeat.clear();
    teardown_connection();
    address_watcher.close();
  }
};

Ime::Ime() : impl_(std::make_unique<Impl>()) {}
Ime::~Ime() { shutdown(); }

void Ime::set_handlers(KeyHandler key, PreeditHandler preedit,
                       CommitHandler commit) {
  impl_->key_handler = std::move(key);
  impl_->preedit_handler = std::move(preedit);
  impl_->commit_handler = std::move(commit);
}

void Ime::set_forward_handler(ForwardHandler forward) {
  impl_->forward_handler = std::move(forward);
}

void Ime::set_key_allowed_handler(KeyAllowedHandler allowed) {
  impl_->key_allowed = std::move(allowed);
}

bool Ime::has_pending_keys() const { return impl_->has_pending_keys(); }

void Ime::set_watch_removed_handler(std::function<void(int)> handler) {
  impl_->watch_removed = std::move(handler);
}

void Ime::start() {
  if (impl_->started || impl_->shutting_down) return;
  impl_->started = true;
  dbus_threads_init_default();
  impl_->start();
}

bool Ime::available() const { return impl_->available(); }
void Ime::focus_in() { impl_->focus_in(); }
void Ime::focus_out() { impl_->focus_out(); }
void Ime::reset() { impl_->reset(); }
void Ime::set_cursor_location(int x, int y, int w, int h) {
  impl_->set_cursor_location(x, y, w, h);
}
void Ime::queue_key(KeyRequest request) {
  impl_->queue_key(std::move(request));
}
void Ime::collect_fds(std::vector<unix::UnixLoopFdWatch>& out) {
  impl_->collect_fds(out);
}
void Ime::fd_ready(int fd, bool readable, bool writable) {
  impl_->fd_ready(fd, readable, writable);
}
void Ime::shutdown() { impl_->shutdown(); }

}  // namespace kumiko::platform::ibus

#else  // KUMIKOKIT_HAVE_IBUS

namespace kumiko::platform::ibus {

struct Ime::Impl {};
Ime::Ime() : impl_(std::make_unique<Impl>()) {}
Ime::~Ime() = default;
void Ime::set_handlers(KeyHandler, PreeditHandler, CommitHandler) {}
void Ime::set_forward_handler(ForwardHandler) {}
void Ime::set_key_allowed_handler(KeyAllowedHandler) {}
bool Ime::has_pending_keys() const { return false; }
void Ime::set_watch_removed_handler(std::function<void(int)>) {}
void Ime::start() {}
bool Ime::available() const { return false; }
void Ime::focus_in() {}
void Ime::focus_out() {}
void Ime::reset() {}
void Ime::set_cursor_location(int, int, int, int) {}
void Ime::queue_key(KeyRequest) {}
void Ime::collect_fds(std::vector<unix::UnixLoopFdWatch>&) {}
void Ime::fd_ready(int, bool, bool) {}
void Ime::shutdown() {}

}  // namespace kumiko::platform::ibus

#endif
