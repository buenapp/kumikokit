#include "kumikokit/a11y.h"

#include <map>
#include <utility>

#include "kumikokit/app.h"
#include "kumikokit/ui/root_view.h"

namespace kumiko::a11y {

namespace {

std::map<uint64_t, Change> g_pending_changes;
ChangeSink* g_change_sink = nullptr;
bool g_flush_scheduled = false;

void schedule_flush() {
  if (g_flush_scheduled) return;
  g_flush_scheduled = true;
  try {
    post_to_ui([] { flush_changes(); });
  } catch (...) {
    g_flush_scheduled = false;
  }
}

void walk(const View& v, const RootView& root, Point origin,
          std::vector<Node>& out) {
  const Point abs{origin.x + v.bounds().x, origin.y + v.bounds().y};
  Node self;
  std::vector<Node>* sink = &out;
  if (v.a11y_exposed()) {
    self.id = v.a11y_id();
    self.role = v.a11y_role();
    self.name = v.a11y_name();
    self.description = v.a11y_description();
    self.value = v.a11y_value();
    self.bounds = {abs.x, abs.y, v.bounds().w, v.bounds().h};
    self.enabled = v.a11y_enabled();
    self.focused = v.a11y_report_focused() && root.focused() == &v;
    self.selected = v.a11y_selected();
    self.checkable = v.a11y_checkable();
    self.checked = v.a11y_checked();
    self.mixed = v.a11y_mixed();
    self.expandable = v.a11y_expandable();
    self.expanded = v.a11y_expanded();
    self.editable = v.a11y_editable();
    self.read_only = v.a11y_read_only();
    self.password = v.a11y_password();
    self.modal = v.a11y_modal();
    self.default_action = v.a11y_default_action();
    self.actions = v.a11y_actions();
    if (v.can_focus() && self.enabled)
      self.actions = self.actions | Action::Focus;
    double min_value = 0.0;
    double max_value = 0.0;
    double step = 0.0;
    double value = 0.0;
    if (v.a11y_range(&min_value, &max_value, &step, &value)) {
      self.has_range = true;
      self.min_value = min_value;
      self.max_value = max_value;
      self.step = step;
      self.range_value = value;
    }
    size_t start = 0;
    size_t end = 0;
    if (v.a11y_text_selection(&start, &end)) {
      self.has_text_selection = true;
      self.selection_start = start;
      self.selection_end = end;
    }
    self.item_count = v.a11y_item_count();
    self.index_in_set = v.a11y_index_in_set();
    self.item_id = v.a11y_item_id();
    sink = &self.children;
  }
  v.a11y_virtual_children(root, abs, *sink);
  for (const auto& child : v.children()) {
    if (child->visible()) walk(*child, root, abs, *sink);
  }
  if (v.a11y_exposed()) out.push_back(std::move(self));
}

View* find_view(View& v, uint64_t id) {
  if (!v.visible()) return nullptr;
  if (v.a11y_id() == id) return &v;
  for (const auto& child : v.children()) {
    if (View* found = find_view(*child, id)) return found;
  }
  return nullptr;
}

bool perform_virtual(View& v, uint64_t id, Action action,
                     std::string_view value, double number) {
  if (!v.visible()) return false;
  if (v.a11y_perform_virtual(id, action, value, number)) return true;
  for (const auto& child : v.children()) {
    if (perform_virtual(*child, id, action, value, number)) return true;
  }
  return false;
}

}  // namespace

Node snapshot(const RootView& root) {
  Node top;
  top.bounds = {0, 0, root.size().w, root.size().h};
  walk(root, root, {0, 0}, top.children);
  return top;
}

bool perform(RootView& root, uint64_t id, Action action, std::string_view value,
             double number) {
  View* view = find_view(root, id);
  if (!view) return perform_virtual(root, id, action, value, number);
  if (!view->a11y_enabled()) return false;
  Action actions = view->a11y_actions();
  if (view->can_focus()) actions = actions | Action::Focus;
  if (!has_action(actions, action)) return false;
  return view->a11y_perform(action, value, number);
}

void set_change_sink(ChangeSink* sink) {
  if (g_change_sink == sink) return;
  g_change_sink = sink;
  g_pending_changes.clear();
  g_flush_scheduled = false;
}

void notify_node(uint64_t node_id, Change changes) {
  if (!g_change_sink || node_id == 0 || changes == Change::None) return;
  g_pending_changes[node_id] = g_pending_changes[node_id] | changes;
  schedule_flush();
}

void notify(const View& view, Change changes) {
  notify_node(view.a11y_id(), changes);
}

void flush_changes() {
  g_flush_scheduled = false;
  ChangeSink* sink = g_change_sink;
  if (!sink) {
    g_pending_changes.clear();
    return;
  }
  if (g_pending_changes.empty()) return;
  std::vector<ChangeEvent> events;
  events.reserve(g_pending_changes.size());
  for (const auto& [node_id, changes] : g_pending_changes)
    events.push_back({node_id, changes});
  g_pending_changes.clear();
  sink->on_changes(events);
}

}  // namespace kumiko::a11y
