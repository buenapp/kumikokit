// AT-SPI2 accessibility bridge over libdbus. One accessibility-bus
// connection is shared by the process; each window publishes a snapshot
// from the main thread and actions are marshalled back with post_to_ui().
// The D-Bus loop runs on its own thread so it never blocks the UI loop.

#include "atspi_bridge.h"

#if defined(KUMIKOKIT_HAVE_ATSPI) && KUMIKOKIT_HAVE_ATSPI

#include <dbus/dbus.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "kumikokit/app.h"
#include "kumikokit/window.h"
#include "platform/window_title.h"

namespace kumiko::platform::atspi {
namespace {

constexpr const char* kRootPath = "/org/a11y/atspi/accessible/root";
constexpr const char* kRootPrefix = "/org/a11y/atspi/accessible/";
constexpr const char* kCachePath = "/org/a11y/atspi/cache";
constexpr const char* kNullPath = "/org/a11y/atspi/null";

constexpr const char* kAccessible = "org.a11y.atspi.Accessible";
constexpr const char* kApplication = "org.a11y.atspi.Application";
constexpr const char* kComponent = "org.a11y.atspi.Component";
constexpr const char* kAction = "org.a11y.atspi.Action";
constexpr const char* kValue = "org.a11y.atspi.Value";
constexpr const char* kText = "org.a11y.atspi.Text";
constexpr const char* kEditableText = "org.a11y.atspi.EditableText";
constexpr const char* kSelection = "org.a11y.atspi.Selection";
constexpr const char* kCollection = "org.a11y.atspi.Collection";
constexpr const char* kCache = "org.a11y.atspi.Cache";
constexpr const char* kProperties = "org.freedesktop.DBus.Properties";

// AT-SPI role numbers from atspi-constants.h.
constexpr uint32_t kRoleDialog = 16;
constexpr uint32_t kRoleFrame = 23;
constexpr uint32_t kRoleImage = 27;
constexpr uint32_t kRoleLabel = 29;
constexpr uint32_t kRoleList = 31;
constexpr uint32_t kRoleListItem = 32;
constexpr uint32_t kRoleMenu = 33;
constexpr uint32_t kRoleMenuBar = 34;
constexpr uint32_t kRoleMenuItem = 35;
constexpr uint32_t kRolePageTab = 37;
constexpr uint32_t kRolePageTabList = 38;
constexpr uint32_t kRolePanel = 39;
constexpr uint32_t kRoleProgressBar = 42;
constexpr uint32_t kRoleButton = 43;
constexpr uint32_t kRoleRadioButton = 44;
constexpr uint32_t kRoleSlider = 51;
constexpr uint32_t kRoleTree = 65;
constexpr uint32_t kRoleWindow = 69;
constexpr uint32_t kRoleApplication = 75;
constexpr uint32_t kRoleEntry = 79;
constexpr uint32_t kRolePasswordText = 40;
constexpr uint32_t kRoleTreeItem = 91;
constexpr uint32_t kRoleCheckBox = 7;
constexpr uint32_t kRoleComboBox = 11;
constexpr uint32_t kRoleSwitch = 130;

// AT-SPI state numbers from atspi-constants.h.
constexpr uint32_t kStateActive = 1;
constexpr uint32_t kStateChecked = 4;
constexpr uint32_t kStateCollapsed = 5;
constexpr uint32_t kStateEditable = 7;
constexpr uint32_t kStateEnabled = 8;
constexpr uint32_t kStateExpandable = 9;
constexpr uint32_t kStateExpanded = 10;
constexpr uint32_t kStateFocusable = 11;
constexpr uint32_t kStateFocused = 12;
constexpr uint32_t kStateHorizontal = 14;
constexpr uint32_t kStateModal = 16;
constexpr uint32_t kStateSelectable = 22;
constexpr uint32_t kStateSelected = 23;
constexpr uint32_t kStateSensitive = 24;
constexpr uint32_t kStateShowing = 25;
constexpr uint32_t kStateSingleLine = 26;
constexpr uint32_t kStateVisible = 30;
constexpr uint32_t kStateIndeterminate = 32;
constexpr uint32_t kStateSelectableText = 38;
constexpr uint32_t kStateIsDefault = 39;
constexpr uint32_t kStateCheckable = 41;
constexpr uint32_t kStateReadOnly = 43;

struct Entry {
  std::string path;
  a11y::Node node;
  uint32_t role = kRolePanel;
  std::vector<size_t> children;
  int parent = -1;
  int32_t index_in_parent = -1;
  uintptr_t window_key = 0;
  float scale = 1.0f;
  int origin_x = 0;
  int origin_y = 0;
  bool is_root = false;
  bool is_window = false;
  bool active = false;
};

struct Snapshot {
  std::vector<Entry> entries;
  std::unordered_map<std::string, size_t> by_path;
};

struct WindowState {
  WindowDelegate* delegate = nullptr;
  std::string title;
  int origin_x = 0;
  int origin_y = 0;
  float scale = 1.0f;
  a11y::Node tree;
};

class AtspiChangeSink;
void enable_atspi_sink();
void disable_atspi_sink();

a11y::Node copy_node_fields(const a11y::Node& n) {
  a11y::Node out;
  out.id = n.id;
  out.role = n.role;
  out.name = n.name;
  out.description = n.description;
  out.value = n.value;
  out.bounds = n.bounds;
  out.enabled = n.enabled;
  out.focused = n.focused;
  out.selected = n.selected;
  out.checkable = n.checkable;
  out.checked = n.checked;
  out.mixed = n.mixed;
  out.expandable = n.expandable;
  out.expanded = n.expanded;
  out.editable = n.editable;
  out.read_only = n.read_only;
  out.password = n.password;
  out.modal = n.modal;
  out.default_action = n.default_action;
  out.actions = n.actions;
  out.has_range = n.has_range;
  out.min_value = n.min_value;
  out.max_value = n.max_value;
  out.range_value = n.range_value;
  out.step = n.step;
  out.has_text_selection = n.has_text_selection;
  out.selection_start = n.selection_start;
  out.selection_end = n.selection_end;
  out.item_count = n.item_count;
  out.index_in_set = n.index_in_set;
  out.item_id = n.item_id;
  return out;
}

uint32_t role_to_atspi(const a11y::Node& node) {
  switch (node.role) {
    case a11y::Role::Group: return kRolePanel;
    case a11y::Role::Button: return kRoleButton;
    case a11y::Role::CheckBox: return kRoleCheckBox;
    case a11y::Role::RadioButton: return kRoleRadioButton;
    case a11y::Role::Switch: return kRoleSwitch;
    case a11y::Role::TextField:
      return node.password ? kRolePasswordText : kRoleEntry;
    case a11y::Role::StaticText: return kRoleLabel;
    case a11y::Role::List: return kRoleList;
    case a11y::Role::ListItem: return kRoleListItem;
    case a11y::Role::ComboBox: return kRoleComboBox;
    case a11y::Role::Slider: return kRoleSlider;
    case a11y::Role::ProgressBar: return kRoleProgressBar;
    case a11y::Role::TabGroup: return kRolePageTabList;
    case a11y::Role::Tab: return kRolePageTab;
    case a11y::Role::Dialog: return kRoleDialog;
    case a11y::Role::Image: return kRoleImage;
    case a11y::Role::Tree: return kRoleTree;
    case a11y::Role::TreeItem: return kRoleTreeItem;
    case a11y::Role::MenuBar: return kRoleMenuBar;
    case a11y::Role::Menu: return kRoleMenu;
    case a11y::Role::MenuItem: return kRoleMenuItem;
  }
  return kRolePanel;
}

const char* role_name(uint32_t role) {
  switch (role) {
    case kRoleDialog: return "dialog";
    case kRoleFrame: return "frame";
    case kRoleWindow: return "window";
    case kRoleApplication: return "application";
    case kRoleButton: return "push button";
    case kRoleCheckBox: return "check box";
    case kRoleRadioButton: return "radio button";
    case kRoleSwitch: return "switch";
    case kRoleEntry: return "entry";
    case kRolePasswordText: return "password text";
    case kRoleLabel: return "label";
    case kRoleList: return "list";
    case kRoleListItem: return "list item";
    case kRoleComboBox: return "combo box";
    case kRoleSlider: return "slider";
    case kRoleProgressBar: return "progress bar";
    case kRolePageTabList: return "page tab list";
    case kRolePageTab: return "page tab";
    case kRoleImage: return "image";
    case kRoleTree: return "tree";
    case kRoleTreeItem: return "tree item";
    case kRoleMenuBar: return "menu bar";
    case kRoleMenu: return "menu";
    case kRoleMenuItem: return "menu item";
    case kRolePanel: return "panel";
  }
  return "unknown";
}

std::string node_path(uint64_t id) {
  return std::string(kRootPrefix) + "n" + std::to_string(id);
}

std::string window_path(uintptr_t key) {
  char buf[48];
  std::snprintf(buf, sizeof(buf), "%sw%llx", kRootPrefix,
                static_cast<unsigned long long>(key));
  return buf;
}

struct ActionInfo {
  a11y::Action action;
  const char* name;
  const char* localized;
  const char* description;
};

std::vector<ActionInfo> action_infos(const a11y::Node& node) {
  std::vector<ActionInfo> out;
  auto add = [&](a11y::Action action, const char* name, const char* localized,
                 const char* description) {
    if (a11y::has_action(node.actions, action))
      out.push_back({action, name, localized, description});
  };
  add(a11y::Action::Press, "click", "Click", "Clicks the control");
  add(a11y::Action::Toggle, "toggle", "Toggle", "Toggles the control");
  add(a11y::Action::Select, "select", "Select", "Selects the item");
  add(a11y::Action::Expand, "expand", "Expand", "Expands the control");
  add(a11y::Action::Collapse, "collapse", "Collapse",
      "Collapses the control");
  add(a11y::Action::Increment, "increment", "Increment",
      "Increases the value");
  add(a11y::Action::Decrement, "decrement", "Decrement",
      "Decreases the value");
  return out;
}

std::vector<std::string> interfaces_for(const Entry& e) {
  std::vector<std::string> out{kAccessible};
  if (e.is_root) {
    out.push_back(kApplication);
    return out;
  }
  out.push_back(kComponent);
  if (e.is_window) return out;
  if (!action_infos(e.node).empty()) out.push_back(kAction);
  if (e.node.has_range) out.push_back(kValue);
  if (e.node.role == a11y::Role::TextField) {
    out.push_back(kText);
    if (e.node.editable && !e.node.read_only &&
        a11y::has_action(e.node.actions, a11y::Action::SetValue))
      out.push_back(kEditableText);
  }
  if (e.node.role == a11y::Role::List || e.node.role == a11y::Role::Tree) {
    out.push_back(kSelection);
    out.push_back(kCollection);
  }
  return out;
}

std::vector<size_t> utf8_boundaries(const std::string& s) {
  std::vector<size_t> out;
  out.push_back(0);
  size_t i = 0;
  while (i < s.size()) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 :
                           (c >> 3) == 30 ? 4 : 1;
    if (i + len > s.size()) len = 1;
    i += len;
    out.push_back(i);
  }
  return out;
}

size_t byte_to_cp(const std::vector<size_t>& bounds, size_t byte) {
  auto it = std::lower_bound(bounds.begin(), bounds.end(), byte);
  if (it == bounds.end()) return bounds.empty() ? 0 : bounds.size() - 1;
  return static_cast<size_t>(it - bounds.begin());
}

uint32_t decode_cp(const std::string& s, size_t pos) {
  if (pos >= s.size()) return 0;
  unsigned char c = static_cast<unsigned char>(s[pos]);
  if (c < 0x80) return c;
  int len = (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
  uint32_t cp = c & (len == 2 ? 0x1f : len == 3 ? 0x0f : len == 4 ? 0x07 : 0x7f);
  for (int i = 1; i < len && pos + i < s.size(); ++i)
    cp = (cp << 6) | (static_cast<unsigned char>(s[pos + i]) & 0x3f);
  return cp;
}

std::string cp_slice(const std::string& s, const std::vector<size_t>& bounds,
                     int32_t start, int32_t end) {
  if (start < 0) start = 0;
  if (end < start) end = start;
  const size_t count = bounds.empty() ? 0 : bounds.size() - 1;
  if (static_cast<size_t>(start) > count) start = static_cast<int32_t>(count);
  if (static_cast<size_t>(end) > count) end = static_cast<int32_t>(count);
  const size_t a = bounds[static_cast<size_t>(start)];
  const size_t b = bounds[static_cast<size_t>(end)];
  return s.substr(a, b - a);
}

// libdbus aborts the process when given invalid UTF-8, and view text can
// come from anywhere, so invalid bytes are sent as U+FFFD.
void append_string(DBusMessageIter* it, const std::string& s) {
  const std::string clean = sanitize_utf8(s);
  const char* p = clean.c_str();
  dbus_message_iter_append_basic(it, DBUS_TYPE_STRING, &p);
}
void append_object_path(DBusMessageIter* it, const std::string& s) {
  const char* p = s.c_str();
  dbus_message_iter_append_basic(it, DBUS_TYPE_OBJECT_PATH, &p);
}
void append_int32(DBusMessageIter* it, int32_t v) {
  dbus_message_iter_append_basic(it, DBUS_TYPE_INT32, &v);
}
void append_uint32(DBusMessageIter* it, uint32_t v) {
  dbus_message_iter_append_basic(it, DBUS_TYPE_UINT32, &v);
}
void append_double(DBusMessageIter* it, double v) {
  dbus_message_iter_append_basic(it, DBUS_TYPE_DOUBLE, &v);
}
void append_bool(DBusMessageIter* it, bool v) {
  dbus_bool_t b = v ? TRUE : FALSE;
  dbus_message_iter_append_basic(it, DBUS_TYPE_BOOLEAN, &b);
}
void append_ref(DBusMessageIter* it, const std::string& name,
                const std::string& path) {
  DBusMessageIter st;
  dbus_message_iter_open_container(it, DBUS_TYPE_STRUCT, nullptr, &st);
  append_string(&st, name);
  append_object_path(&st, path);
  dbus_message_iter_close_container(it, &st);
}
void append_null_ref(DBusMessageIter* it) {
  append_ref(it, "", kNullPath);
}
void append_string_array(DBusMessageIter* it,
                         const std::vector<std::string>& values) {
  DBusMessageIter arr;
  dbus_message_iter_open_container(it, DBUS_TYPE_ARRAY, "s", &arr);
  for (const std::string& v : values) append_string(&arr, v);
  dbus_message_iter_close_container(it, &arr);
}
void append_state_array(DBusMessageIter* it, uint32_t lo, uint32_t hi) {
  DBusMessageIter arr;
  dbus_message_iter_open_container(it, DBUS_TYPE_ARRAY, "u", &arr);
  dbus_message_iter_append_basic(&arr, DBUS_TYPE_UINT32, &lo);
  dbus_message_iter_append_basic(&arr, DBUS_TYPE_UINT32, &hi);
  dbus_message_iter_close_container(it, &arr);
}
void append_empty_ss_dict(DBusMessageIter* it) {
  DBusMessageIter arr;
  dbus_message_iter_open_container(it, DBUS_TYPE_ARRAY, "{ss}", &arr);
  dbus_message_iter_close_container(it, &arr);
}

void append_empty_dict(DBusMessageIter* it) {
  DBusMessageIter dict;
  dbus_message_iter_open_container(it, DBUS_TYPE_ARRAY, "{sv}", &dict);
  dbus_message_iter_close_container(it, &dict);
}

DBusMessage* state_changed_signal(const std::string& path, const char* state,
                                  bool value) {
  DBusMessage* msg =
      dbus_message_new_signal(path.c_str(), "org.a11y.atspi.Event.Object",
                              "StateChanged");
  if (!msg) return nullptr;
  DBusMessageIter it;
  dbus_message_iter_init_append(msg, &it);
  append_string(&it, state);
  append_int32(&it, value ? 1 : 0);
  append_int32(&it, 0);
  DBusMessageIter var;
  dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "i", &var);
  append_int32(&var, 0);
  dbus_message_iter_close_container(&it, &var);
  append_empty_dict(&it);
  return msg;
}

DBusMessage* window_event_signal(const std::string& path, const char* member) {
  DBusMessage* msg =
      dbus_message_new_signal(path.c_str(), "org.a11y.atspi.Event.Window",
                              member);
  if (!msg) return nullptr;
  DBusMessageIter it;
  dbus_message_iter_init_append(msg, &it);
  append_string(&it, "");
  append_int32(&it, 0);
  append_int32(&it, 0);
  DBusMessageIter var;
  dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "s", &var);
  append_string(&var, "0");
  dbus_message_iter_close_container(&it, &var);
  append_empty_dict(&it);
  return msg;
}

void send_messages(DBusConnection* conn,
                   std::vector<DBusMessage*>& messages) {
  for (DBusMessage* msg : messages) {
    if (conn) dbus_connection_send(conn, msg, nullptr);
    dbus_message_unref(msg);
  }
  messages.clear();
}

std::pair<uint32_t, uint32_t> states_for(const Entry& e) {
  uint32_t lo = 0;
  uint32_t hi = 0;
  auto set = [&](uint32_t s) {
    if (s < 32) lo |= (1u << s);
    else hi |= (1u << (s - 32));
  };
  set(kStateShowing);
  set(kStateVisible);
  if (e.is_window && e.active) set(kStateActive);
  if (e.node.enabled) {
    set(kStateEnabled);
    set(kStateSensitive);
  }
  if (a11y::has_action(e.node.actions, a11y::Action::Focus))
    set(kStateFocusable);
  if (e.node.focused) set(kStateFocused);
  if (e.node.checkable) set(kStateCheckable);
  if (e.node.mixed) set(kStateIndeterminate);
  else if (e.node.checked) set(kStateChecked);
  if (e.node.selected) {
    set(kStateSelectable);
    set(kStateSelected);
  }
  if (e.node.expandable) {
    set(kStateExpandable);
    set(e.node.expanded ? kStateExpanded : kStateCollapsed);
  }
  if (e.node.editable) set(kStateEditable);
  if (e.node.read_only) set(kStateReadOnly);
  if (e.node.modal) set(kStateModal);
  if (e.node.default_action) set(kStateIsDefault);
  if (e.node.role == a11y::Role::TextField) {
    set(kStateSingleLine);
    if (e.node.has_text_selection) set(kStateSelectableText);
  }
  if (e.node.role == a11y::Role::Slider ||
      e.node.role == a11y::Role::ProgressBar)
    set(kStateHorizontal);
  return {lo, hi};
}

struct PixelRect {
  int32_t x = 0;
  int32_t y = 0;
  int32_t w = 0;
  int32_t h = 0;
};

PixelRect extents_for(const Snapshot& snap, const Entry& e,
                      uint32_t coord_type) {
  const float scale = e.scale > 0.0f ? e.scale : 1.0f;
  float bx = e.node.bounds.x;
  float by = e.node.bounds.y;
  const float bw = e.node.bounds.w;
  const float bh = e.node.bounds.h;
  float ox = 0.0f;
  float oy = 0.0f;
  if (coord_type == 0) {
    ox = static_cast<float>(e.origin_x);
    oy = static_cast<float>(e.origin_y);
  } else if (coord_type == 2 && e.parent >= 0) {
    bx -= snap.entries[static_cast<size_t>(e.parent)].node.bounds.x;
    by -= snap.entries[static_cast<size_t>(e.parent)].node.bounds.y;
  }
  PixelRect r;
  r.x = static_cast<int32_t>(std::lround(ox + bx * scale));
  r.y = static_cast<int32_t>(std::lround(oy + by * scale));
  r.w = static_cast<int32_t>(std::lround(bw * scale));
  r.h = static_cast<int32_t>(std::lround(bh * scale));
  return r;
}

void to_logical_point(const Snapshot& snap, const Entry& e, int32_t x,
                      int32_t y, uint32_t coord_type, float* lx, float* ly) {
  const float scale = e.scale > 0.0f ? e.scale : 1.0f;
  float px = static_cast<float>(x);
  float py = static_cast<float>(y);
  if (coord_type == 0) {
    px -= static_cast<float>(e.origin_x);
    py -= static_cast<float>(e.origin_y);
  } else if (coord_type == 2 && e.parent >= 0) {
    const Entry& p = snap.entries[static_cast<size_t>(e.parent)];
    px = px / scale + p.node.bounds.x;
    py = py / scale + p.node.bounds.y;
    *lx = px;
    *ly = py;
    return;
  }
  *lx = px / scale;
  *ly = py / scale;
}

bool contains_point(const Snapshot& snap, const Entry& e, int32_t x, int32_t y,
                    uint32_t coord_type) {
  float lx = 0.0f;
  float ly = 0.0f;
  to_logical_point(snap, e, x, y, coord_type, &lx, &ly);
  const Rect& b = e.node.bounds;
  return lx >= b.x && lx < b.x + b.w && ly >= b.y && ly < b.y + b.h;
}

size_t deepest_at_point(const Snapshot& snap, size_t idx, float lx,
                        float ly) {
  const Entry& e = snap.entries[idx];
  for (auto it = e.children.rbegin(); it != e.children.rend(); ++it) {
    const Entry& c = snap.entries[*it];
    const Rect& b = c.node.bounds;
    if (lx >= b.x && lx < b.x + b.w && ly >= b.y && ly < b.y + b.h)
      return deepest_at_point(snap, *it, lx, ly);
  }
  return idx;
}

bool iter_read_string(DBusMessageIter* it, std::string* out) {
  if (dbus_message_iter_get_arg_type(it) != DBUS_TYPE_STRING) return false;
  const char* s = nullptr;
  dbus_message_iter_get_basic(it, &s);
  *out = s ? s : "";
  return true;
}

bool read_two_strings(DBusMessage* msg, std::string* a, std::string* b) {
  DBusMessageIter it;
  if (!dbus_message_iter_init(msg, &it)) return false;
  if (!iter_read_string(&it, a)) return false;
  if (!dbus_message_iter_next(&it) || !iter_read_string(&it, b)) return false;
  return true;
}

bool read_one_int32(DBusMessage* msg, int32_t* out) {
  DBusMessageIter it;
  if (!dbus_message_iter_init(msg, &it)) return false;
  if (dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_INT32) return false;
  dbus_message_iter_get_basic(&it, out);
  return true;
}

bool read_one_uint32(DBusMessage* msg, uint32_t* out) {
  DBusMessageIter it;
  if (!dbus_message_iter_init(msg, &it)) return false;
  if (dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_UINT32) return false;
  dbus_message_iter_get_basic(&it, out);
  return true;
}

bool read_two_int32(DBusMessage* msg, int32_t* a, int32_t* b) {
  DBusMessageIter it;
  if (!dbus_message_iter_init(msg, &it)) return false;
  if (dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_INT32) return false;
  dbus_message_iter_get_basic(&it, a);
  if (!dbus_message_iter_next(&it)) return false;
  if (dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_INT32) return false;
  dbus_message_iter_get_basic(&it, b);
  return true;
}

const char* property_signature(const std::string& iface,
                               const std::string& prop) {
  if (iface == kAccessible) {
    if (prop == "Name" || prop == "Description" || prop == "Locale" ||
        prop == "AccessibleId" || prop == "HelpText")
      return "s";
    if (prop == "Parent") return "(so)";
    if (prop == "ChildCount") return "i";
  } else if (iface == kApplication) {
    if (prop == "ToolkitName" || prop == "Version" ||
        prop == "AtspiVersion")
      return "s";
    if (prop == "Id") return "i";
  } else if (iface == kAction) {
    if (prop == "NActions") return "i";
  } else if (iface == kValue) {
    if (prop == "MinimumValue" || prop == "MaximumValue" ||
        prop == "MinimumIncrement" || prop == "CurrentValue")
      return "d";
    if (prop == "Text") return "s";
  } else if (iface == kText) {
    if (prop == "CharacterCount" || prop == "CaretOffset") return "i";
  } else if (iface == kSelection) {
    if (prop == "NSelectedChildren") return "i";
    if (prop == "version") return "u";
  } else if (iface == kCollection) {
    if (prop == "version") return "u";
  }
  return nullptr;
}

std::vector<std::string> property_names(const std::string& iface) {
  if (iface == kAccessible)
    return {"Name", "Description", "Parent", "ChildCount", "Locale",
            "AccessibleId", "HelpText"};
  if (iface == kApplication)
    return {"ToolkitName", "Version", "AtspiVersion", "Id"};
  if (iface == kAction) return {"NActions"};
  if (iface == kValue)
    return {"MinimumValue", "MaximumValue", "MinimumIncrement",
            "CurrentValue", "Text"};
  if (iface == kText) return {"CharacterCount", "CaretOffset"};
  if (iface == kSelection) return {"NSelectedChildren", "version"};
  if (iface == kCollection) return {"version"};
  return {};
}

std::vector<size_t> selection_children(const Snapshot& snap,
                                       const Entry& e) {
  std::vector<size_t> out;
  for (const size_t child : e.children) {
    if (child < snap.entries.size() && snap.entries[child].node.selected)
      out.push_back(child);
  }
  return out;
}

void append_property_value(DBusMessageIter* it, const Snapshot& snap,
                           const std::string& self_name, size_t idx,
                           const std::string& iface, const std::string& prop,
                           int32_t app_id) {
  const Entry& e = snap.entries[idx];
  if (iface == kAccessible) {
    if (prop == "Name") {
      append_string(it, e.node.name);
    } else if (prop == "Description") {
      append_string(it, e.node.description);
    } else if (prop == "Parent") {
      if (e.parent >= 0 && static_cast<size_t>(e.parent) < snap.entries.size())
        append_ref(it, self_name,
                   snap.entries[static_cast<size_t>(e.parent)].path);
      else
        append_null_ref(it);
    } else if (prop == "ChildCount") {
      append_int32(it, static_cast<int32_t>(e.children.size()));
    } else if (prop == "Locale") {
      append_string(it, "C");
    } else if (prop == "AccessibleId") {
      append_string(it, e.node.id ? std::to_string(e.node.id) : std::string{});
    } else if (prop == "HelpText") {
      append_string(it, e.node.description);
    }
  } else if (iface == kApplication) {
    if (prop == "ToolkitName") append_string(it, "KumikoKit");
    else if (prop == "Version") append_string(it, "0.1");
    else if (prop == "AtspiVersion") append_string(it, "2.1");
    else if (prop == "Id") append_int32(it, app_id);
  } else if (iface == kAction) {
    if (prop == "NActions")
      append_int32(it, static_cast<int32_t>(action_infos(e.node).size()));
  } else if (iface == kValue) {
    if (prop == "MinimumValue") append_double(it, e.node.min_value);
    else if (prop == "MaximumValue") append_double(it, e.node.max_value);
    else if (prop == "MinimumIncrement") {
      const double inc = e.node.step > 0.0
                             ? e.node.step
                             : (e.node.max_value - e.node.min_value) / 10.0;
      append_double(it, inc);
    } else if (prop == "CurrentValue") {
      append_double(it, e.node.range_value);
    } else if (prop == "Text") {
      append_string(it, e.node.value);
    }
  } else if (iface == kText) {
    if (prop == "CharacterCount") {
      const auto bounds = utf8_boundaries(e.node.value);
      append_int32(it, static_cast<int32_t>(bounds.size() - 1));
    } else if (prop == "CaretOffset") {
      const auto bounds = utf8_boundaries(e.node.value);
      const size_t caret = e.node.has_text_selection ? e.node.selection_end : 0;
      append_int32(it, static_cast<int32_t>(byte_to_cp(bounds, caret)));
    }
  } else if (iface == kSelection) {
    if (prop == "NSelectedChildren")
      append_int32(it,
                   static_cast<int32_t>(selection_children(snap, e).size()));
    else if (prop == "version")
      append_uint32(it, 1);
  } else if (iface == kCollection) {
    if (prop == "version") append_uint32(it, 1);
  }
}

struct CollectionRule {
  std::vector<uint32_t> states;
  int32_t state_match = 0;
  std::map<std::string, std::string> attributes;
  int32_t attribute_match = 0;
  std::vector<uint32_t> roles;
  int32_t role_match = 0;
  std::vector<std::string> interfaces;
  int32_t interface_match = 0;
  bool invert = false;
};

bool iter_read_i32(DBusMessageIter* it, int32_t* out) {
  if (dbus_message_iter_get_arg_type(it) != DBUS_TYPE_INT32) return false;
  dbus_message_iter_get_basic(it, out);
  return true;
}

bool iter_read_u32(DBusMessageIter* it, uint32_t* out) {
  if (dbus_message_iter_get_arg_type(it) != DBUS_TYPE_UINT32) return false;
  dbus_message_iter_get_basic(it, out);
  return true;
}

bool iter_read_bool(DBusMessageIter* it, bool* out) {
  if (dbus_message_iter_get_arg_type(it) != DBUS_TYPE_BOOLEAN) return false;
  dbus_bool_t value = FALSE;
  dbus_message_iter_get_basic(it, &value);
  *out = value != FALSE;
  return true;
}

bool iter_read_i32_array(DBusMessageIter* it, std::vector<uint32_t>* out) {
  if (dbus_message_iter_get_arg_type(it) != DBUS_TYPE_ARRAY) return false;
  DBusMessageIter arr;
  dbus_message_iter_recurse(it, &arr);
  while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_INT32) {
    int32_t value = 0;
    dbus_message_iter_get_basic(&arr, &value);
    out->push_back(static_cast<uint32_t>(value));
    if (!dbus_message_iter_next(&arr)) break;
  }
  return true;
}

bool iter_read_string_array(DBusMessageIter* it,
                            std::vector<std::string>* out) {
  if (dbus_message_iter_get_arg_type(it) != DBUS_TYPE_ARRAY) return false;
  DBusMessageIter arr;
  dbus_message_iter_recurse(it, &arr);
  while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRING) {
    const char* value = nullptr;
    dbus_message_iter_get_basic(&arr, &value);
    out->push_back(value ? value : "");
    if (!dbus_message_iter_next(&arr)) break;
  }
  return true;
}

bool iter_read_string_dict(DBusMessageIter* it,
                           std::map<std::string, std::string>* out) {
  if (dbus_message_iter_get_arg_type(it) != DBUS_TYPE_ARRAY) return false;
  DBusMessageIter arr;
  dbus_message_iter_recurse(it, &arr);
  while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_DICT_ENTRY) {
    DBusMessageIter entry;
    dbus_message_iter_recurse(&arr, &entry);
    std::string key;
    std::string value;
    if (!iter_read_string(&entry, &key)) return false;
    if (!dbus_message_iter_next(&entry) || !iter_read_string(&entry, &value))
      return false;
    (*out)[key] = value;
    if (!dbus_message_iter_next(&arr)) break;
  }
  return true;
}

bool parse_collection_rule(DBusMessageIter* args, CollectionRule* rule,
                           uint32_t* sortby, int32_t* count, bool* traverse) {
  if (dbus_message_iter_get_arg_type(args) != DBUS_TYPE_STRUCT) return false;
  DBusMessageIter st;
  dbus_message_iter_recurse(args, &st);
  if (!iter_read_i32_array(&st, &rule->states)) return false;
  if (!dbus_message_iter_next(&st) ||
      !iter_read_i32(&st, &rule->state_match))
    return false;
  if (!dbus_message_iter_next(&st) ||
      !iter_read_string_dict(&st, &rule->attributes))
    return false;
  if (!dbus_message_iter_next(&st) ||
      !iter_read_i32(&st, &rule->attribute_match))
    return false;
  if (!dbus_message_iter_next(&st) || !iter_read_i32_array(&st, &rule->roles))
    return false;
  if (!dbus_message_iter_next(&st) || !iter_read_i32(&st, &rule->role_match))
    return false;
  if (!dbus_message_iter_next(&st) ||
      !iter_read_string_array(&st, &rule->interfaces))
    return false;
  if (!dbus_message_iter_next(&st) ||
      !iter_read_i32(&st, &rule->interface_match))
    return false;
  if (!dbus_message_iter_next(&st) || !iter_read_bool(&st, &rule->invert))
    return false;
  if (!dbus_message_iter_next(args) || !iter_read_u32(args, sortby))
    return false;
  if (!dbus_message_iter_next(args) || !iter_read_i32(args, count))
    return false;
  if (!dbus_message_iter_next(args) || !iter_read_bool(args, traverse))
    return false;
  return true;
}

bool bitset_group_match(const std::vector<uint32_t>& candidate,
                        const std::vector<uint32_t>& required,
                        int32_t match_type) {
  bool any = false;
  bool all = true;
  bool required_empty = true;
  bool candidate_empty = true;
  const size_t words = std::max(candidate.size(), required.size());
  for (size_t i = 0; i < words; ++i) {
    const uint32_t have = i < candidate.size() ? candidate[i] : 0;
    const uint32_t want = i < required.size() ? required[i] : 0;
    if (have) candidate_empty = false;
    if (want) required_empty = false;
    if ((have & want) != 0) any = true;
    if ((have & want) != want) all = false;
  }
  switch (match_type) {
    case 1: return all;           // ALL
    case 2: return required_empty || any;  // ANY
    case 3: return !any;          // NONE
    case 4: return required_empty ? candidate_empty : all;  // EMPTY
    default: return true;         // INVALID: no constraint
  }
}

std::map<std::string, std::string> entry_attributes(const Entry& e) {
  std::map<std::string, std::string> out;
  if (e.node.item_count > 0 && e.role == kRoleListItem) {
    out["posinset"] = std::to_string(e.node.index_in_set + 1);
    out["setsize"] = std::to_string(e.node.item_count);
  }
  return out;
}

bool strings_group_match(const std::vector<std::string>& candidate,
                         const std::vector<std::string>& required,
                         int32_t match_type) {
  const auto has = [&](const std::string& value) {
    return std::find(candidate.begin(), candidate.end(), value) !=
           candidate.end();
  };
  bool any = false;
  bool all = true;
  for (const std::string& value : required) {
    if (has(value))
      any = true;
    else
      all = false;
  }
  switch (match_type) {
    case 1: return required.empty() || all;
    case 2: return required.empty() || any;
    case 3: return !any;
    case 4: return required.empty() ? candidate.empty() : all;
    default: return true;
  }
}

bool rule_matches(const CollectionRule& rule, const Entry& e) {
  std::vector<uint32_t> states;
  const auto state = states_for(e);
  states.push_back(state.first);
  states.push_back(state.second);
  std::vector<uint32_t> roles;
  const size_t role_word = e.role / 32;
  roles.resize(role_word + 1, 0);
  roles[role_word] = 1u << (e.role % 32);
  const auto attrs = entry_attributes(e);
  const auto ifaces = interfaces_for(e);
  bool states_match = bitset_group_match(states, rule.states, rule.state_match);
  bool roles_match = bitset_group_match(roles, rule.roles, rule.role_match);
  bool attrs_match = true;
  {
    // Compare maps directly for the common ALL/ANY/NONE/EMPTY modes.
    bool all_attrs = true;
    bool any_attrs = false;
    for (const auto& [k, v] : rule.attributes) {
      auto it = attrs.find(k);
      if (it != attrs.end() && it->second == v)
        any_attrs = true;
      else
        all_attrs = false;
    }
    switch (rule.attribute_match) {
      case 1: attrs_match = rule.attributes.empty() || all_attrs; break;
      case 2: attrs_match = rule.attributes.empty() || any_attrs; break;
      case 3: attrs_match = !any_attrs; break;
      case 4:
        attrs_match = rule.attributes.empty() ? attrs.empty() : all_attrs;
        break;
      default: attrs_match = true; break;
    }
  }
  bool interfaces_match =
      strings_group_match(ifaces, rule.interfaces, rule.interface_match);
  bool result =
      states_match && roles_match && attrs_match && interfaces_match;
  return rule.invert ? !result : result;
}

struct FocusAnnouncement {
  bool pending = false;
  uintptr_t key = 0;
  uint64_t generation = 0;
  uint64_t baseline = 0;
};

class Bridge {
 public:
  friend class AtspiChangeSink;
  bool enabled() const { return !failed_.load(); }

  void publish(uintptr_t key, WindowDelegate* delegate, std::string title,
               int origin_x, int origin_y, float scale, a11y::Node tree) {
    if (!failed_.load()) enable_atspi_sink();
    bool start_thread = false;
    FocusAnnouncement announcement;
    DBusConnection* send_conn = nullptr;
    std::vector<DBusMessage*> messages;
    {
      std::lock_guard<std::mutex> lock(mu_);
      WindowState& w = windows_[key];
      w.delegate = delegate;
      w.title = std::move(title);
      w.origin_x = origin_x;
      w.origin_y = origin_y;
      w.scale = scale > 0.0f ? scale : 1.0f;
      w.tree = std::move(tree);
      snapshot_ = rebuild_locked();
      if (!baseline_snapshot_) baseline_snapshot_ = snapshot_;
      if (key == active_window_ && signaled_active_ != key) {
        if (conn_ && events_loaded_) {
          append_focus_signals_locked(key, true, conn_, messages);
          signaled_active_ = key;
          pending_activation_key_ = 0;
          announcement = prepare_focus_announcement_locked(key);
        } else {
          pending_activation_key_ = key;
        }
      }
      if (conn_ && !messages.empty()) {
        send_conn = conn_;
        dbus_connection_ref(send_conn);
      }
      if (!thread_started_.exchange(true)) start_thread = true;
    }
    send_messages(send_conn, messages);
    if (send_conn) dbus_connection_unref(send_conn);
    if (announcement.pending) schedule_focus_announcement(announcement);
    if (start_thread) {
      dbus_threads_init_default();
      thread_ = std::thread([this] { run_thread(); });
    }
  }

  void set_title(uintptr_t key, const std::string& title) {
    const std::string clean = sanitize_window_title(title);
    DBusConnection* send_conn = nullptr;
    DBusMessage* message = nullptr;
    {
      std::lock_guard<std::mutex> lock(mu_);
      auto it = windows_.find(key);
      if (it == windows_.end() || it->second.title == clean) return;
      it->second.title = clean;
      snapshot_ = rebuild_locked();
      if (!conn_ || !watches_locked("property-change", "accessible-name"))
        return;
      const std::string path = window_path(key);
      message = dbus_message_new_signal(
          path.c_str(), "org.a11y.atspi.Event.Object", "PropertyChange");
      if (!message) return;
      DBusMessageIter args;
      dbus_message_iter_init_append(message, &args);
      append_string(&args, "accessible-name");
      append_int32(&args, 0);
      append_int32(&args, 0);
      DBusMessageIter var;
      dbus_message_iter_open_container(&args, DBUS_TYPE_VARIANT, "s", &var);
      append_string(&var, clean);
      dbus_message_iter_close_container(&args, &var);
      append_empty_dict(&args);
      send_conn = conn_;
      dbus_connection_ref(send_conn);
    }
    if (message) {
      dbus_connection_send(send_conn, message, nullptr);
      dbus_message_unref(message);
      dbus_connection_unref(send_conn);
    }
  }

  void remove(uintptr_t key) {
    bool empty = false;
    DBusConnection* send_conn = nullptr;
    std::vector<DBusMessage*> messages;
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (signaled_active_ == key) {
        append_focus_signals_locked(key, false, conn_, messages);
        signaled_active_ = 0;
      }
      if (pending_activation_key_ == key) pending_activation_key_ = 0;
      if (active_window_ == key) {
        active_window_ = 0;
        ++active_generation_;
      }
      focus_event_counts_.erase(key);
      windows_.erase(key);
      snapshot_ = rebuild_locked();
      baseline_snapshot_ = snapshot_;
      empty = windows_.empty();
      if (conn_ && !messages.empty()) {
        send_conn = conn_;
        dbus_connection_ref(send_conn);
      }
    }
    send_messages(send_conn, messages);
    if (send_conn) dbus_connection_unref(send_conn);
    if (empty) disable_atspi_sink();
  }

  void set_active(uintptr_t key) {
    FocusAnnouncement announcement;
    DBusConnection* send_conn = nullptr;
    std::vector<DBusMessage*> messages;
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (active_window_ == key) return;
      const uintptr_t old_signaled = signaled_active_;
      active_window_ = key;
      ++active_generation_;
      snapshot_ = rebuild_locked();
      if (old_signaled != 0 && old_signaled != key &&
          windows_.count(old_signaled) != 0) {
        append_focus_signals_locked(old_signaled, false, conn_, messages);
      }
      signaled_active_ = 0;
      pending_activation_key_ = 0;
      if (key != 0 && windows_.count(key) != 0) {
        if (conn_ && events_loaded_) {
          append_focus_signals_locked(key, true, conn_, messages);
          signaled_active_ = key;
          announcement = prepare_focus_announcement_locked(key);
        } else {
          pending_activation_key_ = key;
        }
      }
      if (conn_ && !messages.empty()) {
        send_conn = conn_;
        dbus_connection_ref(send_conn);
      }
    }
    send_messages(send_conn, messages);
    if (send_conn) dbus_connection_unref(send_conn);
    if (announcement.pending) schedule_focus_announcement(announcement);
  }

  void clear_active(uintptr_t key) {
    if (key == 0) return;
    DBusConnection* send_conn = nullptr;
    std::vector<DBusMessage*> messages;
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (active_window_ != key) return;
      active_window_ = 0;
      ++active_generation_;
      snapshot_ = rebuild_locked();
      if (signaled_active_ == key) {
        append_focus_signals_locked(key, false, conn_, messages);
        signaled_active_ = 0;
      }
      if (pending_activation_key_ == key) pending_activation_key_ = 0;
      if (conn_ && !messages.empty()) {
        send_conn = conn_;
        dbus_connection_ref(send_conn);
      }
    }
    send_messages(send_conn, messages);
    if (send_conn) dbus_connection_unref(send_conn);
  }

  ~Bridge() {
    stop_.store(true);
    if (thread_.joinable()) thread_.join();
  }

 private:
  struct ActionRequest {
    uintptr_t window_key;
    uint64_t node_id;
    a11y::Action action;
    std::string value;
    double number;
  };

  std::shared_ptr<const Snapshot> rebuild_locked() {
    auto snap = std::make_shared<Snapshot>();
    Entry root;
    root.path = kRootPath;
    root.role = kRoleApplication;
    root.is_root = true;
    root.parent = -1;
    root.index_in_parent = -1;
    root.node.enabled = true;
    if (!windows_.empty()) {
      const std::string& title = windows_.begin()->second.title;
      root.node.name = title.empty() ? "KumikoKit" : title;
    } else {
      root.node.name = "KumikoKit";
    }
    snap->entries.push_back(root);
    for (const auto& [key, w] : windows_) {
      Entry win;
      win.path = window_path(key);
      win.role = kRoleFrame;
      win.is_window = true;
      win.active = key == active_window_;
      win.window_key = key;
      win.scale = w.scale;
      win.origin_x = w.origin_x;
      win.origin_y = w.origin_y;
      win.node.name = w.title;
      win.node.bounds = w.tree.bounds;
      win.node.enabled = true;
      win.parent = 0;
      win.index_in_parent =
          static_cast<int32_t>(snap->entries[0].children.size());
      const size_t win_idx = snap->entries.size();
      snap->entries.push_back(win);
      snap->entries[0].children.push_back(win_idx);
      for (size_t i = 0; i < w.tree.children.size(); ++i) {
        add_node(*snap, w.tree.children[i], win_idx, static_cast<int32_t>(i),
                 key, w.scale, w.origin_x, w.origin_y);
      }
    }
    for (size_t i = 0; i < snap->entries.size(); ++i)
      snap->by_path.emplace(snap->entries[i].path, i);
    return snap;
  }

  static void add_node(Snapshot& snap, const a11y::Node& node, size_t parent,
                       int32_t index, uintptr_t window_key, float scale,
                       int origin_x, int origin_y) {
    Entry e;
    e.path = node_path(node.id);
    e.node = copy_node_fields(node);
    e.role = role_to_atspi(node);
    e.parent = static_cast<int>(parent);
    e.index_in_parent = index;
    e.window_key = window_key;
    e.scale = scale;
    e.origin_x = origin_x;
    e.origin_y = origin_y;
    const size_t idx = snap.entries.size();
    snap.entries.push_back(std::move(e));
    snap.entries[parent].children.push_back(idx);
    for (size_t i = 0; i < node.children.size(); ++i)
      add_node(snap, node.children[i], idx, static_cast<int32_t>(i),
               window_key, scale, origin_x, origin_y);
  }

  static std::string normalize_event_part(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (char ch : value) {
      if (ch == '-') continue;
      if (ch >= 'A' && ch <= 'Z')
        ch = static_cast<char>(ch - 'A' + 'a');
      out.push_back(ch);
    }
    return out;
  }

  bool event_registered_locked(const char* category, const char* major,
                               const char* detail = nullptr) const {
    const std::string wanted_category = normalize_event_part(category);
    const std::string wanted_major = normalize_event_part(major);
    const std::string wanted_detail =
        detail ? normalize_event_part(detail) : std::string();
    for (const auto& [bus, events] : registered_events_) {
      (void)bus;
      for (const std::string& raw : events) {
        std::vector<std::string_view> parts;
        std::string_view view(raw);
        size_t start = 0;
        while (start <= view.size()) {
          const size_t colon = view.find(':', start);
          if (colon == std::string_view::npos) {
            parts.push_back(view.substr(start));
            break;
          }
          parts.push_back(view.substr(start, colon - start));
          start = colon + 1;
        }
        if (parts.size() == 1) {
          if (normalize_event_part(parts[0]) == wanted_category) return true;
          continue;
        }
        if (parts.size() < 2 ||
            normalize_event_part(parts[0]) != wanted_category ||
            normalize_event_part(parts[1]) != wanted_major)
          continue;
        if (!detail) return true;
        const std::string_view minor =
            parts.size() > 2 ? parts[2] : std::string_view{};
        const std::string_view extra =
            parts.size() > 3 ? parts[3] : std::string_view{};
        const bool minor_matches =
            minor.empty() || normalize_event_part(minor) == wanted_detail;
        const bool extra_matches =
            extra.empty() || normalize_event_part(extra) == wanted_detail;
        const bool have_specific_minor = !minor.empty() || !extra.empty();
        if (minor_matches && extra_matches && have_specific_minor)
          return true;
        if (minor.empty() && extra.empty()) return true;
      }
    }
    return false;
  }

  bool watches_locked(const char* major, const char* detail = nullptr) const {
    return event_registered_locked("object", major, detail);
  }

  void append_focus_signals_locked(
      uintptr_t key, bool active, DBusConnection* conn,
      std::vector<DBusMessage*>& messages) const {
    if (!conn || key == 0) return;
    const std::string path = window_path(key);
    if (event_registered_locked("object", "state-changed", "active")) {
      if (DBusMessage* msg = state_changed_signal(path, "active", active))
        messages.push_back(msg);
    }
    const char* member = active ? "Activate" : "Deactivate";
    if (event_registered_locked("window", active ? "activate" : "deactivate")) {
      if (DBusMessage* msg = window_event_signal(path, member))
        messages.push_back(msg);
    }
  }

  uint64_t focus_event_count_locked(uintptr_t key) const {
    const auto it = focus_event_counts_.find(key);
    return it == focus_event_counts_.end() ? 0 : it->second;
  }

  FocusAnnouncement prepare_focus_announcement_locked(uintptr_t key) {
    FocusAnnouncement announcement;
    if (key == 0 ||
        !event_registered_locked("object", "state-changed", "focused"))
      return announcement;
    announcement.pending = true;
    announcement.key = key;
    announcement.generation = active_generation_;
    announcement.baseline = focus_event_count_locked(key);
    return announcement;
  }

  void schedule_focus_announcement(const FocusAnnouncement& announcement) {
    if (!announcement.pending) return;
    post_to_ui([this, announcement] { announce_focus(announcement); });
  }

  bool request_pending_focus_flush_locked() {
    if (!events_loaded_ || pending_activation_key_ == 0 ||
        pending_flush_scheduled_)
      return false;
    pending_flush_scheduled_ = true;
    return true;
  }

  void flush_pending_focus() {
    FocusAnnouncement announcement;
    DBusConnection* send_conn = nullptr;
    std::vector<DBusMessage*> messages;
    {
      std::lock_guard<std::mutex> lock(mu_);
      pending_flush_scheduled_ = false;
      const uintptr_t key = pending_activation_key_;
      if (key == 0 || active_window_ != key || windows_.count(key) == 0 ||
          signaled_active_ == key || !events_loaded_ || !conn_)
        return;
      append_focus_signals_locked(key, true, conn_, messages);
      signaled_active_ = key;
      pending_activation_key_ = 0;
      announcement = prepare_focus_announcement_locked(key);
      if (!messages.empty()) {
        send_conn = conn_;
        dbus_connection_ref(send_conn);
      }
    }
    send_messages(send_conn, messages);
    if (send_conn) dbus_connection_unref(send_conn);
    if (announcement.pending) schedule_focus_announcement(announcement);
  }

  void announce_focus(const FocusAnnouncement& announcement) {
    a11y::flush_changes();
    DBusConnection* send_conn = nullptr;
    DBusMessage* message = nullptr;
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (active_window_ != announcement.key ||
          active_generation_ != announcement.generation ||
          windows_.count(announcement.key) == 0)
        return;
      if (!event_registered_locked("object", "state-changed", "focused"))
        return;
      if (focus_event_count_locked(announcement.key) !=
          announcement.baseline)
        return;
      if (!conn_ || !snapshot_) return;
      const Entry* focused = nullptr;
      for (const Entry& entry : snapshot_->entries) {
        if (entry.window_key == announcement.key && !entry.is_window &&
            !entry.is_root && entry.node.focused) {
          focused = &entry;
          break;
        }
      }
      if (!focused) return;
      message = state_changed_signal(focused->path, "focused", true);
      if (!message) return;
      send_conn = conn_;
      dbus_connection_ref(send_conn);
    }
    dbus_connection_send(send_conn, message, nullptr);
    dbus_message_unref(message);
    dbus_connection_unref(send_conn);
  }

  void emit_changes(const std::vector<a11y::ChangeEvent>& events) {
    if (events.empty()) return;
    std::shared_ptr<const Snapshot> old_snap;
    std::set<uintptr_t> changed_windows;
    bool unknown_event = false;
    {
      std::lock_guard<std::mutex> lock(mu_);
      old_snap = baseline_snapshot_ ? baseline_snapshot_ : snapshot_;
      if (old_snap) {
        for (const a11y::ChangeEvent& event : events) {
          const std::string path = node_path(event.node_id);
          const auto found = old_snap->by_path.find(path);
          if (found == old_snap->by_path.end()) {
            unknown_event = true;
            continue;
          }
          const uintptr_t key = old_snap->entries[found->second].window_key;
          if (key != 0) changed_windows.insert(key);
        }
      } else {
        unknown_event = true;
      }
    }
    // Refresh only the windows that own a changed node; events on nodes
    // outside the cached tree (new or unexposed parents) refresh all.
    std::vector<std::pair<uintptr_t, WindowDelegate*>> delegates;
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (unknown_event) {
        for (const auto& [key, w] : windows_) {
          if (w.delegate) delegates.push_back({key, w.delegate});
        }
      } else {
        for (uintptr_t key : changed_windows) {
          auto it = windows_.find(key);
          if (it != windows_.end() && it->second.delegate)
            delegates.push_back({key, it->second.delegate});
        }
      }
    }
    for (auto& [key, delegate] : delegates) {
      a11y::Node tree = delegate->on_a11y_snapshot();
      std::lock_guard<std::mutex> lock(mu_);
      auto it = windows_.find(key);
      if (it != windows_.end()) it->second.tree = std::move(tree);
    }

    DBusConnection* send_conn = nullptr;
    std::vector<DBusMessage*> messages;
    {
      std::lock_guard<std::mutex> lock(mu_);
      const auto new_snap = rebuild_locked();
      snapshot_ = new_snap;
      baseline_snapshot_ = new_snap;
      if (conn_) {
        send_conn = conn_;
        dbus_connection_ref(send_conn);
      }
      if (!send_conn) return;
      const std::string bus_name = self_name();
      const auto signal = [&](const std::string& path, const char* member) {
        return dbus_message_new_signal(path.c_str(),
                                       "org.a11y.atspi.Event.Object", member);
      };
      for (const a11y::ChangeEvent& event : events) {
        const std::string path = node_path(event.node_id);
        const Entry* old_entry = nullptr;
        if (old_snap) {
          const auto found = old_snap->by_path.find(path);
          if (found != old_snap->by_path.end())
            old_entry = &old_snap->entries[found->second];
        }
        const Entry* new_entry = nullptr;
        const auto new_found = new_snap->by_path.find(path);
        if (new_found != new_snap->by_path.end())
          new_entry = &new_snap->entries[new_found->second];
        const a11y::Node* node = new_entry ? &new_entry->node : nullptr;
        using a11y::Change;
        const Change changes = event.changes;

        const auto emit_property_change =
            [&](const char* property, const std::string& value) {
              if (!watches_locked("property-change", property)) return;
              DBusMessage* msg = signal(path, "PropertyChange");
              if (!msg) return;
              DBusMessageIter it;
              dbus_message_iter_init_append(msg, &it);
              append_string(&it, property);
              append_int32(&it, 0);
              append_int32(&it, 0);
              DBusMessageIter var;
              dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "s",
                                               &var);
              append_string(&var, value);
              dbus_message_iter_close_container(&it, &var);
              append_empty_dict(&it);
              messages.push_back(msg);
            };
        if (node && a11y::has_change(changes, Change::Name))
          emit_property_change("accessible-name", node->name);
        if (node && a11y::has_change(changes, Change::Description))
          emit_property_change("accessible-description", node->description);
        if (node && old_entry && new_entry &&
            a11y::has_change(changes, Change::Password) &&
            old_entry->role != new_entry->role &&
            watches_locked("property-change", "accessible-role")) {
          DBusMessage* msg = signal(path, "PropertyChange");
          if (msg) {
            DBusMessageIter it;
            dbus_message_iter_init_append(msg, &it);
            append_string(&it, "accessible-role");
            append_int32(&it, 0);
            append_int32(&it, 0);
            DBusMessageIter var;
            dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "u",
                                             &var);
            append_uint32(&var, new_entry->role);
            dbus_message_iter_close_container(&it, &var);
            append_empty_dict(&it);
            messages.push_back(msg);
          }
        }
        if (node && a11y::has_change(changes, Change::Value) &&
            watches_locked("property-change", "accessible-value")) {
          DBusMessage* msg = signal(path, "PropertyChange");
          if (msg) {
            DBusMessageIter it;
            dbus_message_iter_init_append(msg, &it);
            append_string(&it, "accessible-value");
            append_int32(&it, 0);
            append_int32(&it, 0);
            DBusMessageIter var;
            if (node->has_range) {
              dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "d",
                                               &var);
              append_double(&var, node->range_value);
            } else {
              dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "s",
                                               &var);
              append_string(&var, node->value);
            }
            dbus_message_iter_close_container(&it, &var);
            append_empty_dict(&it);
            messages.push_back(msg);
          }
        }

        // Text widgets report insert/delete ranges and caret movement.
        const bool is_text = node && (node->role == a11y::Role::TextField ||
                                      node->has_text_selection);
        if (is_text && a11y::has_change(changes, Change::Text)) {
          const std::string old_text =
              old_entry ? old_entry->node.value : std::string();
          const std::string new_text = node->value;
          const auto emit_text_changed = [&](const char* detail,
                                             size_t start, size_t length,
                                             const std::string& text) {
            if (!watches_locked("text-changed", detail)) return;
            DBusMessage* msg = signal(path, "TextChanged");
            if (!msg) return;
            DBusMessageIter it;
            dbus_message_iter_init_append(msg, &it);
            append_string(&it, detail);
            append_int32(&it, static_cast<int32_t>(start));
            append_int32(&it, static_cast<int32_t>(length));
            DBusMessageIter var;
            dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "s",
                                             &var);
            append_string(&var, text);
            dbus_message_iter_close_container(&it, &var);
            append_empty_dict(&it);
            messages.push_back(msg);
          };
          if (old_text != new_text) {
            const auto ob = utf8_boundaries(old_text);
            const auto nb = utf8_boundaries(new_text);
            const size_t oc = ob.size() > 0 ? ob.size() - 1 : 0;
            const size_t nc = nb.size() > 0 ? nb.size() - 1 : 0;
            size_t prefix = 0;
            while (prefix < oc && prefix < nc) {
              const size_t oa = ob[prefix];
              const size_t na = nb[prefix];
              const size_t ol = ob[prefix + 1] - oa;
              const size_t nl = nb[prefix + 1] - na;
              if (ol != nl ||
                  old_text.compare(oa, ol, new_text, na, nl) != 0)
                break;
              ++prefix;
            }
            size_t suffix = 0;
            while (suffix < oc - prefix && suffix < nc - prefix) {
              const size_t oi = oc - 1 - suffix;
              const size_t ni = nc - 1 - suffix;
              const size_t oa = ob[oi];
              const size_t na = nb[ni];
              const size_t ol = ob[oi + 1] - oa;
              const size_t nl = nb[ni + 1] - na;
              if (ol != nl ||
                  old_text.compare(oa, ol, new_text, na, nl) != 0)
                break;
              ++suffix;
            }
            const size_t old_mid = oc - prefix - suffix;
            const size_t new_mid = nc - prefix - suffix;
            if (old_mid > 0) {
              const size_t a = ob[prefix];
              const size_t b = ob[prefix + old_mid];
              emit_text_changed(
                  "delete", prefix, old_mid,
                  node->password ? std::string()
                                 : old_text.substr(a, b - a));
            }
            if (new_mid > 0) {
              const size_t a = nb[prefix];
              const size_t b = nb[prefix + new_mid];
              emit_text_changed("insert", prefix, new_mid,
                                new_text.substr(a, b - a));
            }
          }
          if (node->has_text_selection) {
            const auto nb = utf8_boundaries(new_text);
            const bool old_has = old_entry &&
                                 old_entry->node.has_text_selection;
            const size_t old_caret =
                old_has ? old_entry->node.selection_end : 0;
            const size_t new_caret = node->selection_end;
            if ((!old_has || old_caret != new_caret) &&
                watches_locked("text-caret-moved")) {
              DBusMessage* msg = signal(path, "TextCaretMoved");
              if (msg) {
                DBusMessageIter it;
                dbus_message_iter_init_append(msg, &it);
                append_string(&it, "");
                append_int32(
                    &it, static_cast<int32_t>(byte_to_cp(nb, new_caret)));
                append_int32(&it, 0);
                DBusMessageIter var;
                dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "i",
                                                 &var);
                append_int32(&var, 0);
                dbus_message_iter_close_container(&it, &var);
                append_empty_dict(&it);
                messages.push_back(msg);
              }
            }
            const bool old_sel =
                old_has && old_entry->node.selection_start !=
                               old_entry->node.selection_end;
            const bool new_sel = node->selection_start != node->selection_end;
            if (old_has && (old_sel || new_sel) &&
                (old_entry->node.selection_start != node->selection_start ||
                 old_entry->node.selection_end != node->selection_end) &&
                watches_locked("text-selection-changed")) {
              DBusMessage* msg = signal(path, "TextSelectionChanged");
              if (msg) {
                DBusMessageIter it;
                dbus_message_iter_init_append(msg, &it);
                append_string(&it, "");
                append_int32(&it, 0);
                append_int32(&it, 0);
                DBusMessageIter var;
                dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "s",
                                                 &var);
                append_string(&var, "");
                dbus_message_iter_close_container(&it, &var);
                append_empty_dict(&it);
                messages.push_back(msg);
              }
            }
          }
        }

        const auto state_changed = [&](const char* state, bool value) -> bool {
          if (!watches_locked("state-changed", state)) return false;
          DBusMessage* msg = state_changed_signal(path, state, value);
          if (!msg) return false;
          messages.push_back(msg);
          return true;
        };
        if (node && a11y::has_change(changes, Change::Focused) &&
            new_entry && new_entry->window_key != 0 &&
            new_entry->window_key == active_window_) {
          if (state_changed("focused", node->focused))
            ++focus_event_counts_[new_entry->window_key];
        }
        if (node && a11y::has_change(changes, Change::Enabled))
          state_changed("enabled", node->enabled);
        if (node && a11y::has_change(changes, Change::Checked)) {
          state_changed("checked", node->checked);
          if (node->mixed) state_changed("indeterminate", true);
        }
        if (node && a11y::has_change(changes, Change::Selected))
          state_changed("selected", node->selected || node->checked);
        if (node && a11y::has_change(changes, Change::Selection) &&
            watches_locked("selection-changed")) {
          DBusMessage* msg = signal(path, "SelectionChanged");
          if (msg) {
            DBusMessageIter it;
            dbus_message_iter_init_append(msg, &it);
            append_string(&it, "");
            append_int32(&it, 0);
            append_int32(&it, 0);
            DBusMessageIter var;
            dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "s",
                                             &var);
            append_string(&var, "");
            dbus_message_iter_close_container(&it, &var);
            append_empty_dict(&it);
            messages.push_back(msg);
          }
        }
        if (node && a11y::has_change(changes, Change::Expanded))
          state_changed("expanded", node->expanded);

        if (old_entry && new_entry &&
            a11y::has_change(changes, Change::Structure)) {
          const auto child_paths = [](const Snapshot& snap,
                                      const Entry& entry) {
            std::vector<std::string> paths;
            paths.reserve(entry.children.size());
            for (size_t child : entry.children)
              paths.push_back(snap.entries[child].path);
            return paths;
          };
          const std::vector<std::string> old_children =
              child_paths(*old_snap, *old_entry);
          const std::vector<std::string> new_children =
              child_paths(*new_snap, *new_entry);
          const std::set<std::string> old_set(old_children.begin(),
                                              old_children.end());
          const std::set<std::string> new_set(new_children.begin(),
                                              new_children.end());
          const auto emit_children_changed = [&](const char* operation,
                                                 size_t index,
                                                 const std::string& child) {
            if (!watches_locked("children-changed", operation)) return;
            DBusMessage* msg = signal(path, "ChildrenChanged");
            if (!msg) return;
            DBusMessageIter it;
            dbus_message_iter_init_append(msg, &it);
            append_string(&it, operation);
            append_int32(&it, static_cast<int32_t>(index));
            append_int32(&it, 0);
            DBusMessageIter var;
            dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "(so)",
                                             &var);
            append_ref(&var, bus_name, child);
            dbus_message_iter_close_container(&it, &var);
            append_empty_dict(&it);
            messages.push_back(msg);
          };
          for (size_t i = 0; i < old_children.size(); ++i) {
            if (!new_set.count(old_children[i]))
              emit_children_changed("remove", i, old_children[i]);
          }
          for (size_t i = 0; i < new_children.size(); ++i) {
            if (!old_set.count(new_children[i]))
              emit_children_changed("add", i, new_children[i]);
          }
        }
      }
    }
    if (send_conn) {
      for (DBusMessage* msg : messages) {
        dbus_connection_send(send_conn, msg, nullptr);
        dbus_message_unref(msg);
      }
      dbus_connection_unref(send_conn);
    } else {
      for (DBusMessage* msg : messages) dbus_message_unref(msg);
    }
  }

  std::shared_ptr<const Snapshot> current_snapshot() {
    std::lock_guard<std::mutex> lock(mu_);
    return snapshot_;
  }

  std::string self_name() const { return unique_name_; }

  void apply_registered_events(DBusMessage* reply) {
    DBusMessageIter it;
    if (!dbus_message_iter_init(reply, &it) ||
        dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_ARRAY)
      return;
    DBusMessageIter arr;
    dbus_message_iter_recurse(&it, &arr);
    bool post_flush = false;
    {
      std::lock_guard<std::mutex> lock(mu_);
      while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRUCT) {
        DBusMessageIter entry;
        dbus_message_iter_recurse(&arr, &entry);
        const int type = dbus_message_iter_get_arg_type(&entry);
        if (type == DBUS_TYPE_STRING) {
          const char* bus = nullptr;
          dbus_message_iter_get_basic(&entry, &bus);
          if (dbus_message_iter_next(&entry) &&
              dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_STRING) {
            const char* event = nullptr;
            dbus_message_iter_get_basic(&entry, &event);
            if (event && *event)
              registered_events_[bus ? bus : ""].insert(event);
          }
        }
        if (!dbus_message_iter_next(&arr)) break;
      }
      events_loaded_ = true;
      post_flush = request_pending_focus_flush_locked();
    }
    if (post_flush) post_to_ui([this] { flush_pending_focus(); });
  }

  static void on_registered_reply(DBusPendingCall* pending, void* data) {
    DBusMessage* reply = dbus_pending_call_steal_reply(pending);
    if (reply) {
      if (dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_METHOD_RETURN)
        static_cast<Bridge*>(data)->apply_registered_events(reply);
      dbus_message_unref(reply);
    }
  }

  void fetch_registered_events(DBusConnection* conn) {
    DBusMessage* msg = dbus_message_new_method_call(
        "org.a11y.atspi.Registry", "/org/a11y/atspi/registry",
        "org.a11y.atspi.Registry", "GetRegisteredEvents");
    if (!msg) return;
    DBusPendingCall* pending = nullptr;
    if (!dbus_connection_send_with_reply(conn, msg, &pending, 2000) ||
        !pending) {
      if (pending) dbus_pending_call_unref(pending);
      dbus_message_unref(msg);
      return;
    }
    dbus_pending_call_set_notify(pending, &Bridge::on_registered_reply, this,
                                 nullptr);
    dbus_pending_call_unref(pending);
    dbus_message_unref(msg);
  }

  static DBusHandlerResult on_filter(DBusConnection*, DBusMessage* msg,
                                     void* data) {
    if (dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_SIGNAL)
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    const char* iface = dbus_message_get_interface(msg);
    if (!iface || std::strcmp(iface, "org.a11y.atspi.Registry") != 0)
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    const char* member = dbus_message_get_member(msg);
    if (!member) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    std::string bus;
    std::string event;
    if (!read_two_strings(msg, &bus, &event))
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    Bridge* self = static_cast<Bridge*>(data);
    bool post_flush = false;
    if (std::strcmp(member, "EventListenerRegistered") == 0) {
      {
        std::lock_guard<std::mutex> lock(self->mu_);
        if (!event.empty()) self->registered_events_[bus].insert(event);
        post_flush = self->request_pending_focus_flush_locked();
      }
      if (post_flush) post_to_ui([self] { self->flush_pending_focus(); });
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (std::strcmp(member, "EventListenerDeregistered") == 0) {
      {
        std::lock_guard<std::mutex> lock(self->mu_);
        if (event.empty()) {
          self->registered_events_.erase(bus);
        } else {
          auto it = self->registered_events_.find(bus);
          if (it != self->registered_events_.end()) {
            it->second.erase(event);
            if (it->second.empty()) self->registered_events_.erase(it);
          }
        }
        post_flush = self->request_pending_focus_flush_locked();
      }
      if (post_flush) post_to_ui([self] { self->flush_pending_focus(); });
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  }

  bool queue_action(const Entry& e, a11y::Action action,
                    std::string value = {}, double number = 0.0) {
    if (!e.node.enabled || e.node.id == 0 ||
        !a11y::has_action(e.node.actions, action))
      return false;
    const ActionRequest req{e.window_key, e.node.id, action,
                            std::move(value), number};
    post_to_ui([this, req] { perform_on_main(req); });
    return true;
  }

  void perform_on_main(const ActionRequest& req) {
    WindowDelegate* delegate = nullptr;
    {
      std::lock_guard<std::mutex> lock(mu_);
      auto it = windows_.find(req.window_key);
      if (it != windows_.end()) delegate = it->second.delegate;
    }
    if (delegate)
      delegate->on_a11y_action(req.node_id, req.action, req.value,
                               req.number);
  }

  std::string get_bus_address() {
    if (const char* env = std::getenv("AT_SPI_BUS_ADDRESS"))
      if (*env) return env;
    if (const char* env = std::getenv("AT_SPI_BUS"))
      if (*env) return env;
    const char* session_env = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    if (!session_env || !*session_env) return {};
    DBusError err;
    dbus_error_init(&err);
    DBusConnection* session = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
    if (!session) {
      dbus_error_free(&err);
      return {};
    }
    dbus_connection_set_exit_on_disconnect(session, FALSE);
    DBusMessage* msg = dbus_message_new_method_call(
        "org.a11y.Bus", "/org/a11y/bus", "org.a11y.Bus", "GetAddress");
    std::string address;
    if (msg) {
      DBusMessage* reply = dbus_connection_send_with_reply_and_block(
          session, msg, 2000, &err);
      if (reply) {
        DBusMessageIter it;
        if (dbus_message_iter_init(reply, &it) &&
            dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
          const char* s = nullptr;
          dbus_message_iter_get_basic(&it, &s);
          if (s) address = s;
        }
        dbus_message_unref(reply);
      }
      dbus_message_unref(msg);
    }
    dbus_error_free(&err);
    dbus_connection_close(session);
    dbus_connection_unref(session);
    return address;
  }

  void embed_with_registry(DBusConnection* conn) {
    DBusMessage* msg = dbus_message_new_method_call(
        "org.a11y.atspi.Registry", kRootPath, "org.a11y.atspi.Socket",
        "Embed");
    if (!msg) return;
    DBusMessageIter it;
    dbus_message_iter_init_append(msg, &it);
    append_ref(&it, self_name(), kRootPath);
    // Async: the registry calls Properties.Set("Id") on our root before
    // replying, so blocking here would deadlock the connection.
    dbus_connection_send(conn, msg, nullptr);
    dbus_connection_flush(conn);
    dbus_message_unref(msg);
  }

  void run_thread() {
    const std::string addr = get_bus_address();
    if (addr.empty()) {
      failed_.store(true);
      post_to_ui([] { disable_atspi_sink(); });
      return;
    }
    DBusError err;
    dbus_error_init(&err);
    DBusConnection* conn = dbus_connection_open_private(addr.c_str(), &err);
    if (!conn) {
      dbus_error_free(&err);
      failed_.store(true);
      post_to_ui([] { disable_atspi_sink(); });
      return;
    }
    dbus_connection_set_exit_on_disconnect(conn, FALSE);
    if (!dbus_bus_register(conn, &err)) {
      dbus_error_free(&err);
      dbus_connection_close(conn);
      dbus_connection_unref(conn);
      failed_.store(true);
      post_to_ui([] { disable_atspi_sink(); });
      return;
    }
    const char* unique = dbus_bus_get_unique_name(conn);
    unique_name_ = unique ? unique : "";
    static const DBusObjectPathVTable vtable = {
        nullptr,
        &Bridge::on_message,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
    };
    if (!dbus_connection_register_fallback(conn, "/org/a11y/atspi", &vtable,
                                           this)) {
      dbus_connection_close(conn);
      dbus_connection_unref(conn);
      failed_.store(true);
      post_to_ui([] { disable_atspi_sink(); });
      return;
    }
    {
      std::lock_guard<std::mutex> lock(mu_);
      unique_name_ = unique ? unique : "";
      conn_ = conn;
    }
    dbus_bus_add_match(
        conn, "type='signal',interface='org.a11y.atspi.Registry'", &err);
    dbus_error_free(&err);
    dbus_connection_add_filter(conn, &Bridge::on_filter, this, nullptr);
    embed_with_registry(conn);
    fetch_registered_events(conn);
    while (!stop_.load()) {
      if (!dbus_connection_read_write_dispatch(conn, 100)) break;
    }
    {
      std::lock_guard<std::mutex> lock(mu_);
      conn_ = nullptr;
    }
    dbus_connection_close(conn);
    dbus_connection_unref(conn);
  }

  static DBusHandlerResult on_message(DBusConnection* conn,
                                      DBusMessage* msg, void* data) {
    return static_cast<Bridge*>(data)->dispatch(conn, msg);
  }

  static void send_reply(DBusConnection* conn, DBusMessage* reply) {
    if (!reply) return;
    dbus_connection_send(conn, reply, nullptr);
    dbus_connection_flush(conn);
    dbus_message_unref(reply);
  }

  static void send_error(DBusConnection* conn, DBusMessage* call,
                         const char* name, const char* text) {
    DBusMessage* reply = dbus_message_new_error(call, name, text);
    send_reply(conn, reply);
  }

  DBusHandlerResult dispatch(DBusConnection* conn, DBusMessage* msg) {
    if (dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_METHOD_CALL)
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    const char* path_c = dbus_message_get_path(msg);
    const std::string path = path_c ? path_c : "";
    if (path.rfind("/org/a11y/atspi/accessible/", 0) != 0 &&
        path != kCachePath)
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    auto snap = current_snapshot();
    if (!snap) {
      send_error(conn, msg, DBUS_ERROR_FAILED, "No snapshot");
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (path == kCachePath) {
      handle_cache(conn, msg, *snap);
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    auto found = snap->by_path.find(path);
    if (found == snap->by_path.end()) {
      send_error(conn, msg, DBUS_ERROR_UNKNOWN_OBJECT, "Unknown object");
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    const size_t idx = found->second;
    const std::string iface =
        dbus_message_get_interface(msg) ? dbus_message_get_interface(msg) : "";
    const std::string member =
        dbus_message_get_member(msg) ? dbus_message_get_member(msg) : "";
    if (iface == kProperties) {
      handle_properties(conn, msg, *snap, idx, member);
    } else if (iface == kAccessible) {
      handle_accessible(conn, msg, *snap, idx, member);
    } else if (iface == kApplication) {
      handle_application(conn, msg, *snap, idx, member);
    } else if (iface == kComponent) {
      handle_component(conn, msg, *snap, idx, member);
    } else if (iface == kAction) {
      handle_action(conn, msg, *snap, idx, member);
    } else if (iface == kValue) {
      send_error(conn, msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
    } else if (iface == kText) {
      handle_text(conn, msg, *snap, idx, member);
    } else if (iface == kEditableText) {
      handle_editable_text(conn, msg, *snap, idx, member);
    } else if (iface == kSelection) {
      handle_selection(conn, msg, *snap, idx, member);
    } else if (iface == kCollection) {
      handle_collection(conn, msg, *snap, idx, member);
    } else {
      send_error(conn, msg, DBUS_ERROR_UNKNOWN_INTERFACE,
                 "Unknown interface");
    }
    return DBUS_HANDLER_RESULT_HANDLED;
  }

  void handle_accessible(DBusConnection* conn, DBusMessage* msg,
                         const Snapshot& snap, size_t idx,
                         const std::string& member) {
    const Entry& e = snap.entries[idx];
    if (member == "GetRole") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_uint32(&it, e.role);
      send_reply(conn, reply);
    } else if (member == "GetRoleName" || member == "GetLocalizedRoleName") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_string(&it, role_name(e.role));
      send_reply(conn, reply);
    } else if (member == "GetChildAtIndex") {
      int32_t i = -1;
      if (!read_one_int32(msg, &i)) {
        send_error(conn, msg, DBUS_ERROR_INVALID_ARGS, "Expected index");
        return;
      }
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      if (i >= 0 && static_cast<size_t>(i) < e.children.size())
        append_ref(&it, self_name(),
                   snap.entries[e.children[static_cast<size_t>(i)]].path);
      else
        append_null_ref(&it);
      send_reply(conn, reply);
    } else if (member == "GetChildren") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      DBusMessageIter arr;
      dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "(so)", &arr);
      for (size_t child : e.children)
        append_ref(&arr, self_name(), snap.entries[child].path);
      dbus_message_iter_close_container(&it, &arr);
      send_reply(conn, reply);
    } else if (member == "GetIndexInParent") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_int32(&it, e.index_in_parent);
      send_reply(conn, reply);
    } else if (member == "GetRelationSet") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      DBusMessageIter arr;
      dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "(ua(so))", &arr);
      dbus_message_iter_close_container(&it, &arr);
      send_reply(conn, reply);
    } else if (member == "GetState") {
      const auto state = states_for(e);
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_state_array(&it, state.first, state.second);
      send_reply(conn, reply);
    } else if (member == "GetAttributes") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      DBusMessageIter arr;
      dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{ss}", &arr);
      auto add = [&](const char* key, const std::string& value) {
        DBusMessageIter entry;
        dbus_message_iter_open_container(&arr, DBUS_TYPE_DICT_ENTRY, nullptr,
                                         &entry);
        append_string(&entry, key);
        append_string(&entry, value);
        dbus_message_iter_close_container(&arr, &entry);
      };
      if (e.node.item_count > 0) {
        if (e.role == kRoleListItem || e.role == kRoleTreeItem ||
            e.role == kRolePageTab) {
          add("posinset", std::to_string(e.node.index_in_set + 1));
          add("setsize", std::to_string(e.node.item_count));
        }
      }
      dbus_message_iter_close_container(&it, &arr);
      send_reply(conn, reply);
    } else if (member == "GetApplication") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_ref(&it, self_name(), kRootPath);
      send_reply(conn, reply);
    } else if (member == "GetInterfaces") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_string_array(&it, interfaces_for(e));
      send_reply(conn, reply);
    } else {
      send_error(conn, msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
    }
  }

  void handle_selection(DBusConnection* conn, DBusMessage* msg,
                        const Snapshot& snap, size_t idx,
                        const std::string& member) {
    const Entry& e = snap.entries[idx];
    if (member == "GetNSelectedChildren" ||
        member == "GetSelectedChildCount") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_int32(&it,
                   static_cast<int32_t>(selection_children(snap, e).size()));
      send_reply(conn, reply);
      return;
    }
    if (member == "GetSelectedChild") {
      int32_t selected_index = -1;
      const auto selected = selection_children(snap, e);
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      if (read_one_int32(msg, &selected_index) && selected_index >= 0 &&
          static_cast<size_t>(selected_index) < selected.size()) {
        append_ref(&it, self_name(),
                   snap.entries[selected[static_cast<size_t>(selected_index)]]
                       .path);
      } else {
        append_null_ref(&it);
      }
      send_reply(conn, reply);
      return;
    }
    if (member == "SelectChild") {
      int32_t child_index = -1;
      bool ok = false;
      if (read_one_int32(msg, &child_index) && child_index >= 0 &&
          static_cast<size_t>(child_index) < e.children.size()) {
        const Entry& child =
            snap.entries[e.children[static_cast<size_t>(child_index)]];
        // The row's own action wins when it has one; the list action is
        // the fallback for rows without their own Select.
        if (a11y::has_action(child.node.actions, a11y::Action::Select)) {
          ok = queue_action(child, a11y::Action::Select);
        } else if (a11y::has_action(e.node.actions, a11y::Action::Select) &&
                   e.node.id) {
          const size_t row_index = child.node.item_count > 0
                                       ? child.node.index_in_set
                                       : static_cast<size_t>(child_index);
          ok = queue_action(e, a11y::Action::Select,
                            std::to_string(row_index));
        }
      }
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_bool(&it, ok);
      send_reply(conn, reply);
      return;
    }
    if (member == "IsChildSelected") {
      int32_t child_index = -1;
      bool selected = false;
      if (read_one_int32(msg, &child_index) && child_index >= 0 &&
          static_cast<size_t>(child_index) < e.children.size()) {
        selected =
            snap.entries[e.children[static_cast<size_t>(child_index)]]
                .node.selected;
      }
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_bool(&it, selected);
      send_reply(conn, reply);
      return;
    }
    if (member == "ClearSelection") {
      const bool ok =
          a11y::has_action(e.node.actions, a11y::Action::ClearSelection) &&
          e.node.id && queue_action(e, a11y::Action::ClearSelection);
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_bool(&it, ok);
      send_reply(conn, reply);
      return;
    }
    if (member == "DeselectChild" || member == "DeselectSelectedChild") {
      int32_t index = -1;
      bool ok = false;
      if (read_one_int32(msg, &index) && index >= 0 &&
          a11y::has_action(e.node.actions,
                           a11y::Action::ClearSelection) &&
          e.node.id) {
        if (member == "DeselectChild") {
          ok = static_cast<size_t>(index) < e.children.size() &&
               snap.entries[e.children[static_cast<size_t>(index)]]
                   .node.selected &&
               queue_action(e, a11y::Action::ClearSelection);
        } else {
          const auto selected = selection_children(snap, e);
          ok = static_cast<size_t>(index) < selected.size() &&
               queue_action(e, a11y::Action::ClearSelection);
        }
      }
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_bool(&it, ok);
      send_reply(conn, reply);
      return;
    }
    if (member == "SelectAll") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_bool(&it, false);
      send_reply(conn, reply);
      return;
    }
    send_error(conn, msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
  }

  void handle_collection(DBusConnection* conn, DBusMessage* msg,
                         const Snapshot& snap, size_t idx,
                         const std::string& member) {
    if (member == "GetMatches") {
      DBusMessageIter args;
      if (!dbus_message_iter_init(msg, &args)) {
        send_error(conn, msg, DBUS_ERROR_INVALID_ARGS, "Expected match rule");
        return;
      }
      CollectionRule rule;
      uint32_t sortby = 0;
      int32_t count = 0;
      bool traverse = false;
      if (!parse_collection_rule(&args, &rule, &sortby, &count, &traverse)) {
        send_error(conn, msg, DBUS_ERROR_INVALID_ARGS, "Invalid match rule");
        return;
      }
      const Entry& e = snap.entries[idx];
      std::vector<size_t> matches;
      const auto consider = [&](size_t candidate) {
        if (candidate < snap.entries.size() &&
            rule_matches(rule, snap.entries[candidate])) {
          matches.push_back(candidate);
        }
      };
      if (traverse) {
        const auto walk = [&](const auto& self, size_t node) -> void {
          const Entry& entry = snap.entries[node];
          for (const size_t child : entry.children) {
            consider(child);
            self(self, child);
          }
        };
        walk(walk, idx);
      } else {
        for (const size_t child : e.children) consider(child);
      }
      if (sortby >= 4) std::reverse(matches.begin(), matches.end());
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      DBusMessageIter arr;
      dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "(so)", &arr);
      size_t emitted = 0;
      for (const size_t match : matches) {
        if (count > 0 && emitted >= static_cast<size_t>(count)) break;
        append_ref(&arr, self_name(), snap.entries[match].path);
        ++emitted;
      }
      dbus_message_iter_close_container(&it, &arr);
      send_reply(conn, reply);
      return;
    }
    if (member == "GetMatchesFrom" || member == "GetMatchesTo") {
      send_error(conn, msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
      return;
    }
    if (member == "GetActiveDescendant") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_null_ref(&it);
      send_reply(conn, reply);
      return;
    }
    send_error(conn, msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
  }

  void handle_application(DBusConnection* conn, DBusMessage* msg,
                          const Snapshot& snap, size_t idx,
                          const std::string& member) {
    if (!snap.entries[idx].is_root) {
      send_error(conn, msg, DBUS_ERROR_UNKNOWN_INTERFACE,
                 "Not an application object");
      return;
    }
    if (member == "GetApplicationBusAddress") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_string(&it, "");
      send_reply(conn, reply);
      return;
    }
    if (member == "GetLocale") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_string(&it, "C");
      send_reply(conn, reply);
      return;
    }
    send_error(conn, msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
  }

  void handle_properties(DBusConnection* conn, DBusMessage* msg,
                         const Snapshot& snap, size_t idx,
                         const std::string& member) {
    if (member == "Get") {
      std::string iface;
      std::string prop;
      if (!read_two_strings(msg, &iface, &prop)) {
        send_error(conn, msg, DBUS_ERROR_INVALID_ARGS, "Expected interface and property");
        return;
      }
      const char* sig = property_signature(iface, prop);
      if (!sig) {
        send_error(conn, msg, DBUS_ERROR_UNKNOWN_PROPERTY, "Unknown property");
        return;
      }
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      DBusMessageIter var;
      dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, sig, &var);
      append_property_value(&var, snap, self_name(), idx, iface, prop,
                            app_id_.load());
      dbus_message_iter_close_container(&it, &var);
      send_reply(conn, reply);
    } else if (member == "GetAll") {
      DBusMessageIter args;
      std::string iface;
      if (!dbus_message_iter_init(msg, &args) ||
          !iter_read_string(&args, &iface)) {
        send_error(conn, msg, DBUS_ERROR_INVALID_ARGS, "Expected interface");
        return;
      }
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      DBusMessageIter arr;
      dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &arr);
      for (const std::string& prop : property_names(iface)) {
        const char* sig = property_signature(iface, prop);
        if (!sig) continue;
        DBusMessageIter dict;
        dbus_message_iter_open_container(&arr, DBUS_TYPE_DICT_ENTRY, nullptr,
                                         &dict);
        append_string(&dict, prop);
        DBusMessageIter var;
        dbus_message_iter_open_container(&dict, DBUS_TYPE_VARIANT, sig, &var);
        append_property_value(&var, snap, self_name(), idx, iface, prop,
                              app_id_.load());
        dbus_message_iter_close_container(&dict, &var);
        dbus_message_iter_close_container(&arr, &dict);
      }
      dbus_message_iter_close_container(&it, &arr);
      send_reply(conn, reply);
    } else if (member == "Set") {
      DBusMessageIter args;
      std::string iface;
      std::string prop;
      if (!dbus_message_iter_init(msg, &args) ||
          !iter_read_string(&args, &iface) ||
          !dbus_message_iter_next(&args) ||
          !iter_read_string(&args, &prop) ||
          !dbus_message_iter_next(&args) ||
          dbus_message_iter_get_arg_type(&args) != DBUS_TYPE_VARIANT) {
        send_error(conn, msg, DBUS_ERROR_INVALID_ARGS, "Expected property variant");
        return;
      }
      DBusMessageIter var;
      dbus_message_iter_recurse(&args, &var);
      const Entry& e = snap.entries[idx];
      bool handled = false;
      if (iface == kApplication && prop == "Id" &&
          dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_INT32) {
        int32_t id = 0;
        dbus_message_iter_get_basic(&var, &id);
        app_id_.store(id);
        handled = true;
      } else if (iface == kValue && prop == "CurrentValue" &&
                 dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_DOUBLE &&
                 e.node.has_range && !e.node.read_only &&
                 a11y::has_action(e.node.actions, a11y::Action::SetValue)) {
        double value = 0.0;
        dbus_message_iter_get_basic(&var, &value);
        handled = queue_action(e, a11y::Action::SetValue, {}, value);
      }
      if (!handled) {
        send_error(conn, msg, DBUS_ERROR_PROPERTY_READ_ONLY,
                   "Property cannot be changed");
        return;
      }
      DBusMessage* reply = dbus_message_new_method_return(msg);
      send_reply(conn, reply);
    } else {
      send_error(conn, msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
    }
  }

  void handle_component(DBusConnection* conn, DBusMessage* msg,
                        const Snapshot& snap, size_t idx,
                        const std::string& member) {
    const Entry& e = snap.entries[idx];
    if (member == "GetExtents") {
      uint32_t coord = 0;
      if (!read_one_uint32(msg, &coord)) coord = 0;
      const PixelRect r = extents_for(snap, e, coord);
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      DBusMessageIter st;
      dbus_message_iter_open_container(&it, DBUS_TYPE_STRUCT, nullptr, &st);
      append_int32(&st, r.x);
      append_int32(&st, r.y);
      append_int32(&st, r.w);
      append_int32(&st, r.h);
      dbus_message_iter_close_container(&it, &st);
      send_reply(conn, reply);
    } else if (member == "GetPosition") {
      uint32_t coord = 0;
      if (!read_one_uint32(msg, &coord)) coord = 0;
      const PixelRect r = extents_for(snap, e, coord);
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_int32(&it, r.x);
      append_int32(&it, r.y);
      send_reply(conn, reply);
    } else if (member == "GetSize") {
      const PixelRect r = extents_for(snap, e, 1);
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_int32(&it, r.w);
      append_int32(&it, r.h);
      send_reply(conn, reply);
    } else if (member == "Contains") {
      DBusMessageIter args;
      int32_t x = 0;
      int32_t y = 0;
      uint32_t coord = 0;
      if (!dbus_message_iter_init(msg, &args) ||
          dbus_message_iter_get_arg_type(&args) != DBUS_TYPE_INT32) {
        send_error(conn, msg, DBUS_ERROR_INVALID_ARGS, "Expected coordinates");
        return;
      }
      dbus_message_iter_get_basic(&args, &x);
      dbus_message_iter_next(&args);
      dbus_message_iter_get_basic(&args, &y);
      dbus_message_iter_next(&args);
      dbus_message_iter_get_basic(&args, &coord);
      const bool hit = contains_point(snap, e, x, y, coord);
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_bool(&it, hit);
      send_reply(conn, reply);
    } else if (member == "GetAccessibleAtPoint") {
      DBusMessageIter args;
      int32_t x = 0;
      int32_t y = 0;
      uint32_t coord = 0;
      if (!dbus_message_iter_init(msg, &args) ||
          dbus_message_iter_get_arg_type(&args) != DBUS_TYPE_INT32) {
        send_error(conn, msg, DBUS_ERROR_INVALID_ARGS, "Expected coordinates");
        return;
      }
      dbus_message_iter_get_basic(&args, &x);
      dbus_message_iter_next(&args);
      dbus_message_iter_get_basic(&args, &y);
      dbus_message_iter_next(&args);
      dbus_message_iter_get_basic(&args, &coord);
      float lx = 0.0f;
      float ly = 0.0f;
      to_logical_point(snap, e, x, y, coord, &lx, &ly);
      const size_t hit = deepest_at_point(snap, idx, lx, ly);
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_ref(&it, self_name(), snap.entries[hit].path);
      send_reply(conn, reply);
    } else if (member == "GetLayer") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_uint32(&it, 3);  // WIDGET
      send_reply(conn, reply);
    } else if (member == "GetMDIZOrder") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      int16_t order = -1;
      dbus_message_iter_append_basic(&it, DBUS_TYPE_INT16, &order);
      send_reply(conn, reply);
    } else if (member == "GrabFocus") {
      const bool ok = queue_action(e, a11y::Action::Focus);
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_bool(&it, ok);
      send_reply(conn, reply);
    } else if (member == "GetAlpha") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_double(&it, 1.0);
      send_reply(conn, reply);
    } else if (member == "SetExtents" || member == "SetPosition" ||
               member == "SetSize" || member == "ScrollTo" ||
               member == "ScrollToPoint") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_bool(&it, false);
      send_reply(conn, reply);
    } else {
      send_error(conn, msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
    }
  }

  void handle_action(DBusConnection* conn, DBusMessage* msg,
                     const Snapshot& snap, size_t idx,
                     const std::string& member) {
    const Entry& e = snap.entries[idx];
    const auto actions = action_infos(e.node);
    if (member == "GetNActions") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_int32(&it, static_cast<int32_t>(actions.size()));
      send_reply(conn, reply);
    } else if (member == "GetActions") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      DBusMessageIter arr;
      dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "(sss)", &arr);
      for (const auto& a : actions) {
        DBusMessageIter st;
        dbus_message_iter_open_container(&arr, DBUS_TYPE_STRUCT, nullptr, &st);
        append_string(&st, a.localized);
        append_string(&st, a.description);
        append_string(&st, "");
        dbus_message_iter_close_container(&arr, &st);
      }
      dbus_message_iter_close_container(&it, &arr);
      send_reply(conn, reply);
    } else if (member == "GetName" || member == "GetDescription" ||
               member == "GetLocalizedName" || member == "GetKeyBinding") {
      int32_t i = -1;
      if (!read_one_int32(msg, &i) || i < 0 ||
          static_cast<size_t>(i) >= actions.size()) {
        send_error(conn, msg, DBUS_ERROR_INVALID_ARGS, "Invalid action index");
        return;
      }
      const ActionInfo& a = actions[static_cast<size_t>(i)];
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      if (member == "GetName") append_string(&it, a.name);
      else if (member == "GetDescription") append_string(&it, a.description);
      else if (member == "GetLocalizedName") append_string(&it, a.localized);
      else append_string(&it, "");
      send_reply(conn, reply);
    } else if (member == "DoAction") {
      int32_t i = -1;
      if (!read_one_int32(msg, &i) || i < 0 ||
          static_cast<size_t>(i) >= actions.size()) {
        DBusMessage* reply = dbus_message_new_method_return(msg);
        DBusMessageIter it;
        dbus_message_iter_init_append(reply, &it);
        append_bool(&it, false);
        send_reply(conn, reply);
        return;
      }
      const bool ok =
          queue_action(e, actions[static_cast<size_t>(i)].action);
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_bool(&it, ok);
      send_reply(conn, reply);
    } else {
      send_error(conn, msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
    }
  }

  void handle_text(DBusConnection* conn, DBusMessage* msg,
                   const Snapshot& snap, size_t idx,
                   const std::string& member) {
    const Entry& e = snap.entries[idx];
    const std::string& text = e.node.value;
    const auto bounds = utf8_boundaries(text);
    const int32_t count = static_cast<int32_t>(bounds.size() - 1);
    if (member == "GetText") {
      int32_t start = 0;
      int32_t end = 0;
      if (!read_two_int32(msg, &start, &end)) {
        send_error(conn, msg, DBUS_ERROR_INVALID_ARGS, "Expected offsets");
        return;
      }
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_string(&it, cp_slice(text, bounds, start, end));
      send_reply(conn, reply);
    } else if (member == "GetStringAtOffset") {
      DBusMessageIter args;
      int32_t offset = 0;
      uint32_t gran = 0;
      if (!dbus_message_iter_init(msg, &args) ||
          dbus_message_iter_get_arg_type(&args) != DBUS_TYPE_INT32) {
        send_error(conn, msg, DBUS_ERROR_INVALID_ARGS, "Expected offset");
        return;
      }
      dbus_message_iter_get_basic(&args, &offset);
      if (dbus_message_iter_next(&args) &&
          dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_UINT32)
        dbus_message_iter_get_basic(&args, &gran);
      if (offset < 0) offset = 0;
      if (offset > count) offset = count;
      int32_t start = offset;
      int32_t end = std::min(offset + 1, count);
      if (gran != 0) {
        start = 0;
        end = count;
      }
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_string(&it, cp_slice(text, bounds, start, end));
      append_int32(&it, start);
      append_int32(&it, end);
      send_reply(conn, reply);
    } else if (member == "GetCharacterAtOffset") {
      int32_t offset = 0;
      if (!read_one_int32(msg, &offset)) offset = 0;
      if (offset < 0) offset = 0;
      if (offset >= count) offset = count > 0 ? count - 1 : 0;
      const size_t byte = offset < count ? bounds[static_cast<size_t>(offset)] : 0;
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_int32(&it, static_cast<int32_t>(decode_cp(text, byte)));
      send_reply(conn, reply);
    } else if (member == "GetAttributes") {
      int32_t offset = 0;
      if (!read_one_int32(msg, &offset)) offset = 0;
      offset = std::clamp(offset, 0, count);
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_empty_ss_dict(&it);
      append_int32(&it, offset);
      append_int32(&it, offset);
      send_reply(conn, reply);
    } else if (member == "GetDefaultAttributes" ||
               member == "GetDefaultAttributeSet") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_empty_ss_dict(&it);
      send_reply(conn, reply);
    } else if (member == "GetAttributeRun") {
      int32_t offset = 0;
      DBusMessageIter args;
      if (dbus_message_iter_init(msg, &args) &&
          dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_INT32)
        dbus_message_iter_get_basic(&args, &offset);
      offset = std::clamp(offset, 0, count);
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_empty_ss_dict(&it);
      append_int32(&it, offset);
      append_int32(&it, offset);
      send_reply(conn, reply);
    } else if (member == "GetAttributeValue") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_string(&it, "");
      send_reply(conn, reply);
    } else if (member == "GetCharacterExtents") {
      int32_t offset = 0;
      uint32_t coord = 0;
      DBusMessageIter args;
      if (dbus_message_iter_init(msg, &args) &&
          dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_INT32)
        dbus_message_iter_get_basic(&args, &offset);
      if (dbus_message_iter_next(&args) &&
          dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_UINT32)
        dbus_message_iter_get_basic(&args, &coord);
      const PixelRect r = extents_for(snap, e, coord);
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_int32(&it, r.x);
      append_int32(&it, r.y);
      append_int32(&it, 1);
      append_int32(&it, r.h);
      send_reply(conn, reply);
    } else if (member == "GetRangeExtents") {
      uint32_t coord = 0;
      DBusMessageIter args;
      if (dbus_message_iter_init(msg, &args)) {
        int32_t ignored = 0;
        dbus_message_iter_get_basic(&args, &ignored);
        if (dbus_message_iter_next(&args)) {
          dbus_message_iter_get_basic(&args, &ignored);
          if (dbus_message_iter_next(&args) &&
              dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_UINT32)
            dbus_message_iter_get_basic(&args, &coord);
        }
      }
      const PixelRect r = extents_for(snap, e, coord);
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_int32(&it, r.x);
      append_int32(&it, r.y);
      append_int32(&it, r.w);
      append_int32(&it, r.h);
      send_reply(conn, reply);
    } else if (member == "GetOffsetAtPoint") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_int32(&it, -1);
      send_reply(conn, reply);
    } else if (member == "GetNSelections") {
      const int32_t n =
          e.node.has_text_selection &&
                  e.node.selection_start != e.node.selection_end
              ? 1
              : 0;
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_int32(&it, n);
      send_reply(conn, reply);
    } else if (member == "GetSelection") {
      int32_t sel = 0;
      if (!read_one_int32(msg, &sel)) sel = 0;
      const size_t start_b =
          e.node.has_text_selection ? e.node.selection_start : 0;
      const size_t end_b = e.node.has_text_selection ? e.node.selection_end : 0;
      const int32_t start = static_cast<int32_t>(byte_to_cp(bounds, start_b));
      const int32_t end = static_cast<int32_t>(byte_to_cp(bounds, end_b));
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_int32(&it, start);
      append_int32(&it, end);
      send_reply(conn, reply);
    } else if (member == "GetBoundedRanges") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      DBusMessageIter arr;
      dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "(iisv)", &arr);
      dbus_message_iter_close_container(&it, &arr);
      send_reply(conn, reply);
    } else if (member == "AddSelection" || member == "RemoveSelection" ||
               member == "SetSelection" || member == "SetCaretOffset" ||
               member == "ScrollSubstringTo" ||
               member == "ScrollSubstringToPoint") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      append_bool(&it, false);
      send_reply(conn, reply);
    } else {
      send_error(conn, msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
    }
  }

  void handle_editable_text(DBusConnection* conn, DBusMessage* msg,
                            const Snapshot& snap, size_t idx,
                            const std::string& member) {
    const Entry& e = snap.entries[idx];
    if (!e.node.editable || e.node.read_only ||
        !a11y::has_action(e.node.actions, a11y::Action::SetValue)) {
      send_error(conn, msg, DBUS_ERROR_UNKNOWN_INTERFACE,
                 "Not editable");
      return;
    }
    const std::string& text = e.node.value;
    const auto bounds = utf8_boundaries(text);
    const int32_t count = static_cast<int32_t>(bounds.size() - 1);
    bool ok = false;
    if (member == "SetTextContents") {
      DBusMessageIter args;
      std::string value;
      if (dbus_message_iter_init(msg, &args) &&
          iter_read_string(&args, &value))
        ok = queue_action(e, a11y::Action::SetValue, value);
    } else if (member == "InsertText") {
      DBusMessageIter args;
      int32_t pos = 0;
      std::string value;
      if (dbus_message_iter_init(msg, &args) &&
          dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_INT32) {
        dbus_message_iter_get_basic(&args, &pos);
        if (dbus_message_iter_next(&args) && iter_read_string(&args, &value)) {
          pos = std::clamp(pos, 0, count);
          const size_t byte = bounds[static_cast<size_t>(pos)];
          std::string updated = text.substr(0, byte) + value + text.substr(byte);
          ok = queue_action(e, a11y::Action::SetValue, updated);
        }
      }
    } else if (member == "DeleteText") {
      int32_t start = 0;
      int32_t end = 0;
      if (read_two_int32(msg, &start, &end)) {
        start = std::clamp(start, 0, count);
        end = std::clamp(end, start, count);
        const size_t a = bounds[static_cast<size_t>(start)];
        const size_t b = bounds[static_cast<size_t>(end)];
        std::string updated = text.substr(0, a) + text.substr(b);
        ok = queue_action(e, a11y::Action::SetValue, updated);
      }
    }
    DBusMessage* reply = dbus_message_new_method_return(msg);
    DBusMessageIter it;
    dbus_message_iter_init_append(reply, &it);
    append_bool(&it, ok);
    send_reply(conn, reply);
  }

  void handle_cache(DBusConnection* conn, DBusMessage* msg,
                    const Snapshot& snap) {
    const std::string iface =
        dbus_message_get_interface(msg) ? dbus_message_get_interface(msg) : "";
    const std::string member =
        dbus_message_get_member(msg) ? dbus_message_get_member(msg) : "";
    if (iface == kCache && member == "GetItems") {
      DBusMessage* reply = dbus_message_new_method_return(msg);
      DBusMessageIter it;
      dbus_message_iter_init_append(reply, &it);
      DBusMessageIter arr;
      dbus_message_iter_open_container(
          &it, DBUS_TYPE_ARRAY, "((so)(so)(so)iiassusau)", &arr);
      for (size_t idx = 0; idx < snap.entries.size(); ++idx) {
        const Entry& e = snap.entries[idx];
        DBusMessageIter item;
        dbus_message_iter_open_container(&arr, DBUS_TYPE_STRUCT, nullptr,
                                         &item);
        append_ref(&item, self_name(), e.path);
        append_ref(&item, self_name(), kRootPath);
        if (e.parent >= 0 &&
            static_cast<size_t>(e.parent) < snap.entries.size())
          append_ref(&item, self_name(),
                     snap.entries[static_cast<size_t>(e.parent)].path);
        else
          append_null_ref(&item);
        append_int32(&item, e.is_root ? -1 : e.index_in_parent);
        append_int32(&item, static_cast<int32_t>(e.children.size()));
        append_string_array(&item, interfaces_for(e));
        append_string(&item, e.node.name);
        append_uint32(&item, e.role);
        append_string(&item, e.node.description);
        const auto state = states_for(e);
        append_state_array(&item, state.first, state.second);
        dbus_message_iter_close_container(&arr, &item);
      }
      dbus_message_iter_close_container(&it, &arr);
      send_reply(conn, reply);
      return;
    }
    if (iface == kProperties) {
      handle_properties(conn, msg, snap, 0, member);
      return;
    }
    send_error(conn, msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
  }

  std::mutex mu_;
  std::map<uintptr_t, WindowState> windows_;
  uintptr_t active_window_ = 0;
  uintptr_t signaled_active_ = 0;
  uintptr_t pending_activation_key_ = 0;
  uint64_t active_generation_ = 0;
  std::map<uintptr_t, uint64_t> focus_event_counts_;
  bool events_loaded_ = false;
  bool pending_flush_scheduled_ = false;
  std::unordered_map<std::string, std::unordered_set<std::string>>
      registered_events_;
  std::shared_ptr<const Snapshot> snapshot_;
  std::shared_ptr<const Snapshot> baseline_snapshot_;
  std::thread thread_;
  std::atomic<bool> thread_started_{false};
  std::atomic<bool> failed_{false};
  std::atomic<bool> stop_{false};
  std::atomic<int32_t> app_id_{0};
  std::string unique_name_;
  DBusConnection* conn_ = nullptr;
};

Bridge& instance();

class AtspiChangeSink final : public a11y::ChangeSink {
 public:
  void on_changes(const std::vector<a11y::ChangeEvent>& events) override {
    instance().emit_changes(events);
  }
};

AtspiChangeSink& atspi_sink() {
  static AtspiChangeSink sink;
  return sink;
}

void enable_atspi_sink() { a11y::set_change_sink(&atspi_sink()); }
void disable_atspi_sink() { a11y::set_change_sink(nullptr); }

Bridge& instance() {
  static Bridge bridge;
  return bridge;
}

}  // namespace

bool enabled() { return instance().enabled(); }

void publish_window(uintptr_t key, WindowDelegate* delegate, std::string title,
                    int origin_x, int origin_y, float scale, a11y::Node tree) {
  instance().publish(key, delegate, std::move(title), origin_x, origin_y,
                     scale, std::move(tree));
}

void set_window_title(uintptr_t key, std::string title) {
  instance().set_title(key, title);
}

void remove_window(uintptr_t key) { instance().remove(key); }

void set_active_window(uintptr_t key) { instance().set_active(key); }

void clear_active_window(uintptr_t key) { instance().clear_active(key); }

}  // namespace kumiko::platform::atspi

#endif
