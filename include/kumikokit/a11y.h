#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "kumikokit/geometry.h"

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
};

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
