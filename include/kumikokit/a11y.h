#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "kumikokit/geometry.h"

namespace kumiko {
class View;
}

namespace kumiko::a11y {

// Platform-neutral accessibility tree for owner-drawn widgets. Snapshots
// are built on demand at query time; platform bridges use perform() to
// dispatch actions back into the live view tree.
enum class Role {
  Group,
  Button,
  CheckBox,
  RadioButton,
  Switch,
  TextField,
  StaticText,
  List,
  ListItem,
  ComboBox,
  Slider,
  ProgressBar,
  TabGroup,
  Tab,
  Dialog,
  Image,
  Tree,
  TreeItem,
  // Owner-drawn menu bars and all popup/context menus expose these roles.
  // Native menu bars stay OS-native; menu separators are omitted.
  MenuBar,
  Menu,
  MenuItem,
};

// Semantic children owned by a View but not backed by child View objects
// (menus). Their IDs set the high bit so they never collide with View IDs.
inline constexpr uint64_t make_virtual_id(uint64_t owner_id, uint32_t index) {
  return (uint64_t{1} << 63) | ((owner_id & 0x7fffffffu) << 32) | index;
}

inline constexpr bool is_virtual_id(uint64_t id) {
  return (id & (uint64_t{1} << 63)) != 0;
}

enum class Action : uint32_t {
  None = 0,
  Press = 1u << 0,
  Toggle = 1u << 1,
  Focus = 1u << 2,
  SetValue = 1u << 3,
  Increment = 1u << 4,
  Decrement = 1u << 5,
  Expand = 1u << 6,
  Collapse = 1u << 7,
  Select = 1u << 8,
  ClearSelection = 1u << 9,
};

inline constexpr Action operator|(Action a, Action b) {
  return static_cast<Action>(static_cast<uint32_t>(a) |
                             static_cast<uint32_t>(b));
}

inline constexpr Action operator&(Action a, Action b) {
  return static_cast<Action>(static_cast<uint32_t>(a) &
                             static_cast<uint32_t>(b));
}

inline constexpr bool has_action(Action actions, Action action) {
  return (static_cast<uint32_t>(actions) & static_cast<uint32_t>(action)) != 0;
}

// Coalesced live accessibility change bits. Mutations queue notifications
// on the UI thread; the queue is flushed once per UI step through the
// registered sink. With no sink, notifying is a no-op.
enum class Change : uint32_t {
  None = 0,
  Name = 1u << 0,
  Description = 1u << 1,
  Value = 1u << 2,
  Text = 1u << 3,
  Enabled = 1u << 4,
  Focused = 1u << 5,
  Selection = 1u << 6,
  Selected = 1u << 7,
  Checked = 1u << 8,
  Expanded = 1u << 9,
  Bounds = 1u << 10,
  Structure = 1u << 11,
  Password = 1u << 12,
};

inline constexpr Change operator|(Change a, Change b) {
  return static_cast<Change>(static_cast<uint32_t>(a) |
                             static_cast<uint32_t>(b));
}

inline constexpr Change operator&(Change a, Change b) {
  return static_cast<Change>(static_cast<uint32_t>(a) &
                             static_cast<uint32_t>(b));
}

inline constexpr bool has_change(Change changes, Change change) {
  return (static_cast<uint32_t>(changes) & static_cast<uint32_t>(change)) !=
         0;
}

struct ChangeEvent {
  uint64_t node_id = 0;  // View::a11y_id()
  Change changes = Change::None;
};

// Platform bridge or test observer. on_changes runs on the UI thread with
// one coalesced entry per node per pump.
class ChangeSink {
 public:
  virtual ~ChangeSink() = default;
  virtual void on_changes(const std::vector<ChangeEvent>& events) = 0;
};

// UI thread. Pass nullptr when no assistive technology is listening; pending
// notifications are discarded and later mutations do no queue work.
void set_change_sink(ChangeSink* sink);
void notify(const View& view, Change changes);
void notify_node(uint64_t node_id, Change changes);
void flush_changes();

struct Node {
  uint64_t id = 0;         // View::a11y_id() for action dispatch
  Role role = Role::Group;
  std::string name;        // accessible name (button label, field placeholder)
  std::string description; // optional help text
  std::string value;       // current text/value representation
  Rect bounds;             // window-client coordinates
  bool enabled = true;
  bool focused = false;
  bool selected = false;
  bool checkable = false;
  bool checked = false;
  bool mixed = false;
  bool expandable = false;
  bool expanded = false;
  bool editable = false;
  bool read_only = false;
  bool password = false;
  bool modal = false;
  bool default_action = false;
  Action actions = Action::None;
  bool has_range = false;
  double min_value = 0.0;
  double max_value = 0.0;
  double range_value = 0.0;
  double step = 0.0;
  bool has_text_selection = false;
  size_t selection_start = 0;
  size_t selection_end = 0;
  // Collection metadata; zero means unset. item_count is the total number of
  // items in the owning collection. index_in_set is the 0-based item
  // position when item_count > 0. item_id is an optional model-stable item
  // identifier, also 0 when unset.
  size_t item_count = 0;
  size_t index_in_set = 0;
  uint64_t item_id = 0;
  std::vector<Node> children;
};

}  // namespace kumiko::a11y

namespace kumiko {

class RootView;

namespace a11y {

// Builds the a11y tree for a view hierarchy. The returned Node is the
// (unexposed) content root in window-client coordinates; exposed
// widgets appear as descendants.
Node snapshot(const RootView& root);

// Dispatches an accessibility action to the live view with `id`.
bool perform(RootView& root, uint64_t id, Action action,
             std::string_view value = {}, double number = 0.0);

}  // namespace a11y
}  // namespace kumiko
