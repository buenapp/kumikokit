// Exercises the AT-SPI bridge against a real accessibility bus. Skips with
// 77 when no accessibility bus is available. Run under dbus-run-session
// with at-spi-bus-launcher (see tests/run_atspi_runtime.sh).
#include <dbus/dbus.h>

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
#include "kumikokit/ui/label.h"
#include "kumikokit/ui/listview.h"
#include "kumikokit/ui/scrollview.h"
#include "kumikokit/ui/tabs.h"
#include "kumikokit/ui/textfield.h"
#include "kumikokit/ui/view.h"
#include "kumikokit/ui/widget.h"

namespace {

constexpr int kSkipped = 77;
constexpr const char* kTitle = "atspi runtime";

constexpr const char* kAccessible = "org.a11y.atspi.Accessible";
constexpr uint32_t kRoleLabel = 29;
constexpr uint32_t kRoleList = 31;
constexpr uint32_t kRoleListItem = 32;
constexpr uint32_t kRolePageTabList = 38;
constexpr uint32_t kRoleGroup = 39;
constexpr uint32_t kRoleEntry = 79;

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
  if (!iface || std::strcmp(iface, "org.a11y.atspi.Event.Object") != 0)
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  CapturedEvent event;
  event.path =
      dbus_message_get_path(msg) ? dbus_message_get_path(msg) : "";
  event.member =
      dbus_message_get_member(msg) ? dbus_message_get_member(msg) : "";
  DBusMessageIter it;
  if (!dbus_message_iter_init(msg, &it)) return DBUS_HANDLER_RESULT_HANDLED;
  if (event.member == "PropertyChange") {
    event.detail = read_string(&it);
    if (dbus_message_iter_next(&it)) dbus_message_iter_get_basic(&it, &event.a);
    if (dbus_message_iter_next(&it)) dbus_message_iter_get_basic(&it, &event.b);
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

std::string get_name(DBusConnection* conn, const std::string& bus,
                     const std::string& path) {
  DBusMessage* reply =
      call_method(conn, bus.c_str(), path.c_str(), kAccessible, "GetName",
                  false, nullptr);
  if (!reply) return {};
  DBusMessageIter it;
  std::string name;
  if (dbus_message_iter_init(reply, &it)) name = read_string(&it);
  dbus_message_unref(reply);
  return name;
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
  TestGroup* group = nullptr;
  TestItem* item = nullptr;
  ListRowModel simple_model;
  OwnRowModel own_model;
  kumiko::ListView* simple_list = nullptr;
  kumiko::ListView* own_list = nullptr;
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

  ui->widget->show();
  return true;
}

int run_client(TestState* state, const Ui& ui) {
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
  const char* match =
      "type='signal',interface='org.a11y.atspi.Event.Object'";
  dbus_bus_add_match(conn, match, &error);
  dbus_error_free(&error);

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
  (void)app_path;
  const std::string field_path = field->path;
  const std::string tabs_path = tabs->path;
  const std::string group_path = group->path;
  const std::string item_path = item->path;
  const std::string simple_list_path = lists[0]->path;
  const std::string own_list_path = lists[1]->path;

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

  // Register the events a screen reader listens to.
  for (const char* event :
       {"object:property-change", "object:state-changed",
        "object:selection-changed", "object:children-changed",
        "object:text-changed", "object:text-caret-moved"}) {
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
  int failures = 0;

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

  dbus_connection_close(conn);
  dbus_connection_unref(conn);
  if (failures == 0) std::printf("atspi runtime: all checks passed\n");
  return failures == 0 ? 0 : 1;
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  Ui ui;
  if (!build_ui(&ui)) {
    std::printf("no display, skipped\n");
    return kSkipped;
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
