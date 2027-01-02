// X11 XDND coverage with a second X connection acting as the drag source:
// XdndAware, enter/type list (>3), position/status with empty rects, drop,
// non-blocking XdndSelection reads including INCR, XdndFinished success and
// failure, copy-only action, old source versions down to v3, the 5 s
// deadline, the 64 MiB cap, source destruction and concurrent drops.

#include <xcb/xcb.h>

#include <algorithm>
#include <chrono>
#include <cmath>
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
  std::vector<Event>* log_ = nullptr;
};

std::string sequence(const std::vector<Event>& log) {
  std::string out;
  for (const Event& e : log) {
    if (!out.empty()) out += ",";
    out += e.action;
  }
  return out;
}

bool near(float a, float b) { return std::fabs(a - b) < 0.55f; }

bool event_at(const Event& e, const char* action, float x, float y) {
  return e.action == action && near(e.position.x, x) && near(e.position.y, y);
}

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

enum class SourceMode { kNormal, kRefuse, kIncr, kNever, kIncrHugeHint };

struct Payload {
  SourceMode mode = SourceMode::kNormal;
  std::string data;
  std::vector<std::string> chunks;
  uint32_t delay_ms = 0;
  uint32_t huge_hint = 0;
};

struct StatusMsg {
  xcb_window_t source = 0;
  xcb_window_t target = 0;
  uint32_t flags = 0;
  uint32_t rect_xy = 0;
  uint32_t rect_wh = 0;
  uint32_t action = 0;
};

struct FinishedMsg {
  xcb_window_t source = 0;
  xcb_window_t target = 0;
  uint32_t flags = 0;
  uint32_t action = 0;
};

struct WinInfo {
  int ox = 0;
  int oy = 0;
  double scale = 1.0;
};

class Source {
 public:
  bool init() {
    conn_ = xcb_connect(nullptr, nullptr);
    if (!conn_ || xcb_connection_has_error(conn_)) return false;
    xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(conn_));
    screen_ = it.data;
    if (!screen_) return false;
    atom_xdnd_enter_ = intern("XdndEnter");
    atom_xdnd_position_ = intern("XdndPosition");
    atom_xdnd_status_ = intern("XdndStatus");
    atom_xdnd_leave_ = intern("XdndLeave");
    atom_xdnd_drop_ = intern("XdndDrop");
    atom_xdnd_finished_ = intern("XdndFinished");
    atom_xdnd_selection_ = intern("XdndSelection");
    atom_xdnd_type_list_ = intern("XdndTypeList");
    atom_xdnd_aware_ = intern("XdndAware");
    atom_action_copy_ = intern("XdndActionCopy");
    atom_incr_ = intern("INCR");
    atom_uri_list_ = intern("text/uri-list");
    atom_utf8_ = intern("UTF8_STRING");
    atom_text_utf8_ = intern("text/plain;charset=utf-8");
    atom_clipboard_ = intern("CLIPBOARD");
    atom_clip_prop_ = intern("KUMIKOKIT_TEST_CLIP");
    return true;
  }

  xcb_atom_t atom_uri_list() const { return atom_uri_list_; }
  xcb_atom_t atom_utf8() const { return atom_utf8_; }
  xcb_atom_t atom_text_utf8() const { return atom_text_utf8_; }
  xcb_atom_t atom_action_copy() const { return atom_action_copy_; }
  xcb_atom_t intern_extra(const char* name) { return intern(name); }

  bool info_for(xcb_window_t win, int logical_width, WinInfo* out) {
    xcb_get_geometry_cookie_t gck = xcb_get_geometry(conn_, win);
    xcb_get_geometry_reply_t* geom =
        xcb_get_geometry_reply(conn_, gck, nullptr);
    xcb_translate_coordinates_cookie_t tck = xcb_translate_coordinates(
        conn_, win, screen_->root, 0, 0);
    xcb_translate_coordinates_reply_t* origin =
        xcb_translate_coordinates_reply(conn_, tck, nullptr);
    if (!geom || !origin || geom->width <= 0) {
      free(geom);
      free(origin);
      return false;
    }
    out->ox = origin->dst_x;
    out->oy = origin->dst_y;
    out->scale = static_cast<double>(geom->width) /
                 static_cast<double>(logical_width);
    if (!(out->scale > 0.0)) out->scale = 1.0;
    free(geom);
    free(origin);
    return true;
  }

  bool read_aware(xcb_window_t win, xcb_atom_t* type, uint32_t* version) {
    xcb_get_property_cookie_t ck = xcb_get_property(
        conn_, 0, win, atom_xdnd_aware_, XCB_ATOM_ANY, 0, 1);
    xcb_get_property_reply_t* reply =
        xcb_get_property_reply(conn_, ck, nullptr);
    if (!reply) return false;
    bool ok = false;
    if (reply->format == 32 &&
        xcb_get_property_value_length(reply) >= 4) {
      *type = reply->type;
      memcpy(version, xcb_get_property_value(reply), sizeof(*version));
      ok = true;
    }
    free(reply);
    return ok;
  }

  xcb_window_t start_source(const std::vector<xcb_atom_t>& types,
                            std::shared_ptr<Payload> payload) {
    xcb_window_t win = xcb_generate_id(conn_);
    xcb_create_window(conn_, XCB_COPY_FROM_PARENT, win, screen_->root, -10,
                      -10, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
                      screen_->root_visual, 0, nullptr);
    if (types.size() > 3) {
      xcb_change_property(conn_, XCB_PROP_MODE_REPLACE, win,
                          atom_xdnd_type_list_, XCB_ATOM_ATOM, 32,
                          static_cast<uint32_t>(types.size()),
                          types.data());
    }
    xcb_set_selection_owner(conn_, win, atom_xdnd_selection_,
                            XCB_CURRENT_TIME);
    active_payload_ = std::move(payload);
    xcb_flush(conn_);
    return win;
  }

  void destroy_source(xcb_window_t win) {
    xcb_destroy_window(conn_, win);
    xcb_flush(conn_);
  }

  void request_clipboard(xcb_window_t requestor) {
    clip_requestor_ = requestor;
    clip_active_ = true;
    clip_incr_ = false;
    clip_done_ = false;
    clip_data_.clear();
    clip_chunks_ = 0;
    const uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_change_window_attributes(conn_, requestor, XCB_CW_EVENT_MASK, &mask);
    xcb_convert_selection(conn_, requestor, atom_clipboard_, atom_utf8_,
                          atom_clip_prop_, XCB_CURRENT_TIME);
    xcb_flush(conn_);
  }

  bool clipboard_done() const { return clip_done_; }
  const std::string& clipboard_data() const { return clip_data_; }
  size_t clipboard_bytes() const { return clip_data_.size(); }
  int clipboard_chunks() const { return clip_chunks_; }

  void send_enter(xcb_window_t source, xcb_window_t target, uint8_t version,
                  const std::vector<xcb_atom_t>& types) {
    xcb_client_message_event_t event{};
    event.response_type = XCB_CLIENT_MESSAGE;
    event.format = 32;
    event.window = target;
    event.type = atom_xdnd_enter_;
    event.data.data32[0] = source;
    event.data.data32[1] =
        (static_cast<uint32_t>(version) << 24) |
        (types.size() > 3 ? 1u : 0u);
    for (int i = 0; i < 3; ++i)
      event.data.data32[2 + i] =
          i < static_cast<int>(types.size()) ? types[static_cast<size_t>(i)]
                                             : 0;
    xcb_send_event(conn_, 0, target, XCB_EVENT_MASK_NO_EVENT,
                   reinterpret_cast<const char*>(&event));
    xcb_flush(conn_);
  }

  void send_position(xcb_window_t source, xcb_window_t target,
                     const WinInfo& info, float local_x, float local_y) {
    const int rx =
        info.ox + static_cast<int>(std::lround(local_x * info.scale));
    const int ry =
        info.oy + static_cast<int>(std::lround(local_y * info.scale));
    const uint32_t packed =
        (static_cast<uint32_t>(static_cast<uint16_t>(
             static_cast<int16_t>(rx)))
         << 16) |
        static_cast<uint16_t>(static_cast<int16_t>(ry));
    xcb_client_message_event_t event{};
    event.response_type = XCB_CLIENT_MESSAGE;
    event.format = 32;
    event.window = target;
    event.type = atom_xdnd_position_;
    event.data.data32[0] = source;
    event.data.data32[1] = 0;
    event.data.data32[2] = packed;
    event.data.data32[3] = ++timestamp_;
    event.data.data32[4] = atom_action_copy_;
    xcb_send_event(conn_, 0, target, XCB_EVENT_MASK_NO_EVENT,
                   reinterpret_cast<const char*>(&event));
    xcb_flush(conn_);
  }

  void send_drop(xcb_window_t source, xcb_window_t target) {
    xcb_client_message_event_t event{};
    event.response_type = XCB_CLIENT_MESSAGE;
    event.format = 32;
    event.window = target;
    event.type = atom_xdnd_drop_;
    event.data.data32[0] = source;
    event.data.data32[1] = 0;
    event.data.data32[2] = ++timestamp_;
    xcb_send_event(conn_, 0, target, XCB_EVENT_MASK_NO_EVENT,
                   reinterpret_cast<const char*>(&event));
    xcb_flush(conn_);
  }

  void send_leave(xcb_window_t source, xcb_window_t target) {
    xcb_client_message_event_t event{};
    event.response_type = XCB_CLIENT_MESSAGE;
    event.format = 32;
    event.window = target;
    event.type = atom_xdnd_leave_;
    event.data.data32[0] = source;
    xcb_send_event(conn_, 0, target, XCB_EVENT_MASK_NO_EVENT,
                   reinterpret_cast<const char*>(&event));
    xcb_flush(conn_);
  }

  void pump() {
    while (xcb_generic_event_t* event = xcb_poll_for_event(conn_)) {
      const uint8_t type = event->response_type & ~0x80;
      if (type == XCB_SELECTION_REQUEST) {
        on_selection_request(
            reinterpret_cast<xcb_selection_request_event_t*>(event));
      } else if (type == XCB_SELECTION_NOTIFY) {
        on_clipboard_selection_notify(
            reinterpret_cast<xcb_selection_notify_event_t*>(event));
      } else if (type == XCB_PROPERTY_NOTIFY) {
        on_property_notify(
            reinterpret_cast<xcb_property_notify_event_t*>(event));
        on_clipboard_property_notify(
            reinterpret_cast<xcb_property_notify_event_t*>(event));
      } else if (type == XCB_CLIENT_MESSAGE) {
        on_client_message(
            reinterpret_cast<xcb_client_message_event_t*>(event));
      }
      free(event);
    }
    flush_incr();
    xcb_flush(conn_);
  }

  bool last_status(xcb_window_t source, StatusMsg* out) const {
    for (auto it = statuses_.rbegin(); it != statuses_.rend(); ++it) {
      if (it->source == source) {
        *out = *it;
        return true;
      }
    }
    return false;
  }

  bool last_finished(xcb_window_t source, FinishedMsg* out) const {
    for (auto it = finished_.rbegin(); it != finished_.rend(); ++it) {
      if (it->source == source) {
        *out = *it;
        return true;
      }
    }
    return false;
  }

  int selection_requests() const { return selection_requests_; }
  int chunks_sent() const { return chunks_sent_; }

 private:
  struct IncrState {
    xcb_window_t requestor = 0;
    xcb_atom_t property = XCB_ATOM_NONE;
    xcb_atom_t type = XCB_ATOM_NONE;
    std::shared_ptr<Payload> payload;
    size_t index = 0;
    bool ready = false;
    std::chrono::steady_clock::time_point last_sent{};
  };

  xcb_atom_t intern(const char* name) {
    xcb_intern_atom_cookie_t ck =
        xcb_intern_atom(conn_, 0, static_cast<uint16_t>(strlen(name)), name);
    xcb_intern_atom_reply_t* reply =
        xcb_intern_atom_reply(conn_, ck, nullptr);
    const xcb_atom_t atom = reply ? reply->atom : XCB_ATOM_NONE;
    free(reply);
    return atom;
  }

  void send_selection_notify(const xcb_selection_request_event_t* req,
                             xcb_atom_t property) {
    xcb_selection_notify_event_t notify{};
    notify.response_type = XCB_SELECTION_NOTIFY;
    notify.requestor = req->requestor;
    notify.selection = req->selection;
    notify.target = req->target;
    notify.time = req->time;
    notify.property = property;
    xcb_send_event(conn_, 0, req->requestor, XCB_EVENT_MASK_NO_EVENT,
                   reinterpret_cast<const char*>(&notify));
  }

  void on_selection_request(xcb_selection_request_event_t* req) {
    ++selection_requests_;
    auto payload = active_payload_;
    if (!payload || req->selection != atom_xdnd_selection_ ||
        req->property == XCB_ATOM_NONE) {
      send_selection_notify(req, XCB_ATOM_NONE);
      xcb_flush(conn_);
      return;
    }
    if (payload->mode == SourceMode::kNever) return;
    if (payload->mode == SourceMode::kRefuse) {
      send_selection_notify(req, XCB_ATOM_NONE);
      xcb_flush(conn_);
      return;
    }
    if (payload->mode == SourceMode::kNormal) {
      const char* data = payload->data.empty() ? "" : payload->data.data();
      xcb_change_property(conn_, XCB_PROP_MODE_REPLACE, req->requestor,
                          req->property, req->target, 8,
                          static_cast<uint32_t>(payload->data.size()), data);
      send_selection_notify(req, req->property);
      xcb_flush(conn_);
      return;
    }
    uint32_t hint = payload->huge_hint;
    if (payload->mode == SourceMode::kIncr) {
      if (!payload->chunks.empty()) {
        size_t total = 0;
        for (const std::string& chunk : payload->chunks) total += chunk.size();
        hint = static_cast<uint32_t>(total);
      } else {
        hint = static_cast<uint32_t>(payload->data.size());
      }
    }
    xcb_change_property(conn_, XCB_PROP_MODE_REPLACE, req->requestor,
                        req->property, atom_incr_, 32, 1, &hint);
    const uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_change_window_attributes(conn_, req->requestor, XCB_CW_EVENT_MASK,
                                 &mask);
    send_selection_notify(req, req->property);
    if (payload->mode == SourceMode::kIncr) {
      IncrState state;
      state.requestor = req->requestor;
      state.property = req->property;
      state.type = req->target;
      state.payload = payload;
      state.last_sent = std::chrono::steady_clock::now();
      incr_states_.push_back(std::move(state));
    }
    xcb_flush(conn_);
  }

  void on_property_notify(xcb_property_notify_event_t* event) {
    if (event->state != XCB_PROPERTY_DELETE) return;
    for (IncrState& state : incr_states_) {
      if (state.requestor == event->window &&
          state.property == event->atom) {
        state.ready = true;
        break;
      }
    }
  }

  bool read_clipboard_property(bool* incr, std::string* out) {
    *incr = false;
    out->clear();
    xcb_get_property_cookie_t ck = xcb_get_property(
        conn_, 1, clip_requestor_, atom_clip_prop_, XCB_ATOM_ANY, 0,
        1 << 20);
    xcb_get_property_reply_t* reply =
        xcb_get_property_reply(conn_, ck, nullptr);
    if (!reply) return false;
    bool ok = false;
    if (reply->type == atom_incr_ && reply->format == 32) {
      *incr = true;
      ok = true;
    } else if (reply->type != XCB_ATOM_NONE) {
      const int length = xcb_get_property_value_length(reply);
      if (length > 0)
        out->assign(static_cast<const char*>(xcb_get_property_value(reply)),
                    static_cast<size_t>(length));
      ok = true;
    }
    free(reply);
    return ok;
  }

  void on_clipboard_selection_notify(xcb_selection_notify_event_t* event) {
    if (!clip_active_ || event->requestor != clip_requestor_ ||
        event->selection != atom_clipboard_)
      return;
    if (event->property == XCB_ATOM_NONE) {
      clip_done_ = true;
      clip_active_ = false;
      return;
    }
    bool incr = false;
    std::string data;
    if (!read_clipboard_property(&incr, &data)) {
      clip_done_ = true;
      clip_active_ = false;
      return;
    }
    if (incr) {
      clip_incr_ = true;
      return;
    }
    clip_data_ += data;
    ++clip_chunks_;
    clip_done_ = true;
    clip_active_ = false;
  }

  void on_clipboard_property_notify(xcb_property_notify_event_t* event) {
    if (!clip_active_ || !clip_incr_ ||
        event->window != clip_requestor_ ||
        event->atom != atom_clip_prop_ ||
        event->state != XCB_PROPERTY_NEW_VALUE)
      return;
    bool incr = false;
    std::string data;
    if (!read_clipboard_property(&incr, &data)) {
      clip_done_ = true;
      clip_active_ = false;
      return;
    }
    if (incr) return;
    if (data.empty()) {
      clip_done_ = true;
      clip_active_ = false;
      return;
    }
    clip_data_ += data;
    ++clip_chunks_;
  }

  void flush_incr() {
    const auto now = std::chrono::steady_clock::now();
    size_t i = 0;
    while (i < incr_states_.size()) {
      IncrState& state = incr_states_[i];
      if (!state.ready) {
        ++i;
        continue;
      }
      const auto delay =
          std::chrono::milliseconds(state.payload->delay_ms);
      if (delay.count() > 0 && state.last_sent + delay > now) {
        ++i;
        continue;
      }
      std::string chunk;
      bool has_chunk = false;
      if (!state.payload->chunks.empty()) {
        if (state.index < state.payload->chunks.size()) {
          chunk = state.payload->chunks[state.index++];
          has_chunk = true;
        }
      } else {
        const size_t offset = state.index * 1024;
        if (offset < state.payload->data.size()) {
          chunk = state.payload->data.substr(offset, 1024);
          ++state.index;
          has_chunk = true;
        }
      }
      if (has_chunk) {
        xcb_change_property(conn_, XCB_PROP_MODE_REPLACE, state.requestor,
                            state.property, state.type, 8,
                            static_cast<uint32_t>(chunk.size()),
                            chunk.empty() ? "" : chunk.data());
        state.ready = false;
        state.last_sent = now;
        ++chunks_sent_;
        ++i;
      } else {
        xcb_change_property(conn_, XCB_PROP_MODE_REPLACE, state.requestor,
                            state.property, state.type, 8, 0, "");
        incr_states_.erase(incr_states_.begin() +
                           static_cast<std::ptrdiff_t>(i));
      }
    }
  }

  void on_client_message(xcb_client_message_event_t* event) {
    if (event->type == atom_xdnd_status_) {
      StatusMsg status;
      status.source = event->window;
      status.target = event->data.data32[0];
      status.flags = event->data.data32[1];
      status.rect_xy = event->data.data32[2];
      status.rect_wh = event->data.data32[3];
      status.action = event->data.data32[4];
      statuses_.push_back(status);
    } else if (event->type == atom_xdnd_finished_) {
      FinishedMsg finished;
      finished.source = event->window;
      finished.target = event->data.data32[0];
      finished.flags = event->data.data32[1];
      finished.action = event->data.data32[2];
      finished_.push_back(finished);
    }
  }

  xcb_connection_t* conn_ = nullptr;
  xcb_screen_t* screen_ = nullptr;
  xcb_atom_t atom_xdnd_enter_ = XCB_ATOM_NONE;
  xcb_atom_t atom_xdnd_position_ = XCB_ATOM_NONE;
  xcb_atom_t atom_xdnd_status_ = XCB_ATOM_NONE;
  xcb_atom_t atom_xdnd_leave_ = XCB_ATOM_NONE;
  xcb_atom_t atom_xdnd_drop_ = XCB_ATOM_NONE;
  xcb_atom_t atom_xdnd_finished_ = XCB_ATOM_NONE;
  xcb_atom_t atom_xdnd_selection_ = XCB_ATOM_NONE;
  xcb_atom_t atom_xdnd_type_list_ = XCB_ATOM_NONE;
  xcb_atom_t atom_xdnd_aware_ = XCB_ATOM_NONE;
  xcb_atom_t atom_action_copy_ = XCB_ATOM_NONE;
  xcb_atom_t atom_incr_ = XCB_ATOM_NONE;
  xcb_atom_t atom_uri_list_ = XCB_ATOM_NONE;
  xcb_atom_t atom_utf8_ = XCB_ATOM_NONE;
  xcb_atom_t atom_text_utf8_ = XCB_ATOM_NONE;
  xcb_atom_t atom_clipboard_ = XCB_ATOM_NONE;
  xcb_atom_t atom_clip_prop_ = XCB_ATOM_NONE;
  std::shared_ptr<Payload> active_payload_;
  std::vector<IncrState> incr_states_;
  std::vector<StatusMsg> statuses_;
  std::vector<FinishedMsg> finished_;
  int selection_requests_ = 0;
  int chunks_sent_ = 0;
  uint32_t timestamp_ = 1000;
  xcb_window_t clip_requestor_ = 0;
  bool clip_active_ = false;
  bool clip_incr_ = false;
  bool clip_done_ = false;
  std::string clip_data_;
  int clip_chunks_ = 0;
};

struct Phase {
  std::string name;
  std::function<void()> begin;
  std::function<bool()> ready;
  int timeout_ms = 3000;
};

class Runner {
 public:
  explicit Runner(std::vector<Phase> phases, std::function<void()> poll)
      : phases_(std::move(phases)), poll_(std::move(poll)) {}

  void attach() {
    timer_ = set_timer(
        std::chrono::milliseconds(10), [this] { tick(); }, true);
  }

  void tick() {
    if (finished_) return;
    if (poll_) poll_();
    if (!active_) {
      if (next_ >= phases_.size()) {
        finished_ = true;
        if (timer_) cancel_timer(timer_);
        printf(g_failures ? "FAIL: %d failure(s)\n" : "PASS: xcb_drop_test\n",
               g_failures);
        fflush(stdout);
        std::_Exit(g_failures ? 1 : 0);
      }
      active_ = &phases_[next_++];
      started_ = std::chrono::steady_clock::now();
      g_phase_start = started_;
      g_phase_ticks = 0;
      if (active_->begin) active_->begin();
      return;
    }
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

 private:
  std::vector<Phase> phases_;
  std::function<void()> poll_;
  size_t next_ = 0;
  const Phase* active_ = nullptr;
  std::chrono::steady_clock::time_point started_{};
  TimerId timer_ = 0;
  bool finished_ = false;
};

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  using namespace kumiko;

  WindowDesc keeper_desc;
  keeper_desc.title = "kk xcb drop keeper";
  keeper_desc.width = 200;
  keeper_desc.height = 120;
  auto keeper = Widget::create(keeper_desc);
  if (!keeper) {
    printf("no display, skipped\n");
    return 77;
  }
  keeper->show();

  WindowDesc main_desc;
  main_desc.title = "kk xcb drop main";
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

  Source source;
  if (!source.init()) {
    printf("no X connection, skipped\n");
    return 77;
  }
  xcb_window_t keeper_xid =
      static_cast<xcb_window_t>(keeper->window()->native_handle());
  xcb_window_t main_xid =
      static_cast<xcb_window_t>(main_widget->window()->native_handle());
  WinInfo main_info;
  WinInfo keeper_info;
  WinInfo temp_info;
  WinInfo raw_info;

  xcb_atom_t dummy1 = source.intern_extra("application/x-kk-1");
  xcb_atom_t dummy2 = source.intern_extra("application/x-kk-2");
  xcb_atom_t dummy3 = source.intern_extra("application/x-kk-3");
  std::vector<xcb_atom_t> files_types = {
      dummy1, dummy2, dummy3, source.atom_uri_list(),
      source.atom_utf8(), source.atom_text_utf8()};
  std::vector<xcb_atom_t> file3_types = {
      dummy1, source.atom_text_utf8(), source.atom_uri_list()};
  std::vector<xcb_atom_t> text3_types = {
      dummy1, source.atom_text_utf8(), source.atom_utf8()};
  std::vector<xcb_atom_t> text1_types = {source.atom_text_utf8()};

  xcb_window_t files_source = 0;
  xcb_window_t text_source = 0;
  xcb_window_t incr_source = 0;
  xcb_window_t slow_source = 0;
  xcb_window_t gap_source = 0;
  xcb_window_t refuse_source = 0;
  xcb_window_t empty_source = 0;
  xcb_window_t cap_source = 0;
  xcb_window_t never_source = 0;
  xcb_window_t temp_source = 0;
  xcb_window_t first_source = 0;
  xcb_window_t second_source = 0;
  xcb_window_t destroy_source_id = 0;
  xcb_window_t mask_source1 = 0;
  xcb_window_t mask_source2 = 0;
  std::string big_clipboard;
  xcb_window_t raw_source = 0;
  int requests_before = 0;
  int chunks_before = 0;
  std::unique_ptr<Widget> temp;
  DropView* temp_view = nullptr;
  xcb_window_t temp_xid = 0;
  RawDelegate raw_delegate;
  std::unique_ptr<Window> raw;
  xcb_window_t raw_xid = 0;

  std::vector<Phase> phases;
  phases.push_back({"startup and aware", {}, [&] {
                      if (g_phase_ticks < 15) return false;
                      WinInfo mi;
                      WinInfo ki;
                      if (!source.info_for(main_xid, 360, &mi) ||
                          !source.info_for(keeper_xid, 200, &ki))
                        return false;
                      xcb_atom_t type = XCB_ATOM_NONE;
                      uint32_t version = 0;
                      if (!source.read_aware(main_xid, &type, &version) ||
                          !source.read_aware(keeper_xid, &type, &version))
                        return false;
                      if (type != XCB_ATOM_ATOM || version != 5) {
                        fail("XdndAware type or version");
                        return true;
                      }
                      main_info = mi;
                      keeper_info = ki;
                      return true;
                    },
                    3000});

  // 1. v5 source with >3 types (XdndTypeList): enter, move, status with
  // empty rectangle and copy action, drop, Finished success.
  phases.push_back({"v5 enter", [&] {
                      log.clear();
                      a->accept = DropKind::Files;
                      auto payload = std::make_shared<Payload>();
                      payload->data =
                          "# comment\r\nfile:///tmp/one%20two\r\n"
                          "file://localhost/tmp/caf%C3%A9\r\n"
                          "https://example.test/x\r\n"
                          "file:///tmp/bad%zz\r\n";
                      files_source = source.start_source(files_types, payload);
                      source.send_enter(files_source, main_xid, 5,
                                        files_types);
                      source.send_position(files_source, main_xid, main_info,
                                           10 + 5, 20 + 7);
                    },
                    [&] {
                      if (log.size() != 1) return false;
                      StatusMsg status;
                      if (!source.last_status(files_source, &status))
                        return false;
                      return event_at(log[0], "enter", 5, 7) &&
                             log[0].files && log[0].text &&
                             (status.flags & 1u) != 0 &&
                             status.rect_xy == 0 && status.rect_wh == 0 &&
                             status.target == main_xid &&
                             status.action == source.atom_action_copy();
                    }});
  phases.push_back({"v5 move", [&] {
                      source.send_position(files_source, main_xid, main_info,
                                           10 + 8, 20 + 9);
                    },
                    [&] {
                      if (log.size() != 2) return false;
                      StatusMsg status;
                      if (!source.last_status(files_source, &status))
                        return false;
                      return event_at(log[1], "move", 8, 9) &&
                             (status.flags & 1u) != 0 &&
                             status.rect_xy == 0 && status.rect_wh == 0 &&
                             status.action == source.atom_action_copy();
                    }});
  phases.push_back({"v5 drop", [&] {
                      requests_before = source.selection_requests();
                      source.send_drop(files_source, main_xid);
                    },
                    [&] {
                      if (log.size() < 3 || log.back().action != "drop")
                        return false;
                      FinishedMsg finished;
                      if (!source.last_finished(files_source, &finished))
                        return false;
                      return source.selection_requests() > requests_before &&
                             (finished.flags & 1u) != 0 &&
                             finished.action == source.atom_action_copy() &&
                             finished.target == main_xid &&
                             sequence(log) == "enter,move,drop" &&
                             log.back().kind == DropKind::Files &&
                             event_at(log.back(), "drop", 8, 9) &&
                             log.back().dropped_files ==
                                 std::vector<std::string>(
                                     {"/tmp/one two", "/tmp/caf\xC3\xA9"});
                    }});

  // 2. v3 source (no type list): UTF8_STRING is preferred for text and
  // invalid UTF-8 is replaced by U+FFFD.
  phases.push_back({"v3 text enter", [&] {
                      log.clear();
                      a->accept = DropKind::Text;
                      auto payload = std::make_shared<Payload>();
                      payload->data = std::string("hi\xFF") + "there";
                      text_source =
                          source.start_source(text3_types, payload);
                      source.send_enter(text_source, main_xid, 3,
                                        text3_types);
                      source.send_position(text_source, main_xid, main_info,
                                           10 + 2, 20 + 3);
                    },
                    [&] {
                      if (log.size() != 1) return false;
                      StatusMsg status;
                      if (!source.last_status(text_source, &status))
                        return false;
                      return event_at(log[0], "enter", 2, 3) &&
                             !log[0].files && log[0].text &&
                             (status.flags & 1u) != 0 &&
                             status.rect_xy == 0 && status.rect_wh == 0 &&
                             status.action == source.atom_action_copy();
                    }});
  phases.push_back({"v3 text drop", [&] {
                      requests_before = source.selection_requests();
                      source.send_drop(text_source, main_xid);
                    },
                    [&] {
                      if (log.size() < 2 || log.back().action != "drop")
                        return false;
                      FinishedMsg finished;
                      if (!source.last_finished(text_source, &finished))
                        return false;
                      return source.selection_requests() > requests_before &&
                             (finished.flags & 1u) != 0 &&
                             finished.action == source.atom_action_copy() &&
                             sequence(log) == "enter,drop" &&
                             log.back().kind == DropKind::Text &&
                             event_at(log.back(), "drop", 2, 3) &&
                             log.back().dropped_text ==
                                 std::string("hi\xEF\xBF\xBD") + "there";
                    }});

  // 3. v4 source with INCR selection transfer across chunks.
  phases.push_back({"v4 incr enter", [&] {
                      log.clear();
                      a->accept = DropKind::Files;
                      chunks_before = source.chunks_sent();
                      auto payload = std::make_shared<Payload>();
                      payload->mode = SourceMode::kIncr;
                      payload->chunks = {
                          "# comment\r\nfile:///tmp/one%20two\r\n",
                          "file:///tmp/caf%C3%A9\r\n"
                          "file:///tmp/bad%zz\r\n"};
                      incr_source =
                          source.start_source(file3_types, payload);
                      source.send_enter(incr_source, main_xid, 4,
                                        file3_types);
                      source.send_position(incr_source, main_xid, main_info,
                                           10 + 5, 20 + 7);
                    },
                    [&] {
                      if (log.size() != 1) return false;
                      StatusMsg status;
                      if (!source.last_status(incr_source, &status))
                        return false;
                      return event_at(log[0], "enter", 5, 7) &&
                             (status.flags & 1u) != 0 &&
                             status.rect_xy == 0 && status.rect_wh == 0 &&
                             status.action == source.atom_action_copy();
                    }});
  phases.push_back({"v4 incr drop", [&] {
                      source.send_drop(incr_source, main_xid);
                    },
                    [&] {
                      if (log.size() < 2 || log.back().action != "drop")
                        return false;
                      FinishedMsg finished;
                      if (!source.last_finished(incr_source, &finished))
                        return false;
                      return source.chunks_sent() >= chunks_before + 2 &&
                             (finished.flags & 1u) != 0 &&
                             finished.action == source.atom_action_copy() &&
                             sequence(log) == "enter,drop" &&
                             log.back().kind == DropKind::Files &&
                             log.back().dropped_files ==
                                 std::vector<std::string>(
                                     {"/tmp/one two", "/tmp/caf\xC3\xA9"});
                    }});

  // 4. Slow INCR progress resets the 5 s deadline (4 chunks * 1400 ms).
  phases.push_back({"slow incr enter", [&] {
                      log.clear();
                      a->accept = DropKind::Files;
                      auto payload = std::make_shared<Payload>();
                      payload->mode = SourceMode::kIncr;
                      payload->chunks = {"file:///", "tmp/slow", "-progr",
                                         "ess\r\n"};
                      payload->delay_ms = 1400;
                      slow_source =
                          source.start_source(file3_types, payload);
                      source.send_enter(slow_source, main_xid, 4,
                                        file3_types);
                      source.send_position(slow_source, main_xid, main_info,
                                           10 + 5, 20 + 7);
                    },
                    [&] {
                      if (log.size() != 1) return false;
                      StatusMsg status;
                      if (!source.last_status(slow_source, &status))
                        return false;
                      return (status.flags & 1u) != 0 && status.rect_xy == 0 &&
                             status.rect_wh == 0;
                    }});
  phases.push_back({"slow incr drop", [&] {
                      source.send_drop(slow_source, main_xid);
                    },
                    [&] {
                      if (log.size() < 2 || log.back().action != "drop")
                        return false;
                      FinishedMsg finished;
                      if (!source.last_finished(slow_source, &finished))
                        return false;
                      return (finished.flags & 1u) != 0 &&
                             sequence(log) == "enter,drop" &&
                             log.back().dropped_files ==
                                 std::vector<std::string>(
                                     {"/tmp/slow-progress"}) &&
                             phase_elapsed_ms() > 5000 &&
                             g_phase_ticks > 100;
                    },
                    10000});

  // 5. A position outside any accepting view gets a rejection status with
  // an empty rectangle and makes the old target leave.
  phases.push_back({"gap enter", [&] {
                      log.clear();
                      a->accept = DropKind::Files;
                      auto payload = std::make_shared<Payload>();
                      payload->data = "file:///tmp/a\r\n";
                      gap_source =
                          source.start_source(file3_types, payload);
                      source.send_enter(gap_source, main_xid, 4, file3_types);
                      source.send_position(gap_source, main_xid, main_info,
                                           10 + 5, 20 + 7);
                    },
                    [&] {
                      if (log.size() != 1) return false;
                      StatusMsg status;
                      if (!source.last_status(gap_source, &status))
                        return false;
                      return (status.flags & 1u) != 0;
                    }});
  phases.push_back({"gap reject position", [&] {
                      source.send_position(gap_source, main_xid, main_info,
                                           170, 100);
                    },
                    [&] {
                      if (sequence(log) != "enter,leave") return false;
                      StatusMsg status;
                      if (!source.last_status(gap_source, &status))
                        return false;
                      return (status.flags & 1u) == 0 &&
                             status.rect_xy == 0 && status.rect_wh == 0 &&
                             status.action == 0 &&
                             status.target == main_xid;
                    }});
  phases.push_back({"gap leave", [&] {
                      source.send_leave(gap_source, main_xid);
                    },
                    [&] { return g_phase_ticks >= 3; }});

  // 6. Refused selection: leave and Finished failure.
  phases.push_back({"refuse enter", [&] {
                      log.clear();
                      a->accept = DropKind::Files;
                      auto payload = std::make_shared<Payload>();
                      payload->mode = SourceMode::kRefuse;
                      payload->data = "file:///tmp/never\r\n";
                      refuse_source =
                          source.start_source(file3_types, payload);
                      source.send_enter(refuse_source, main_xid, 4,
                                        file3_types);
                      source.send_position(refuse_source, main_xid, main_info,
                                           10 + 5, 20 + 7);
                    },
                    [&] {
                      if (log.size() != 1) return false;
                      StatusMsg status;
                      if (!source.last_status(refuse_source, &status))
                        return false;
                      return (status.flags & 1u) != 0;
                    }});
  phases.push_back({"refuse drop", [&] {
                      source.send_drop(refuse_source, main_xid);
                    },
                    [&] {
                      if (sequence(log) != "enter,leave") return false;
                      FinishedMsg finished;
                      if (!source.last_finished(refuse_source, &finished))
                        return false;
                      return finished.flags == 0 && finished.action == 0 &&
                             finished.target == main_xid;
                    }});

  // 7. Empty file URI list: leave and Finished failure.
  phases.push_back({"empty files enter", [&] {
                      log.clear();
                      a->accept = DropKind::Files;
                      auto payload = std::make_shared<Payload>();
                      payload->data =
                          "# only comment\r\nfile://remote.invalid/x\r\n";
                      empty_source =
                          source.start_source(file3_types, payload);
                      source.send_enter(empty_source, main_xid, 4,
                                        file3_types);
                      source.send_position(empty_source, main_xid, main_info,
                                           10 + 5, 20 + 7);
                    },
                    [&] {
                      if (log.size() != 1) return false;
                      StatusMsg status;
                      if (!source.last_status(empty_source, &status))
                        return false;
                      return (status.flags & 1u) != 0;
                    }});
  phases.push_back({"empty files drop", [&] {
                      source.send_drop(empty_source, main_xid);
                    },
                    [&] {
                      if (sequence(log) != "enter,leave") return false;
                      FinishedMsg finished;
                      if (!source.last_finished(empty_source, &finished))
                        return false;
                      return finished.flags == 0 && finished.action == 0;
                    }});

  // 8. An INCR size hint above 64 MiB fails with leave and no drop.
  phases.push_back({"cap enter", [&] {
                      log.clear();
                      a->accept = DropKind::Files;
                      auto payload = std::make_shared<Payload>();
                      payload->mode = SourceMode::kIncrHugeHint;
                      payload->huge_hint =
                          64u * 1024u * 1024u + 1u;
                      cap_source =
                          source.start_source(file3_types, payload);
                      source.send_enter(cap_source, main_xid, 4,
                                        file3_types);
                      source.send_position(cap_source, main_xid, main_info,
                                           10 + 5, 20 + 7);
                    },
                    [&] {
                      if (log.size() != 1) return false;
                      StatusMsg status;
                      if (!source.last_status(cap_source, &status))
                        return false;
                      return (status.flags & 1u) != 0;
                    }});
  phases.push_back({"cap drop", [&] {
                      source.send_drop(cap_source, main_xid);
                    },
                    [&] {
                      if (sequence(log) != "enter,leave") return false;
                      FinishedMsg finished;
                      if (!source.last_finished(cap_source, &finished))
                        return false;
                      return finished.flags == 0 && finished.action == 0;
                    }});

  // 9. A source that never answers the selection request times out after
  // the 5 s deadline; the X event loop keeps ticking meanwhile.
  phases.push_back({"timeout enter", [&] {
                      log.clear();
                      a->accept = DropKind::Text;
                      auto payload = std::make_shared<Payload>();
                      payload->mode = SourceMode::kNever;
                      payload->data = "never";
                      never_source =
                          source.start_source(text1_types, payload);
                      source.send_enter(never_source, main_xid, 4,
                                        text1_types);
                      source.send_position(never_source, main_xid, main_info,
                                           10 + 5, 20 + 7);
                    },
                    [&] {
                      if (log.size() != 1) return false;
                      StatusMsg status;
                      if (!source.last_status(never_source, &status))
                        return false;
                      return (status.flags & 1u) != 0;
                    }});
  phases.push_back({"timeout drop", [&] {
                      requests_before = source.selection_requests();
                      source.send_drop(never_source, main_xid);
                    },
                    [&] {
                      if (source.selection_requests() <= requests_before)
                        return false;
                      if (sequence(log) != "enter,leave") return false;
                      FinishedMsg finished;
                      if (!source.last_finished(never_source, &finished))
                        return false;
                      return finished.flags == 0 && finished.action == 0 &&
                             phase_elapsed_ms() >= 4800 &&
                             g_phase_ticks > 100;
                    },
                    9000});

  // 10. Closing the target window while a read is pending gets no callback
  // and ends the read cleanly.
  phases.push_back({"temp window shown", [&] {
                      WindowDesc temp_desc;
                      temp_desc.title = "kk xcb drop temp";
                      temp_desc.width = 240;
                      temp_desc.height = 160;
                      temp = Widget::create(temp_desc);
                      if (!temp) return;
                      temp_view = temp->root().add_child(
                          std::make_unique<DropView>(DropKind::Files,
                                                     &temp_log));
                      temp_view->set_bounds({0, 0, 240, 160});
                      temp->show();
                      temp_xid = static_cast<xcb_window_t>(
                          temp->window()->native_handle());
                    },
                    [&] {
                      return temp && g_phase_ticks > 15 &&
                             source.info_for(temp_xid, 240, &temp_info);
                    }});
  phases.push_back({"temp enter", [&] {
                      temp_log.clear();
                      a->accept = DropKind::Files;
                      auto payload = std::make_shared<Payload>();
                      payload->mode = SourceMode::kNever;
                      payload->data = "file:///tmp/closing\r\n";
                      temp_source =
                          source.start_source(file3_types, payload);
                      source.send_enter(temp_source, temp_xid, 4,
                                        file3_types);
                      source.send_position(temp_source, temp_xid, temp_info,
                                           50, 60);
                    },
                    [&] {
                      if (temp_log.size() != 1) return false;
                      StatusMsg status;
                      if (!source.last_status(temp_source, &status))
                        return false;
                      return (status.flags & 1u) != 0 &&
                             status.target == temp_xid &&
                             event_at(temp_log[0], "enter", 50, 60);
                    }});
  phases.push_back({"temp drop then close", [&] {
                      requests_before = source.selection_requests();
                      source.send_drop(temp_source, temp_xid);
                    },
                    [&] {
                      if (source.selection_requests() <= requests_before)
                        return false;
                      temp.reset();
                      return true;
                    }});
  phases.push_back({"temp close settled", [&] {},
                    [&] {
                      FinishedMsg finished;
                      if (!source.last_finished(temp_source, &finished))
                        return false;
                      return finished.flags == 0 &&
                             sequence(temp_log) == "enter";
                    }});

  // 11. Concurrent drops: first slow INCR read stays pending while a second
  // drag completes on another view.
  phases.push_back({"parallel first enter", [&] {
                      log.clear();
                      a->accept = DropKind::Files;
                      b->accept = DropKind::Text;
                      auto payload = std::make_shared<Payload>();
                      payload->mode = SourceMode::kIncr;
                      payload->chunks = {"file:///tmp/", "first\r\n"};
                      payload->delay_ms = 1200;
                      first_source =
                          source.start_source(file3_types, payload);
                      source.send_enter(first_source, main_xid, 4,
                                        file3_types);
                      source.send_position(first_source, main_xid, main_info,
                                           10 + 5, 20 + 7);
                    },
                    [&] {
                      if (log.size() != 1) return false;
                      StatusMsg status;
                      if (!source.last_status(first_source, &status))
                        return false;
                      return (status.flags & 1u) != 0;
                    }});
  phases.push_back({"parallel first drop", [&] {
                      requests_before = source.selection_requests();
                      source.send_drop(first_source, main_xid);
                    },
                    [&] {
                      return source.selection_requests() > requests_before &&
                             sequence(log) == "enter";
                    }});
  phases.push_back({"parallel second enter", [&] {
                      auto payload = std::make_shared<Payload>();
                      payload->data = "second";
                      second_source =
                          source.start_source(text1_types, payload);
                      source.send_enter(second_source, main_xid, 4,
                                        text1_types);
                      source.send_position(second_source, main_xid, main_info,
                                           180 + 15, 20 + 27);
                    },
                    [&] {
                      if (log.size() != 2) return false;
                      StatusMsg status;
                      if (!source.last_status(second_source, &status))
                        return false;
                      return event_at(log[1], "enter", 15, 27) &&
                             !log[1].files && log[1].text &&
                             (status.flags & 1u) != 0;
                    }});
  phases.push_back({"parallel second drop", [&] {
                      source.send_drop(second_source, main_xid);
                    },
                    [&] {
                      if (log.size() < 3 || log.back().action != "drop")
                        return false;
                      FinishedMsg finished;
                      if (!source.last_finished(second_source, &finished))
                        return false;
                      return (finished.flags & 1u) != 0 &&
                             sequence(log) == "enter,enter,drop" &&
                             log.back().kind == DropKind::Text &&
                             event_at(log.back(), "drop", 15, 27) &&
                             log.back().dropped_text == "second";
                    }});
  phases.push_back({"parallel first completes", [&] {},
                    [&] {
                      if (log.size() < 4 || log.back().action != "drop")
                        return false;
                      FinishedMsg finished;
                      if (!source.last_finished(first_source, &finished))
                        return false;
                      return (finished.flags & 1u) != 0 &&
                             sequence(log) == "enter,enter,drop,drop" &&
                             log.back().kind == DropKind::Files &&
                             event_at(log.back(), "drop", 5, 7) &&
                             log.back().dropped_files ==
                                 std::vector<std::string>(
                                     {"/tmp/first"});
                    },
                    5000});

  // 12. Destroying the source window while a read is pending treats it as a
  // leave and ends the read cleanly.
  phases.push_back({"destroy source enter", [&] {
                      log.clear();
                      a->accept = DropKind::Files;
                      auto payload = std::make_shared<Payload>();
                      payload->mode = SourceMode::kNever;
                      payload->data = "file:///tmp/gone\r\n";
                      destroy_source_id =
                          source.start_source(file3_types, payload);
                      source.send_enter(destroy_source_id, main_xid, 4,
                                        file3_types);
                      source.send_position(destroy_source_id, main_xid,
                                           main_info, 10 + 5, 20 + 7);
                    },
                    [&] {
                      if (log.size() != 1) return false;
                      StatusMsg status;
                      if (!source.last_status(destroy_source_id, &status))
                        return false;
                      return (status.flags & 1u) != 0;
                    }});
  phases.push_back({"destroy source pending", [&] {
                      requests_before = source.selection_requests();
                      source.send_drop(destroy_source_id, main_xid);
                    },
                    [&] {
                      if (source.selection_requests() <= requests_before)
                        return false;
                      source.destroy_source(destroy_source_id);
                      return true;
                    }});
  phases.push_back({"destroy source settled", [&] {},
                    [&] { return sequence(log) == "enter,leave"; }});

  // 13. One client event mask serves an INCR clipboard transfer and a drag
  // source at the same time. Ending the drag mid-transfer must not stop the
  // transfer; ending the transfer during a drag must not hide source
  // destruction.
  phases.push_back({"mask drag enter", [&] {
                      log.clear();
                      a->accept = DropKind::Files;
                      big_clipboard.assign(600 * 1024, 'x');
                      Clipboard::instance().set_text(big_clipboard);
                      auto payload = std::make_shared<Payload>();
                      payload->data = "file:///tmp/mask-one\r\n";
                      mask_source1 =
                          source.start_source(file3_types, payload);
                      source.send_enter(mask_source1, main_xid, 4,
                                        file3_types);
                      source.send_position(mask_source1, main_xid, main_info,
                                           10 + 5, 20 + 7);
                    },
                    [&] {
                      if (log.size() != 1) return false;
                      StatusMsg status;
                      if (!source.last_status(mask_source1, &status))
                        return false;
                      return (status.flags & 1u) != 0 &&
                             event_at(log[0], "enter", 5, 7);
                    }});
  phases.push_back({"mask clipboard starts", [&] {
                      source.request_clipboard(mask_source1);
                    },
                    [&] {
                      return source.clipboard_bytes() > 0 &&
                             !source.clipboard_done();
                    }});
  phases.push_back({"mask drag ends mid transfer", [&] {
                      source.send_leave(mask_source1, main_xid);
                    },
                    [&] {
                      if (sequence(log) != "enter,leave") return false;
                      if (!source.clipboard_done()) return false;
                      if (source.clipboard_data() != big_clipboard) {
                        fail("clipboard INCR lost data after drag leave");
                        return true;
                      }
                      return source.clipboard_chunks() >= 2;
                    },
                    4000});
  phases.push_back({"mask second drag enter", [&] {
                      log.clear();
                      a->accept = DropKind::Files;
                      auto payload = std::make_shared<Payload>();
                      payload->data = "file:///tmp/mask-two\r\n";
                      mask_source2 =
                          source.start_source(file3_types, payload);
                      source.send_enter(mask_source2, main_xid, 4,
                                        file3_types);
                      source.send_position(mask_source2, main_xid, main_info,
                                           10 + 5, 20 + 7);
                    },
                    [&] {
                      if (log.size() != 1) return false;
                      StatusMsg status;
                      if (!source.last_status(mask_source2, &status))
                        return false;
                      return (status.flags & 1u) != 0 &&
                             event_at(log[0], "enter", 5, 7);
                    }});
  phases.push_back({"mask transfer ends during drag", [&] {
                      source.request_clipboard(mask_source2);
                    },
                    [&] {
                      if (!source.clipboard_done()) return false;
                      if (source.clipboard_data() != big_clipboard) {
                        fail("clipboard INCR lost data during drag");
                        return true;
                      }
                      return sequence(log) == "enter";
                    },
                    4000});
  phases.push_back({"mask source destroys during drag", [&] {
                      source.destroy_source(mask_source2);
                    },
                    [&] { return sequence(log) == "enter,leave"; },
                    2000});

  // 14. Raw WindowDelegate target without a Widget host.
  phases.push_back({"raw window shown", [&] {
                      WindowDesc raw_desc;
                      raw_desc.title = "kk xcb drop raw";
                      raw_desc.width = 240;
                      raw_desc.height = 160;
                      raw = Window::create(raw_desc, raw_delegate);
                      if (raw) raw->show();
                      if (raw)
                        raw_xid = static_cast<xcb_window_t>(
                            raw->native_handle());
                    },
                    [&] {
                      return raw && g_phase_ticks > 15 &&
                             source.info_for(raw_xid, 240, &raw_info);
                    }});
  phases.push_back({"raw enter", [&] {
                      auto payload = std::make_shared<Payload>();
                      payload->data = "raw text";
                      raw_source =
                          source.start_source(text1_types, payload);
                      source.send_enter(raw_source, raw_xid, 4, text1_types);
                      source.send_position(raw_source, raw_xid, raw_info, 40,
                                           50);
                    },
                    [&] {
                      StatusMsg status;
                      if (!source.last_status(raw_source, &status))
                        return false;
                      return raw_delegate.drag_calls >= 1 &&
                             near(raw_delegate.last_drag.position.x, 40) &&
                             near(raw_delegate.last_drag.position.y, 50) &&
                             (status.flags & 1u) != 0;
                    }});
  phases.push_back({"raw drop", [&] {
                      source.send_drop(raw_source, raw_xid);
                    },
                    [&] {
                      if (!raw_delegate.has_drop) return false;
                      FinishedMsg finished;
                      if (!source.last_finished(raw_source, &finished))
                        return false;
                      return (finished.flags & 1u) != 0 &&
                             raw_delegate.dropped.kind == DropKind::Text &&
                             raw_delegate.dropped.text == "raw text" &&
                             raw_delegate.leaves == 0;
                    }});

  Runner runner(std::move(phases), [&] { source.pump(); });
  runner.attach();
  return run();
}
