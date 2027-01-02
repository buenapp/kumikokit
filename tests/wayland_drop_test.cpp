// Wayland drag-and-drop coverage against the in-process test server:
// offers, copy-only actions, mime selection, pipe reads through the event
// loop, slow/timeout progress, rejection and cancellation, independent
// concurrent drops, window close during a read, legacy offer versions and
// the shared clipboard data device.

#include <wayland-client-protocol.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/clipboard.h"
#include "kumikokit/drop.h"
#include "kumikokit/ui/view.h"
#include "kumikokit/ui/widget.h"
#include "kumikokit/window.h"
#include "wayland_test_server.h"

namespace {

using namespace kumiko;

int g_failures = 0;
long long g_phase_ticks = 0;
std::chrono::steady_clock::time_point g_phase_start{};

long long phase_elapsed_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - g_phase_start)
      .count();
}

void fail(const char* what) {
  ++g_failures;
  printf("FAIL: %s\n", what);
  fflush(stdout);
}

struct Event {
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
  DropView(DropKind accept_kind, std::vector<Event>* log)
      : accept(accept_kind), log_(log) {}

  DropKind accept = DropKind::None;
  std::vector<Event>* log_ = nullptr;

  DropKind accepts_drop(const DragInfo&) const override { return accept; }
  void on_drag_enter(const DragInfo& info) override { record("enter", info); }
  void on_drag_move(const DragInfo& info) override { record("move", info); }
  void on_drag_leave() override {
    Event e;
    e.action = "leave";
    if (log_) log_->push_back(std::move(e));
  }
  void on_drop(const DropEvent& event) override {
    Event e;
    e.action = "drop";
    e.position = event.position;
    e.kind = event.kind;
    e.dropped_files = event.files;
    e.dropped_text = event.text;
    if (log_) log_->push_back(std::move(e));
  }

 private:
  void record(const char* action, const DragInfo& info) {
    Event e;
    e.action = action;
    e.position = info.position;
    e.files = info.files;
    e.text = info.text;
    if (log_) log_->push_back(std::move(e));
  }
};

std::string sequence(const std::vector<Event>& log) {
  std::string out;
  for (const Event& e : log) {
    if (!out.empty()) out += ",";
    out += e.action;
  }
  return out;
}

bool near(float a, float b) { return a > b - 0.01f && a < b + 0.01f; }

bool event_at(const Event& e, const char* action, float x, float y) {
  return e.action == action && near(e.position.x, x) && near(e.position.y, y);
}

constexpr float kFrameX = 1.0f;
constexpr float kTitleBar = 30.0f;

double surface_x(float content_x) { return kFrameX + content_x; }
double surface_y(float content_y) { return kTitleBar + content_y; }

struct Phase {
  std::string name;
  std::function<void()> begin;
  std::function<bool()> ready;
  int timeout_ms = 3000;
};

class Runner {
 public:
  explicit Runner(std::vector<Phase> phases) : phases_(std::move(phases)) {}

  void attach() {
    timer_ = set_timer(
        std::chrono::milliseconds(10), [this] { tick(); }, true);
  }

  void tick() {
    if (finished_) return;
    if (!active_) {
      if (next_ >= phases_.size()) {
        finished_ = true;
        if (timer_) cancel_timer(timer_);
        printf(g_failures ? "FAIL: %d failure(s)\n" : "PASS: wayland_drop_test\n",
               g_failures);
        fflush(stdout);
        std::_Exit(g_failures ? 1 : 0);
      }
      active_ = &phases_[next_++];
      started_ = std::chrono::steady_clock::now();
      g_phase_start = started_;
      g_phase_ticks = 0;
      ticks_ = 0;
      if (active_->begin) active_->begin();
      return;
    }
    ++ticks_;
    ++g_phase_ticks;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started_);
    if (active_->ready && active_->ready()) {
      active_ = nullptr;
      return;
    }
    if (elapsed.count() > active_->timeout_ms) {
      printf("FAIL: phase timed out: %s\n", active_->name.c_str());
      fflush(stdout);
      std::_Exit(1);
    }
  }

  long long elapsed_ms() const {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - started_)
        .count();
  }
  int ticks() const { return ticks_; }

 private:
  std::vector<Phase> phases_;
  size_t next_ = 0;
  const Phase* active_ = nullptr;
  std::chrono::steady_clock::time_point started_{};
  int ticks_ = 0;
  TimerId timer_ = 0;
  bool finished_ = false;
};

class RawDelegate final : public WindowDelegate {
 public:
  void on_paint(Canvas&) override {}
  DropKind on_drag(const DragInfo& info) override {
    last_drag = info;
    ++drag_calls;
    return DropKind::Text;
  }
  void on_drag_leave() override { ++leaves; }
  void on_drop(const DropEvent& event) override {
    dropped = event;
    has_drop = true;
  }

  DragInfo last_drag;
  int drag_calls = 0;
  int leaves = 0;
  DropEvent dropped;
  bool has_drop = false;
};

constexpr uint32_t kCopy = WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
constexpr size_t kDropCap = 64u * 1024u * 1024u;

}  // namespace

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  const bool legacy = argc > 1 && strcmp(argv[1], "legacy") == 0;
  if (!wayland_test_server::start(legacy ? 2 : 3)) {
    printf("FAIL: Wayland test server did not start\n");
    return 1;
  }

  WindowDesc keeper_desc;
  keeper_desc.title = "kk drop keeper";
  keeper_desc.width = 200;
  keeper_desc.height = 120;
  auto keeper = Widget::create(keeper_desc);
  if (!keeper) {
    printf("no display, skipped\n");
    return 77;
  }
  keeper->show();

  WindowDesc main_desc;
  main_desc.title = "kk drop main";
  main_desc.width = 360;
  main_desc.height = 240;
  auto main_widget = Widget::create(main_desc);
  if (!main_widget) {
    printf("no display, skipped\n");
    return 77;
  }
  std::vector<Event> log;
  std::vector<Event> temp_log;
  auto* a = main_widget->root().add_child(
      std::make_unique<DropView>(DropKind::Files, &log));
  a->set_bounds({10, 20, 150, 150});
  auto* b = main_widget->root().add_child(
      std::make_unique<DropView>(DropKind::Text, &log));
  b->set_bounds({180, 20, 150, 150});
  main_widget->show();

  // The shared data device still serves self-copy/paste while drags exist.
  Clipboard::instance().set_text("clipboard before drags");
  if (!Clipboard::instance().has_text() ||
      Clipboard::instance().get_text() != "clipboard before drags")
    fail("clipboard did not keep working before drags");

  std::vector<Phase> phases;
  phases.push_back({"windows shown", {}, [] {
                      return wayland_test_server::windows_shown() >= 2;
                    }});

  size_t base = 0;
  size_t files_offer = 0;
  size_t text_offer = 0;
  size_t title_offer = 0;
  size_t actions_offer = 0;
  size_t motion_offer = 0;
  size_t empty_offer = 0;
  size_t slow_offer = 0;
  std::string slow_uri = "file:///tmp/" + std::string(4080, 'a');
  size_t never_offer = 0;
  size_t cap_offer = 0;
  size_t first_offer = 0;
  size_t second_offer = 0;
  WindowDesc temp_desc;
  temp_desc.title = "kk drop temp";
  temp_desc.width = 240;
  temp_desc.height = 160;
  std::unique_ptr<Widget> temp;
  DropView* temp_view = nullptr;
  size_t close_offer = 0;
  RawDelegate raw_delegate;
  WindowDesc raw_desc;
  raw_desc.title = "kk drop raw";
  raw_desc.width = 240;
  raw_desc.height = 160;
  std::unique_ptr<Window> raw;
  size_t raw_offer = 0;

  if (legacy) {
    phases.push_back({"legacy enter", [&] {
                        log.clear();
                        a->accept = DropKind::Files;
                        base = wayland_test_server::drag_offer_count();
                        wayland_test_server::drag_enter(
                            1, surface_x(15), surface_y(27),
                            {{"text/plain;charset=utf-8", "ignored"},
                             {"text/uri-list",
                              "file:///tmp/legacy%20file\r\n"}});
                      },
                      [&] {
                        if (wayland_test_server::drag_offer_count() <= base)
                          return false;
                        const auto rec = wayland_test_server::drag_offer(base);
                        return rec.accepted_called && !rec.accepted_null &&
                               rec.accepted_mime == "text/uri-list" &&
                               rec.accepted_history ==
                                   std::vector<std::string>(
                                       {"text/uri-list"}) &&
                               !rec.set_actions_called &&
                               rec.actions_history.empty() &&
                               rec.preferred_actions_history.empty() &&
                               rec.action_history.empty() &&
                               log.size() == 1 &&
                               event_at(log[0], "enter", 5, 7);
                      }});
    phases.push_back({"legacy drop", [&] { wayland_test_server::drag_drop(); },
                      [&] {
                        if (log.size() < 2 || log.back().action != "drop")
                          return false;
                        const auto rec = wayland_test_server::drag_offer(base);
                        if (!rec.destroyed || rec.finish_called) return false;
                        if (sequence(log) != "enter,drop") return false;
                        if (log.back().kind != DropKind::Files ||
                            log.back().dropped_files !=
                                std::vector<std::string>(
                                    {"/tmp/legacy file"}))
                          return false;
                        return rec.receive_called &&
                               rec.received_mime == "text/uri-list";
                      }});
  } else {
    // 1. File drop over a view child: type flags, mime, local coordinates,
    // status action/rect and finish after the pipe reaches EOF.
    phases.push_back({"files enter", [&] {
                        log.clear();
                        a->accept = DropKind::Files;
                        files_offer =
                            wayland_test_server::drag_offer_count();
                        wayland_test_server::drag_enter(
                            1, surface_x(15), surface_y(27),
                            {{"text/uri-list",
                              "# comment\r\nfile:///tmp/one%20two\r\n"
                              "file://localhost/tmp/caf%C3%A9\r\n"
                              "https://example.test/x\r\n"},
                             {"text/plain;charset=utf-8", "ignored"}});
                      },
                      [&] {
                        if (wayland_test_server::drag_offer_count() <=
                            files_offer)
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(files_offer);
                        return rec.accepted_called && !rec.accepted_null &&
                               rec.accepted_mime == "text/uri-list" &&
                               rec.accept_serial != 0 &&
                               rec.set_actions_called &&
                               rec.dnd_actions == kCopy &&
                               rec.preferred_action == kCopy &&
                               rec.action_sent == kCopy && log.size() == 1 &&
                               event_at(log[0], "enter", 5, 7) &&
                               log[0].files && log[0].text;
                      }});
    phases.push_back({"files motion", [&] {
                        wayland_test_server::drag_motion(
                            surface_x(18), surface_y(29));
                      },
                      [&] {
                        if (log.size() != 2 ||
                            !event_at(log[1], "move", 8, 9))
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(files_offer);
                        return rec.actions_history ==
                                   std::vector<uint32_t>({kCopy}) &&
                               rec.accepted_history ==
                                   std::vector<std::string>(
                                       {"text/uri-list"});
                      }});
    phases.push_back({"files drop", [&] { wayland_test_server::drag_drop(); },
                      [&] {
                        if (log.size() < 3 || log.back().action != "drop")
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(files_offer);
                        if (!rec.finish_called || !rec.destroyed ||
                            rec.receive_count != 1 ||
                            rec.received_mime != "text/uri-list")
                          return false;
                        return sequence(log) == "enter,move,drop" &&
                               log.back().kind == DropKind::Files &&
                               event_at(log.back(), "drop", 8, 9) &&
                               log.back().dropped_files ==
                                   std::vector<std::string>(
                                       {"/tmp/one two", "/tmp/caf\xC3\xA9"});
                      }});

    // 2. Text drop: invalid UTF-8 becomes U+FFFD and the best text mime wins.
    phases.push_back({"text enter", [&] {
                        log.clear();
                        a->accept = DropKind::Text;
                        text_offer =
                            wayland_test_server::drag_offer_count();
                        wayland_test_server::drag_enter(
                            1, surface_x(12), surface_y(23),
                            {{"text/plain", "ignored"},
                             {"text/plain;charset=utf-8",
                              std::string("hi\xFF") + "there"}});
                      },
                      [&] {
                        if (wayland_test_server::drag_offer_count() <=
                            text_offer)
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(text_offer);
                        return rec.accepted_called && !rec.accepted_null &&
                               rec.accepted_mime ==
                                   "text/plain;charset=utf-8" &&
                               log.size() == 1 &&
                               event_at(log[0], "enter", 2, 3) &&
                               !log[0].files && log[0].text;
                      }});
    phases.push_back({"text drop", [&] { wayland_test_server::drag_drop(); },
                      [&] {
                        if (log.size() < 2 || log.back().action != "drop")
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(text_offer);
                        return rec.finish_called && rec.destroyed &&
                               rec.receive_count == 1 &&
                               rec.received_mime ==
                                   "text/plain;charset=utf-8" &&
                               sequence(log) == "enter,drop" &&
                               log.back().kind == DropKind::Text &&
                               event_at(log.back(), "drop", 2, 3) &&
                               log.back().dropped_text ==
                                   std::string("hi\xEF\xBF\xBD") + "there";
                      }});

    // 3. Client-side title bar is not content: rejected and no callbacks.
    phases.push_back({"title bar enter", [&] {
                        log.clear();
                        a->accept = DropKind::Files;
                        title_offer =
                            wayland_test_server::drag_offer_count();
                        wayland_test_server::drag_enter(
                            1, surface_x(20), 10.0,
                            {{"text/uri-list", "file:///tmp/title\r\n"}});
                      },
                      [&] {
                        if (wayland_test_server::drag_offer_count() <=
                            title_offer)
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(title_offer);
                        return rec.accepted_called && rec.accepted_null &&
                               rec.accepted_mime.empty() &&
                               rec.accepted_history ==
                                   std::vector<std::string>({""}) &&
                               rec.set_actions_called &&
                               rec.dnd_actions == 0 &&
                               rec.preferred_action == 0 &&
                               rec.actions_history ==
                                   std::vector<uint32_t>({0}) &&
                               rec.preferred_actions_history ==
                                   std::vector<uint32_t>({0}) &&
                               rec.action_sent == 0 &&
                               rec.action_history ==
                                   std::vector<uint32_t>({0}) &&
                               log.empty();
                      }});
    phases.push_back({"title bar drop", [&] {
                        wayland_test_server::drag_drop();
                      },
                      [&] {
                        const auto rec =
                            wayland_test_server::drag_offer(title_offer);
                        return rec.destroyed && !rec.finish_called &&
                               rec.actions_history ==
                                   std::vector<uint32_t>({0}) &&
                               rec.accepted_history ==
                                   std::vector<std::string>({""}) &&
                               log.empty();
                      }});

    // 3b. Copy pointer actions follow refusal, acceptance and refusal:
    // none, copy, none, and repeated motion without changes sends nothing.
    phases.push_back({"actions refused enter", [&] {
                        log.clear();
                        a->accept = DropKind::Files;
                        actions_offer =
                            wayland_test_server::drag_offer_count();
                        wayland_test_server::drag_enter(
                            1, surface_x(20), 10.0,
                            {{"text/uri-list", "file:///tmp/actions\r\n"}});
                      },
                      [&] {
                        if (wayland_test_server::drag_offer_count() <=
                            actions_offer)
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(actions_offer);
                        return rec.accepted_called && rec.accepted_null &&
                               rec.accepted_mime.empty() &&
                               rec.accepted_history ==
                                   std::vector<std::string>({""}) &&
                               rec.actions_history ==
                                   std::vector<uint32_t>({0}) &&
                               rec.preferred_actions_history ==
                                   std::vector<uint32_t>({0}) &&
                               rec.action_history ==
                                   std::vector<uint32_t>({0}) &&
                               rec.dnd_actions == 0 &&
                               rec.preferred_action == 0 &&
                               log.empty();
                      }});
    phases.push_back({"actions accepted motion", [&] {
                        wayland_test_server::drag_motion(
                            surface_x(15), surface_y(27));
                      },
                      [&] {
                        if (log.size() != 1 ||
                            !event_at(log[0], "enter", 5, 7))
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(actions_offer);
                        return !rec.accepted_null &&
                               rec.accepted_mime == "text/uri-list" &&
                               rec.accepted_history ==
                                   std::vector<std::string>(
                                       {"", "text/uri-list"}) &&
                               rec.actions_history ==
                                   std::vector<uint32_t>({0, kCopy}) &&
                               rec.preferred_actions_history ==
                                   std::vector<uint32_t>({0, kCopy}) &&
                               rec.action_history ==
                                   std::vector<uint32_t>({0, kCopy}) &&
                               rec.dnd_actions == kCopy &&
                               rec.preferred_action == kCopy;
                      }});
    phases.push_back({"actions refused motion", [&] {
                        wayland_test_server::drag_motion(
                            surface_x(20), 10.0);
                      },
                      [&] {
                        if (sequence(log) != "enter,leave") return false;
                        const auto rec =
                            wayland_test_server::drag_offer(actions_offer);
                        return rec.accepted_null &&
                               rec.accepted_mime.empty() &&
                               rec.accepted_history ==
                                   std::vector<std::string>(
                                       {"", "text/uri-list", ""}) &&
                               rec.actions_history ==
                                   std::vector<uint32_t>({0, kCopy, 0}) &&
                               rec.preferred_actions_history ==
                                   std::vector<uint32_t>({0, kCopy, 0}) &&
                               rec.action_history ==
                                   std::vector<uint32_t>({0, kCopy, 0}) &&
                               rec.dnd_actions == 0 &&
                               rec.preferred_action == 0;
                      }});
    phases.push_back({"actions stable refused", [&] {
                        wayland_test_server::drag_motion(
                            surface_x(30), 12.0);
                      },
                      [&] {
                        if (g_phase_ticks < 3) return false;
                        const auto rec =
                            wayland_test_server::drag_offer(actions_offer);
                        return rec.accepted_history ==
                                   std::vector<std::string>(
                                       {"", "text/uri-list", ""}) &&
                               rec.actions_history ==
                                   std::vector<uint32_t>({0, kCopy, 0}) &&
                               rec.action_history ==
                                   std::vector<uint32_t>({0, kCopy, 0}) &&
                               sequence(log) == "enter,leave";
                      }});
    phases.push_back({"actions leave", [&] {
                        wayland_test_server::drag_leave();
                      },
                      [&] {
                        const auto rec =
                            wayland_test_server::drag_offer(actions_offer);
                        return rec.destroyed && !rec.finish_called &&
                               sequence(log) == "enter,leave";
                      }});

    // 4. Enter in content, move into title bar leaves, move back enters.
    phases.push_back({"content enter", [&] {
                        log.clear();
                        a->accept = DropKind::Files;
                        motion_offer =
                            wayland_test_server::drag_offer_count();
                        wayland_test_server::drag_enter(
                            1, surface_x(14), surface_y(25),
                            {{"text/uri-list", "file:///tmp/move\r\n"}});
                      },
                      [&] {
                        if (wayland_test_server::drag_offer_count() <=
                            motion_offer)
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(motion_offer);
                        return rec.accepted_called && !rec.accepted_null &&
                               rec.accepted_mime == "text/uri-list" &&
                               sequence(log) == "enter";
                      }});
    phases.push_back({"move to title bar", [&] {
                        wayland_test_server::drag_motion(surface_x(20), 10.0);
                      },
                      [&] {
                        const auto rec =
                            wayland_test_server::drag_offer(motion_offer);
                        return sequence(log) == "enter,leave" &&
                               rec.accepted_null &&
                               rec.accepted_mime.empty();
                      }});
    phases.push_back({"move back to content", [&] {
                        wayland_test_server::drag_motion(
                            surface_x(16), surface_y(26));
                      },
                      [&] {
                        const auto rec =
                            wayland_test_server::drag_offer(motion_offer);
                        return sequence(log) == "enter,leave,enter" &&
                               !rec.accepted_null &&
                               rec.accepted_mime == "text/uri-list";
                      }});
    phases.push_back({"leave drag", [&] {
                        wayland_test_server::drag_leave();
                      },
                      [&] {
                        const auto rec =
                            wayland_test_server::drag_offer(motion_offer);
                        return sequence(log) == "enter,leave,enter,leave" &&
                               rec.destroyed && !rec.finish_called;
                      }});

    // 5. Empty/invalid URI list fails the drop with leave, no finish.
    phases.push_back({"empty files enter", [&] {
                        log.clear();
                        a->accept = DropKind::Files;
                        empty_offer =
                            wayland_test_server::drag_offer_count();
                        wayland_test_server::drag_enter(
                            1, surface_x(15), surface_y(27),
                            {{"text/uri-list",
                              "# only comment\r\nhttps://x.test/file\r\n"
                              "file://remote.invalid/x\r\n"}});
                      },
                      [&] {
                        if (wayland_test_server::drag_offer_count() <=
                            empty_offer)
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(empty_offer);
                        return rec.accepted_called && !rec.accepted_null &&
                               rec.accepted_mime == "text/uri-list" &&
                               sequence(log) == "enter";
                      }});
    phases.push_back({"empty files drop", [&] {
                        wayland_test_server::drag_drop();
                      },
                      [&] {
                        if (sequence(log) != "enter,leave") return false;
                        const auto rec =
                            wayland_test_server::drag_offer(empty_offer);
                        return rec.accepted_null && rec.destroyed &&
                               !rec.finish_called &&
                               rec.accepted_history ==
                                   std::vector<std::string>(
                                       {"text/uri-list", ""}) &&
                               rec.actions_history ==
                                   std::vector<uint32_t>({kCopy, 0});
                      }});

    // 6. Slow progress keeps resetting the 5 s deadline while the event loop
    // keeps running: 4 chunks * 1400 ms exceeds 5 s total but no gap does.
    phases.push_back({"slow enter", [&] {
                        log.clear();
                        a->accept = DropKind::Files;
                        slow_offer =
                            wayland_test_server::drag_offer_count();
                        wayland_test_server::drag_enter(
                            1, surface_x(15), surface_y(27),
                            {{"text/uri-list", slow_uri}},
                            wayland_test_server::DragMode::kSlow, 1400);
                      },
                      [&] {
                        if (wayland_test_server::drag_offer_count() <=
                            slow_offer)
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(slow_offer);
                        return rec.accepted_called && !rec.accepted_null &&
                               sequence(log) == "enter";
                      }});
    phases.push_back({"slow drop", [&] {
                        wayland_test_server::drag_drop();
                      },
                      [&] {
                        if (log.size() < 2 || log.back().action != "drop")
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(slow_offer);
                        if (!rec.finish_called || !rec.destroyed)
                          return false;
                        if (log.back().kind != DropKind::Files ||
                            log.back().dropped_files.size() != 1 ||
                            log.back().dropped_files[0] != "/tmp/" +
                                std::string(4080, 'a'))
                          return false;
                        return sequence(log) == "enter,drop" &&
                               phase_elapsed_ms() > 5000 &&
                               g_phase_ticks > 100;
                      },
                      10000});

    // 7. A never-ending source times out after the 5 s deadline with leave
    // and no finish; the loop keeps ticking during the wait.
    phases.push_back({"never enter", [&] {
                        log.clear();
                        a->accept = DropKind::Text;
                        never_offer =
                            wayland_test_server::drag_offer_count();
                        wayland_test_server::drag_enter(
                            1, surface_x(14), surface_y(24),
                            {{"text/plain;charset=utf-8", "never"}},
                            wayland_test_server::DragMode::kNever);
                      },
                      [&] {
                        if (wayland_test_server::drag_offer_count() <=
                            never_offer)
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(never_offer);
                        return rec.accepted_called && !rec.accepted_null &&
                               sequence(log) == "enter";
                      }});
    phases.push_back({"never drop timeout", [&] {
                        wayland_test_server::drag_drop();
                      },
                      [&] {
                        if (sequence(log) != "enter,leave") return false;
                        const auto rec =
                            wayland_test_server::drag_offer(never_offer);
                        return rec.accepted_null && rec.destroyed &&
                               !rec.finish_called &&
                               phase_elapsed_ms() >= 4800 &&
                               g_phase_ticks > 100;
                      },
                      9000});

    // 7b. Crossing the 64 MiB cap fails with leave and no finish.
    phases.push_back({"cap enter", [&] {
                        log.clear();
                        a->accept = DropKind::Text;
                        cap_offer =
                            wayland_test_server::drag_offer_count();
                        wayland_test_server::drag_enter(
                            1, surface_x(14), surface_y(24),
                            {{"text/plain;charset=utf-8",
                              std::string(kDropCap + 1, 'a')}});
                      },
                      [&] {
                        if (wayland_test_server::drag_offer_count() <=
                            cap_offer)
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(cap_offer);
                        return rec.accepted_called && !rec.accepted_null &&
                               sequence(log) == "enter";
                      }});
    phases.push_back({"cap drop", [&] {
                        wayland_test_server::drag_drop();
                      },
                      [&] {
                        if (sequence(log) != "enter,leave") return false;
                        const auto rec =
                            wayland_test_server::drag_offer(cap_offer);
                        return rec.accepted_null && rec.destroyed &&
                               !rec.finish_called;
                      },
                      15000});

    // 8. Independent concurrent drops: first files drop is slow; second text
    // drag on another view completes and drops before the first arrives.
    phases.push_back({"parallel first enter", [&] {
                        log.clear();
                        a->accept = DropKind::Files;
                        b->accept = DropKind::Text;
                        first_offer =
                            wayland_test_server::drag_offer_count();
                        wayland_test_server::drag_enter(
                            1, surface_x(15), surface_y(27),
                            {{"text/uri-list", "file:///tmp/slow-first"}},
                            wayland_test_server::DragMode::kSlow, 1200);
                      },
                      [&] {
                        if (wayland_test_server::drag_offer_count() <=
                            first_offer)
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(first_offer);
                        return rec.accepted_called && !rec.accepted_null &&
                               sequence(log) == "enter";
                      }});
    phases.push_back({"parallel first drop", [&] {
                        wayland_test_server::drag_drop();
                      },
                      [&] {
                        return wayland_test_server::drag_offer(first_offer)
                            .receive_called &&
                               sequence(log) == "enter";
                      }});
    phases.push_back({"parallel second enter", [&] {
                        second_offer =
                            wayland_test_server::drag_offer_count();
                        wayland_test_server::drag_enter(
                            1, surface_x(195), surface_y(47),
                            {{"text/plain;charset=utf-8", "second"}});
                      },
                      [&] {
                        if (wayland_test_server::drag_offer_count() <=
                            second_offer)
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(second_offer);
                        return rec.accepted_called && !rec.accepted_null &&
                               rec.accepted_mime ==
                                   "text/plain;charset=utf-8" &&
                               log.size() == 2 &&
                               event_at(log[1], "enter", 15, 27);
                      }});
    phases.push_back({"parallel second drop", [&] {
                        wayland_test_server::drag_drop();
                      },
                      [&] {
                        if (log.size() < 3 || log.back().action != "drop")
                          return false;
                        if (log.back().dropped_text != "second" ||
                            !event_at(log.back(), "drop", 15, 27))
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(second_offer);
                        return rec.finish_called && rec.destroyed &&
                               sequence(log) == "enter,enter,drop";
                      }});
    phases.push_back({"parallel first completes", [&] {},
                      [&] {
                        if (log.size() < 4 || log.back().action != "drop")
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(first_offer);
                        return rec.finish_called && rec.destroyed &&
                               sequence(log) == "enter,enter,drop,drop" &&
                               log.back().dropped_files ==
                                   std::vector<std::string>(
                                       {"/tmp/slow-first"});
                      },
                      5000});

    // 9. Closing the target window while a read is pending gets no callback
    // and ends the read cleanly. The compositor sees the offer destroyed.
    phases.push_back({"temp window shown", [&] {
                        temp = Widget::create(temp_desc);
                        if (!temp) return;
                        temp_view = temp->root().add_child(
                            std::make_unique<DropView>(DropKind::Files,
                                                       &temp_log));
                        temp_view->set_bounds({0, 0, 240, 160});
                        temp->show();
                      },
                      [&] {
                        return temp &&
                               wayland_test_server::windows_shown() >= 3;
                      }});
    phases.push_back({"temp enter", [&] {
                        temp_log.clear();
                        close_offer =
                            wayland_test_server::drag_offer_count();
                        wayland_test_server::drag_enter(
                            2, surface_x(50), surface_y(60),
                            {{"text/uri-list", "file:///tmp/closing"}},
                            wayland_test_server::DragMode::kSlow, 300);
                      },
                      [&] {
                        if (wayland_test_server::drag_offer_count() <=
                            close_offer)
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(close_offer);
                        return rec.accepted_called && !rec.accepted_null &&
                               sequence(temp_log) == "enter";
                      }});
    phases.push_back({"temp drop then close", [&] {
                        wayland_test_server::drag_drop();
                      },
                      [&] {
                        if (!wayland_test_server::drag_offer(close_offer)
                                 .receive_called)
                          return false;
                        temp.reset();
                        return true;
                      }});
    phases.push_back({"temp close settled", [&] {
                        // Wait past the slow payload's normal completion to
                        // ensure the cancelled read produces nothing.
                      },
                      [&] {
                        const auto rec =
                            wayland_test_server::drag_offer(close_offer);
                        return rec.destroyed && !rec.finish_called &&
                               sequence(temp_log) == "enter";
                      },
                      2500});

    // 10. A raw WindowDelegate receives drag/drop without a Widget host.
    phases.push_back({"raw window shown", [&] {
                        raw = Window::create(raw_desc, raw_delegate);
                        if (raw) raw->show();
                      },
                      [&] {
                        return raw &&
                               wayland_test_server::windows_shown() >= 4;
                      }});
    phases.push_back({"raw enter", [&] {
                        raw_offer =
                            wayland_test_server::drag_offer_count();
                        wayland_test_server::drag_enter(
                            3, surface_x(40), surface_y(50),
                            {{"text/plain;charset=utf-8", "raw text"}});
                      },
                      [&] {
                        if (wayland_test_server::drag_offer_count() <=
                            raw_offer)
                          return false;
                        const auto rec =
                            wayland_test_server::drag_offer(raw_offer);
                        return rec.accepted_called && !rec.accepted_null &&
                               raw_delegate.drag_calls >= 1 &&
                               near(raw_delegate.last_drag.position.x, 40) &&
                               near(raw_delegate.last_drag.position.y, 50);
                      }});
    phases.push_back({"raw drop", [&] {
                        wayland_test_server::drag_drop();
                      },
                      [&] {
                        if (!raw_delegate.has_drop) return false;
                        const auto rec =
                            wayland_test_server::drag_offer(raw_offer);
                        return rec.finish_called && rec.destroyed &&
                               raw_delegate.dropped.kind == DropKind::Text &&
                               raw_delegate.dropped.text == "raw text" &&
                               raw_delegate.leaves == 0;
                      }});

    // 11. Clipboard still works with the same data device after drags.
    phases.push_back({"clipboard after drags", [&] {
                        Clipboard::instance().set_text("after drags");
                      },
                      [] {
                        return Clipboard::instance().has_text() &&
                               Clipboard::instance().get_text() ==
                                   "after drags";
                      }});
  }

  Runner runner(std::move(phases));
  runner.attach();
  return run();
}
