// Headless tests for drag and drop target selection, callback order and
// lifetimes, URI/text decoding and asynchronous drop tokens.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/drop_utils.h"
#include "kumikokit/drop.h"
#include "kumikokit/ui/dialog.h"
#include "kumikokit/ui/overlay.h"
#include "kumikokit/ui/root_view.h"
#include "kumikokit/ui/scrollview.h"
#include "kumikokit/ui/view.h"

namespace {

using namespace kumiko;

int g_failures = 0;

#define CHECK(cond)                                          \
  do {                                                       \
    if (!(cond)) {                                           \
      ++g_failures;                                          \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                        \
  } while (0)

struct Event {
  std::string view;
  std::string action;
  Point position;
  bool files = false;
  bool text = false;
  DropKind kind = DropKind::None;
  std::vector<std::string> dropped_files;
  std::string dropped_text;
};

class DropView final : public View {
 public:
  DropView(std::string view_name, DropKind accepted,
           std::vector<Event>* events)
      : name(std::move(view_name)), accept(accepted), log(events) {}

  std::string name;
  DropKind accept = DropKind::None;
  std::function<DropKind(const DragInfo&)> accept_fn;
  std::vector<Event>* log = nullptr;
  std::function<void(DropView&)> on_enter;
  std::function<void(DropView&)> on_move;
  std::function<void(DropView&)> on_leave;
  std::function<void(DropView&)> on_dropped;

  DropKind accepts_drop(const DragInfo& info) const override {
    return accept_fn ? accept_fn(info) : accept;
  }
  void on_drag_enter(const DragInfo& info) override {
    record("enter", info, DropKind::None, {}, {});
    if (on_enter) on_enter(*this);
  }
  void on_drag_move(const DragInfo& info) override {
    record("move", info, DropKind::None, {}, {});
    if (on_move) on_move(*this);
  }
  void on_drag_leave() override {
    if (log) log->push_back({name, "leave", {}, false, false,
                             DropKind::None, {}, {}});
    if (on_leave) on_leave(*this);
  }
  void on_drop(const DropEvent& event) override {
    if (log)
      log->push_back({name, "drop", event.position, false, false, event.kind,
                      event.files, event.text});
    if (on_dropped) on_dropped(*this);
  }

 private:
  void record(const char* action, const DragInfo& info, DropKind kind,
              std::vector<std::string> files, std::string text) {
    if (log)
      log->push_back({name, action, info.position, info.files, info.text,
                      kind, std::move(files), std::move(text)});
  }
};

std::string sequence(const std::vector<Event>& log) {
  std::string out;
  for (const Event& e : log) {
    if (!out.empty()) out += ",";
    out += e.view + ":" + e.action;
  }
  return out;
}

DragInfo files_at(Point p) { return {p, true, false}; }
DragInfo text_at(Point p) { return {p, false, true}; }
DragInfo both_at(Point p) { return {p, true, true}; }

struct ScrollBody final : public View {
  float preferred_height_for_width(float) const override { return 500.0f; }
};

class BlanketOverlay final : public OverlayLayer {
 public:
  View* hit_content(Point) override { return nullptr; }
};

void test_target_through_parents_and_positions() {
  RootView root;
  root.set_size({400, 300});
  std::vector<Event> log;
  auto* parent = root.add_child(std::make_unique<DropView>(
      "parent", DropKind::Files, &log));
  parent->set_bounds({20, 30, 300, 200});
  auto* child = parent->add_child(std::make_unique<DropView>(
      "child", DropKind::None, &log));
  child->set_bounds({10, 20, 100, 80});
  auto* grandchild = child->add_child(std::make_unique<View>());
  grandchild->set_bounds({5, 6, 20, 20});

  const DropKind kind = root.dispatch_drag(files_at({35, 57}));
  CHECK(kind == DropKind::Files);
  CHECK(sequence(log) == "parent:enter");
  CHECK(log.size() == 1);
  if (log.size() == 1) {
    CHECK(log[0].position.x == 15.0f && log[0].position.y == 27.0f);
    CHECK(log[0].files && !log[0].text);
  }
  root.dispatch_drop({{35, 57}, DropKind::Files, {"/tmp/a"}, {}});
  CHECK(sequence(log) == "parent:enter,parent:drop");
  if (log.size() == 2) {
    CHECK(log[1].position.x == 15.0f && log[1].position.y == 27.0f);
    CHECK(log[1].kind == DropKind::Files);
    CHECK(log[1].dropped_files == std::vector<std::string>({"/tmp/a"}));
  }

  // An answer the drag does not offer counts as None and passes upward.
  log.clear();
  root.remove_child(parent);
  auto* outer = root.add_child(std::make_unique<DropView>(
      "outer", DropKind::Files, &log));
  outer->set_bounds({0, 0, 400, 300});
  auto* inner_parent = outer->add_child(std::make_unique<DropView>(
      "inner", DropKind::Text, &log));
  inner_parent->set_bounds({20, 30, 300, 200});
  auto* leaf = inner_parent->add_child(
      std::make_unique<DropView>("leaf", DropKind::None, &log));
  leaf->set_bounds({10, 20, 100, 80});
  CHECK(root.dispatch_drag(files_at({35, 57})) == DropKind::Files);
  CHECK(sequence(log) == "outer:enter");
  root.dispatch_drag_leave();
  CHECK(sequence(log) == "outer:enter,outer:leave");

  // Nothing answers when a view asks for Text and only files are offered.
  log.clear();
  root.remove_child(outer);
  auto* text_only = root.add_child(std::make_unique<DropView>(
      "text", DropKind::Text, &log));
  text_only->set_bounds({0, 0, 400, 300});
  CHECK(root.dispatch_drag(files_at({10, 10})) == DropKind::None);
  CHECK(log.empty());
  CHECK(root.dispatch_drag(text_at({10, 10})) == DropKind::Text);
  CHECK(sequence(log) == "text:enter");
  root.dispatch_drag_leave();

  // A view taking both offered kinds picks the kind it answers.
  log.clear();
  auto* chooser = text_only->add_child(
      std::make_unique<DropView>("chooser", DropKind::Text, &log));
  chooser->set_bounds({0, 0, 50, 50});
  CHECK(root.dispatch_drag(both_at({10, 10})) == DropKind::Text);
  CHECK(sequence(log) == "chooser:enter");
  root.dispatch_drag_leave();

  // Nested and scrolled coordinates reach the drop view local position.
  RootView scroll_root;
  scroll_root.set_size({400, 300});
  std::vector<Event> scroll_log;
  auto* scroll = scroll_root.add_child(std::make_unique<ScrollView>());
  scroll->set_bounds({10, 20, 200, 100});
  auto body_owner = std::make_unique<ScrollBody>();
  auto* body_ptr = body_owner.get();
  scroll->set_contents(std::move(body_owner));
  auto* drop = body_ptr->add_child(std::make_unique<DropView>(
      "drop", DropKind::Files, &scroll_log));
  drop->set_bounds({5, 240, 150, 50});
  scroll_root.layout();
  scroll->set_scroll_offset(200.0f);
  CHECK(std::fabs(body_ptr->bounds().y + 200.0f) < 0.01f);
  const Point window_point{10.0f + 5.0f + 7.0f,
                           20.0f + body_ptr->bounds().y + 240.0f + 9.0f};
  CHECK(scroll_root.dispatch_drag(files_at(window_point)) == DropKind::Files);
  CHECK(scroll_log.size() == 1);
  if (scroll_log.size() == 1) {
    CHECK(scroll_log[0].position.x == 7.0f &&
          scroll_log[0].position.y == 9.0f);
  }
  CHECK(scroll->scroll_offset() == 200.0f);
}

void test_target_change_and_order() {
  RootView root;
  root.set_size({400, 200});
  std::vector<Event> log;
  auto* a = root.add_child(
      std::make_unique<DropView>("a", DropKind::Files, &log));
  a->set_bounds({0, 0, 180, 200});
  auto* b = root.add_child(
      std::make_unique<DropView>("b", DropKind::Files, &log));
  b->set_bounds({200, 0, 180, 200});

  CHECK(root.dispatch_drag(files_at({20, 20})) == DropKind::Files);
  CHECK(root.dispatch_drag(files_at({40, 30})) == DropKind::Files);
  CHECK(root.dispatch_drag(files_at({240, 30})) == DropKind::Files);
  CHECK(sequence(log) == "a:enter,a:move,a:leave,b:enter");
  CHECK(root.dispatch_drag(files_at({250, 40})) == DropKind::Files);
  root.dispatch_drop({{250, 40}, DropKind::Files, {"/one", "/two"}, {}});
  CHECK(sequence(log) ==
        "a:enter,a:move,a:leave,b:enter,b:move,b:drop");
  CHECK(log.back().position.x == 50.0f && log.back().position.y == 40.0f);
  CHECK(log.back().dropped_files ==
        std::vector<std::string>({"/one", "/two"}));
  root.dispatch_drag_leave();
  root.dispatch_drop({{1, 1}, DropKind::Files, {}, {}});
  CHECK(sequence(log) ==
        "a:enter,a:move,a:leave,b:enter,b:move,b:drop");

  // Moving to empty window space sends leave and no enter.
  log.clear();
  CHECK(root.dispatch_drag(files_at({20, 20})) == DropKind::Files);
  CHECK(root.dispatch_drag(files_at({190, 20})) == DropKind::None);
  CHECK(sequence(log) == "a:enter,a:leave");
  root.dispatch_drag_leave();
  CHECK(sequence(log) == "a:enter,a:leave");

  // Leaving without a drop sends exactly one leave.
  log.clear();
  CHECK(root.dispatch_drag(files_at({20, 20})) == DropKind::Files);
  root.dispatch_drag_leave();
  root.dispatch_drag_leave();
  root.dispatch_drop({{20, 20}, DropKind::Files, {}, {}});
  CHECK(sequence(log) == "a:enter,a:leave");
}

void test_modal_popup_and_blocked_input() {
  RootView root;
  root.set_size({400, 300});
  std::vector<Event> log;
  auto* target = root.add_child(
      std::make_unique<DropView>("target", DropKind::Files, &log));
  target->set_bounds({0, 0, 400, 300});

  CHECK(root.dispatch_drag(files_at({50, 50})) == DropKind::Files);
  CHECK(sequence(log) == "target:enter");

  // A modal dialog swallows a drag outside its panel.
  auto panel = std::make_unique<DropView>("panel", DropKind::None, &log);
  panel->set_bounds({0, 0, 100, 80});
  DialogLayer* dialog = DialogLayer::show(
      root, std::move(panel), {{100, 80}, true, "modal", "modal"});
  CHECK(dialog != nullptr);
  CHECK(root.dispatch_drag(files_at({50, 250})) == DropKind::None);
  CHECK(sequence(log) == "target:enter,target:leave");
  CHECK(root.dispatch_drag(files_at({50, 50})) == DropKind::None);
  CHECK(sequence(log) == "target:enter,target:leave");
  dialog->close();
  CHECK(sequence(log) == "target:enter,target:leave");

  // A blanket popup blocks underlying views too.
  log.clear();
  CHECK(root.dispatch_drag(files_at({50, 50})) == DropKind::Files);
  auto* overlay =
      root.add_child(std::make_unique<BlanketOverlay>());
  overlay->set_bounds({0, 0, 400, 300});
  CHECK(root.dispatch_drag(files_at({50, 50})) == DropKind::None);
  CHECK(sequence(log) == "target:enter,target:leave");
  root.remove_child(overlay);

  // Blocked input cancels the active target and refuses new drags.
  log.clear();
  CHECK(root.dispatch_drag(files_at({50, 50})) == DropKind::Files);
  root.set_input_blocked(true);
  CHECK(sequence(log) == "target:enter,target:leave");
  CHECK(root.dispatch_drag(files_at({50, 50})) == DropKind::None);
  root.dispatch_drop({{50, 50}, DropKind::Files, {"/x"}, {}});
  CHECK(sequence(log) == "target:enter,target:leave");
  root.set_input_blocked(false);
  CHECK(root.dispatch_drag(files_at({50, 50})) == DropKind::Files);
  CHECK(sequence(log) == "target:enter,target:leave,target:enter");
  root.dispatch_drag_leave();
}

void test_uri_list_parsing() {
  const std::string host = drop_detail::local_hostname();
  CHECK(!host.empty());
  const std::string list =
      "# comment\r\n"
      "file:///tmp/a%20b\r\n"
      "file://localhost/tmp/caf%C3%A9.txt\n"
      "file://" + host + "/tmp/x%25y\r\n"
      "https://example.test/file\r\n"
      "file://other-host.invalid/tmp/remote\r\n"
      "file:/tmp/one\r\n"
      "relative/path\r\n"
      "file:///tmp/bad%zz\r\n"
      "file:///tmp/nul%00x\r\n"
      "file:///tmp/100%25\r\n"
      "file:///tmp/hash%23name\r\n"
      "\r\n";
  const std::vector<std::string> files =
      drop_detail::parse_uri_list(list);
  const std::vector<std::string> expected = {
      "/tmp/a b",
      "/tmp/caf\xC3\xA9.txt",
      "/tmp/x%y",
      "/tmp/one",
      "/tmp/100%",
      "/tmp/hash#name"};
  CHECK(files == expected);

  CHECK(drop_detail::parse_uri_list("").empty());
  CHECK(drop_detail::parse_uri_list(
            "# only a comment\r\nhttps://x.test/\r\n"
            "file://remote.invalid/x\r\nrelative\r\n")
            .empty());
  // Encoded NUL and bad escapes drop the whole line, not part of it.
  CHECK(drop_detail::parse_uri_list(
            "file:///tmp/good\r\nfile:///tmp/bad%2\r\nfile:///tmp/after")
            == std::vector<std::string>({"/tmp/good", "/tmp/after"}));
  // Non-UTF-8 path bytes are passed through as system bytes.
  CHECK(drop_detail::parse_uri_list("file:///tmp/%FF%FE") ==
        std::vector<std::string>({"/tmp/\xFF\xFE"}));
}

void test_text_sanitizing() {
  CHECK(drop_detail::sanitize_text("plain \xD0\x94\xE6\x97\xA5") ==
        "plain \xD0\x94\xE6\x97\xA5");
  CHECK(drop_detail::sanitize_text(std::string("a\xFF") + "b") ==
        std::string("a\xEF\xBF\xBD") + "b");
  CHECK(drop_detail::sanitize_text(std::string_view("ok\0with nul", 11)) ==
        std::string("ok\0with nul", 11));

  std::string text = "keep";
  CHECK(drop_detail::decode_text_drop("plain \xD0\x94\xE6\x97\xA5", text));
  CHECK(text == "plain \xD0\x94\xE6\x97\xA5");
  CHECK(drop_detail::decode_text_drop(std::string("a\xFF") + "b", text));
  CHECK(text == std::string("a\xEF\xBF\xBD") + "b");
  CHECK(drop_detail::kMaxDropBytes == 64u * 1024u * 1024u);
  const std::string too_big(drop_detail::kMaxDropBytes + 1, 'a');
  text = "keep";
  CHECK(!drop_detail::decode_text_drop(too_big, text));
  CHECK(text == "keep");
}

void test_pending_drop_tokens() {
  RootView root;
  root.set_size({400, 200});
  std::vector<Event> log;
  auto* a = root.add_child(
      std::make_unique<DropView>("a", DropKind::Files, &log));
  a->set_bounds({0, 0, 180, 200});
  auto* b = root.add_child(
      std::make_unique<DropView>("b", DropKind::Text, &log));
  b->set_bounds({200, 0, 180, 200});

  CHECK(root.dispatch_drag(files_at({20, 20})) == DropKind::Files);
  const uint64_t first = root.release_drag_drop();
  CHECK(first != 0);
  // A second drag while the first read is pending is independent.
  CHECK(root.dispatch_drag(text_at({240, 30})) == DropKind::Text);
  const uint64_t second = root.release_drag_drop();
  CHECK(second != 0 && second != first);
  CHECK(sequence(log) == "a:enter,b:enter");
  CHECK(root.deliver_drop(
      second, {{240, 30}, DropKind::Text, {}, "second"}));
  CHECK(root.deliver_drop(
      first, {{20, 20}, DropKind::Files, {"/first"}, {}}));
  CHECK(sequence(log) == "a:enter,b:enter,b:drop,a:drop");
  if (log.size() == 4) {
    CHECK(log[2].dropped_text == "second");
    CHECK(log[2].kind == DropKind::Text);
    CHECK(log[2].position.x == 40.0f && log[2].position.y == 30.0f);
    CHECK(log[3].dropped_files ==
          std::vector<std::string>({"/first"}));
    CHECK(log[3].kind == DropKind::Files);
    CHECK(log[3].position.x == 20.0f && log[3].position.y == 20.0f);
  }
  CHECK(!root.deliver_drop(first, {}));
  root.fail_drop(first);
  CHECK(sequence(log) == "a:enter,b:enter,b:drop,a:drop");

  // Failure sends exactly one leave to the frozen target.
  log.clear();
  CHECK(root.dispatch_drag(files_at({20, 20})) == DropKind::Files);
  const uint64_t failed = root.release_drag_drop();
  root.fail_drop(failed);
  CHECK(sequence(log) == "a:enter,a:leave");
  root.fail_drop(failed);
  root.discard_drop(failed);
  CHECK(sequence(log) == "a:enter,a:leave");

  // Discard sends nothing.
  log.clear();
  CHECK(root.dispatch_drag(files_at({20, 20})) == DropKind::Files);
  const uint64_t discarded = root.release_drag_drop();
  root.discard_drop(discarded);
  CHECK(sequence(log) == "a:enter");
  CHECK(!root.deliver_drop(discarded, {}));
  root.fail_drop(discarded);
  CHECK(sequence(log) == "a:enter");

  // A removed target while a read is pending gets nothing; a target hidden
  // while still alive gets one leave immediately and its data is discarded.
  log.clear();
  CHECK(root.dispatch_drag(files_at({20, 20})) == DropKind::Files);
  const uint64_t gone = root.release_drag_drop();
  root.remove_child(a);
  CHECK(!root.deliver_drop(
      gone, {{20, 20}, DropKind::Files, {"/x"}, {}}));
  root.fail_drop(gone);
  CHECK(sequence(log) == "a:enter");

  log.clear();
  auto* c = root.add_child(
      std::make_unique<DropView>("c", DropKind::Files, &log));
  c->set_bounds({0, 0, 100, 100});
  CHECK(root.dispatch_drag(files_at({10, 10})) == DropKind::Files);
  const uint64_t hidden = root.release_drag_drop();
  c->set_visible(false);
  CHECK(sequence(log) == "c:enter,c:leave");
  CHECK(!root.deliver_drop(
      hidden, {{10, 10}, DropKind::Files, {"/x"}, {}}));
  root.fail_drop(hidden);
  root.discard_drop(hidden);
  CHECK(sequence(log) == "c:enter,c:leave");
  c->set_visible(true);
  CHECK(sequence(log) == "c:enter,c:leave");

  // Hiding an ancestor while a nested target's read is pending also sends
  // one leave to the frozen target.
  log.clear();
  auto* ancestor = root.add_child(
      std::make_unique<DropView>("ancestor", DropKind::None, &log));
  ancestor->set_bounds({0, 100, 300, 100});
  auto* nested = ancestor->add_child(
      std::make_unique<DropView>("nested", DropKind::Files, &log));
  nested->set_bounds({10, 10, 100, 50});
  CHECK(root.dispatch_drag(files_at({15, 115})) == DropKind::Files);
  const uint64_t nested_token = root.release_drag_drop();
  ancestor->set_visible(false);
  CHECK(sequence(log) == "nested:enter,nested:leave");
  CHECK(!root.deliver_drop(
      nested_token, {{15, 115}, DropKind::Files, {"/n"}, {}}));
  root.fail_drop(nested_token);
  CHECK(sequence(log) == "nested:enter,nested:leave");
}

enum class HideReadAction { DeleteTarget, DeleteOther, DeleteRoot, HideOther };

void test_hidden_read_callback_lifetimes() {
  for (HideReadAction action :
       {HideReadAction::DeleteTarget, HideReadAction::DeleteOther,
        HideReadAction::DeleteRoot, HideReadAction::HideOther}) {
    auto root = std::make_unique<RootView>();
    root->set_size({300, 200});
    std::vector<Event> log;
    auto* target = root->add_child(
        std::make_unique<DropView>("target", DropKind::Files, &log));
    target->set_bounds({0, 0, 150, 200});
    auto* other = root->add_child(
        std::make_unique<DropView>("other", DropKind::Files, &log));
    other->set_bounds({150, 0, 150, 200});
    RootView* root_ptr = root.get();
    int leave_calls = 0;
    target->on_leave = [&](DropView&) {
      ++leave_calls;
      switch (action) {
        case HideReadAction::DeleteTarget: {
          auto removed = root_ptr->remove_child(target);
          break;
        }
        case HideReadAction::DeleteOther: {
          auto removed = root_ptr->remove_child(other);
          break;
        }
        case HideReadAction::DeleteRoot:
          root.reset();
          break;
        case HideReadAction::HideOther:
          other->set_visible(false);
          break;
      }
    };
    CHECK(root->dispatch_drag(files_at({50, 50})) == DropKind::Files);
    const uint64_t token = root->release_drag_drop();
    CHECK(token != 0);
    target->set_visible(false);  // may delete target/root from the callback
    CHECK(leave_calls == 1);
    if (root) {
      CHECK(!root->deliver_drop(
          token, {{50, 50}, DropKind::Files, {"/x"}, {}}));
      root->fail_drop(token);
      root->discard_drop(token);
      CHECK(sequence(log) == "target:enter,target:leave");
    } else {
      CHECK(sequence(log) == "target:enter,target:leave");
    }
  }
}

enum class CallbackKind { Enter, Move, Leave, Drop };
enum class LifetimeAction { DeleteTarget, DeleteOther, DeleteRoot, OpenModal };

void test_callback_lifetimes() {
  for (CallbackKind callback :
       {CallbackKind::Enter, CallbackKind::Move, CallbackKind::Leave,
        CallbackKind::Drop}) {
    for (LifetimeAction action :
         {LifetimeAction::DeleteTarget, LifetimeAction::DeleteOther,
          LifetimeAction::DeleteRoot, LifetimeAction::OpenModal}) {
      auto root = std::make_unique<RootView>();
      root->set_size({300, 200});
      std::vector<Event> log;
      auto* target = root->add_child(std::make_unique<DropView>(
          "target", DropKind::Files, &log));
      target->set_bounds({0, 0, 150, 200});
      auto* other = root->add_child(std::make_unique<DropView>(
          "other", DropKind::Files, &log));
      other->set_bounds({150, 0, 150, 200});
      RootView* root_ptr = root.get();
      const auto act = [&](DropView&) {
        switch (action) {
          case LifetimeAction::DeleteTarget: {
            auto removed = root_ptr->remove_child(target);
            break;
          }
          case LifetimeAction::DeleteOther: {
            auto removed = root_ptr->remove_child(other);
            break;
          }
          case LifetimeAction::DeleteRoot: {
            root.reset();
            break;
          }
          case LifetimeAction::OpenModal: {
            auto panel = std::make_unique<View>();
            panel->set_bounds({0, 0, 60, 50});
            DialogLayer::show(*root_ptr, std::move(panel),
                              {{60, 50}, true, "m", "m"});
            break;
          }
        }
      };
      if (callback == CallbackKind::Enter) target->on_enter = act;
      if (callback == CallbackKind::Move) target->on_move = act;
      if (callback == CallbackKind::Leave) target->on_leave = act;
      if (callback == CallbackKind::Drop) target->on_dropped = act;

      if (root) {
        (void)root->dispatch_drag(files_at({50, 50}));
        if (callback == CallbackKind::Move && root)
          (void)root->dispatch_drag(files_at({60, 60}));
        if (root) {
          if (callback == CallbackKind::Leave)
            root->dispatch_drag_leave();
          else if (callback == CallbackKind::Drop)
            root->dispatch_drop({{50, 50}, DropKind::Files, {"/f"}, {}});
        }
      }
      // The root may be alive; make sure a later drag still dispatches
      // safely even after modal or view changes.
      if (root) {
        root->dispatch_drag(files_at({250, 50}));
        root->dispatch_drag_leave();
      }
    }
  }
}

}  // namespace

int main() {
  test_target_through_parents_and_positions();
  test_target_change_and_order();
  test_modal_popup_and_blocked_input();
  test_uri_list_parsing();
  test_text_sanitizing();
  test_pending_drop_tokens();
  test_hidden_read_callback_lifetimes();
  test_callback_lifetimes();
  if (g_failures == 0) {
    printf("PASS: drop_test\n");
    return 0;
  }
  printf("FAIL: %d failure(s)\n", g_failures);
  return 1;
}
