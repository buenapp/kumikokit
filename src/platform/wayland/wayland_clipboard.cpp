// Kumiko Kit Wayland clipboard and drag-and-drop target (M4): one shared
// wl_data_device drives text/plain clipboard selection and drag offers.
//
// Copy: we own a wl_data_source offering UTF-8 text flavors and serve
// wl_data_source.send requests from a worker thread, because the receiver
// decides how fast the pipe drains. Paste: the current selection offer is
// received over a pipe, synchronously, with a deadline for owners that do
// not answer. Self-paste short-circuits: when we own the selection the
// local text is returned directly.
//
// Drop: a drag target accepts copy only, negotiates one offered mime type,
// then reads the dropped data through a non-blocking pipe on the event loop.
// A 5 s no-progress deadline and a 64 MiB cap fail the read with a drag
// leave. finish is sent only after a successful read and only for offers at
// version 3 or newer.

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#include <wayland-client.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "../../core/drop_utils.h"
#include "../unix_common/unix_loop.h"
#include "kumikokit/app.h"
#include "kumikokit/clipboard.h"
#include "wayland_internal.h"

namespace kumiko {
namespace {

constexpr const char* kUriListMime = "text/uri-list";
constexpr int kDropDeadlineMs = 5000;

// Offered/accepted text flavors, best first.
constexpr const char* kTextMimes[] = {
    "text/plain;charset=utf-8",
    "text/plain",
    "UTF8_STRING",
};

// Index into kTextMimes, or -1 when the flavor is not text.
int text_mime_index(const char* mime) {
  for (size_t i = 0; i < std::size(kTextMimes); ++i)
    if (mime && strcmp(mime, kTextMimes[i]) == 0) return static_cast<int>(i);
  return -1;
}

// An offer collects its flavors from the moment the compositor introduces
// it, before it is known whether it is a selection or a drag.
struct Offer {
  wl_data_offer* proxy;
  uint32_t version = 1;
  std::vector<std::string> mimes;
  uint32_t source_actions = 0;
  uint32_t action = 0;
  bool actions_sent = false;
  bool actions_copy = false;
  bool accept_sent = false;
  std::string accepted_mime;

  explicit Offer(wl_data_offer* offer)
      : proxy(offer), version(wl_data_offer_get_version(offer)) {}
  Offer(const Offer&) = delete;
  Offer& operator=(const Offer&) = delete;
  ~Offer() {
    if (proxy) wl_data_offer_destroy(proxy);
  }

  bool has_mime(const char* mime) const {
    if (!mime) return false;
    for (const std::string& offered : mimes)
      if (offered == mime) return true;
    return false;
  }
};

const char* best_text_mime(const Offer& offer) {
  int best = -1;
  for (const std::string& mime : offer.mimes) {
    const int index = text_mime_index(mime.c_str());
    if (index >= 0 && (best < 0 || index < best)) best = index;
  }
  return best >= 0 ? kTextMimes[best] : nullptr;
}

const char* mime_for_kind(const Offer& offer, DropKind kind) {
  if (kind == DropKind::Files)
    return offer.has_mime(kUriListMime) ? kUriListMime : nullptr;
  if (kind == DropKind::Text) return best_text_mime(offer);
  return nullptr;
}

void set_offer_actions(Offer& offer, bool copy) {
  if (offer.version < 3) return;
  if (offer.actions_sent && offer.actions_copy == copy) return;
  const uint32_t actions = copy
      ? WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY
      : WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;
  wl_data_offer_set_actions(offer.proxy, actions, actions);
  offer.actions_sent = true;
  offer.actions_copy = copy;
}

void set_offer_accept(Offer& offer, uint32_t serial, const char* mime) {
  const std::string wanted = mime ? mime : "";
  if (offer.accept_sent && offer.accepted_mime == wanted) return;
  wl_data_offer_accept(offer.proxy, serial, mime);
  offer.accept_sent = true;
  offer.accepted_mime = wanted;
}

void reject_offer(Offer& offer, uint32_t serial) {
  if (offer.version < 3) return;
  set_offer_actions(offer, false);
  set_offer_accept(offer, serial, nullptr);
}

struct DropRead {
  uint64_t id = 0;
  uint64_t token = 0;
  wl_surface* surface = nullptr;
  std::unique_ptr<Offer> offer;
  uint32_t serial = 0;
  int fd = -1;
  DropKind kind = DropKind::None;
  std::string data;
  TimerId timer = 0;
};

struct ClipboardState {
  wl_data_device_manager* mgr = nullptr;
  wl_data_device* device = nullptr;

  // Our selection ownership. The text is shared with in-flight sends.
  wl_data_source* source = nullptr;
  std::shared_ptr<const std::string> sel_text;

  std::unique_ptr<Offer> introduced;  // not yet assigned to a role
  std::unique_ptr<Offer> selection;   // another client's current selection

  // Active drag over one of our surfaces.
  std::unique_ptr<Offer> drag_offer;
  wl_surface* drag_surface = nullptr;
  uint32_t drag_serial = 0;
  double drag_x = 0;
  double drag_y = 0;
  bool drag_active = false;
  DropKind drag_accepted_kind = DropKind::None;

  std::map<uint64_t, std::unique_ptr<DropRead>> reads;
  std::map<int, uint64_t> reads_by_fd;
  uint64_t next_read_id = 1;
  std::function<void(int)> forget_fd;
};

ClipboardState c;

// Takes over the introduced offer when `proxy` names it.
std::unique_ptr<Offer> claim_offer(wl_data_offer* proxy) {
  if (!proxy || !c.introduced || c.introduced->proxy != proxy) return nullptr;
  return std::move(c.introduced);
}

const wl_data_offer_listener kOfferListener = {
    // offer
    [](void* data, wl_data_offer*, const char* mime) {
      auto* offer = static_cast<Offer*>(data);
      if (mime && !offer->has_mime(mime)) offer->mimes.emplace_back(mime);
    },
    // source_actions / action (DnD only)
    [](void* data, wl_data_offer*, uint32_t actions) {
      static_cast<Offer*>(data)->source_actions = actions;
    },
    [](void* data, wl_data_offer*, uint32_t action) {
      static_cast<Offer*>(data)->action = action;
    },
};

void arm_drop_timer(uint64_t read_id);
void update_drag_target();

const wl_data_device_listener kDeviceListener = {
    // data_offer: followed by the flavors, then by enter or selection
    [](void*, wl_data_device*, wl_data_offer* proxy) {
      c.introduced = std::make_unique<Offer>(proxy);
      wl_data_offer_add_listener(proxy, &kOfferListener, c.introduced.get());
    },
    // enter
    [](void*, wl_data_device*, uint32_t serial, wl_surface* surface,
       wl_fixed_t x, wl_fixed_t y, wl_data_offer* proxy) {
      if (c.drag_active) {
        wl_surface* old_surface = c.drag_surface;
        c.drag_offer.reset();
        c.drag_active = false;
        c.drag_surface = nullptr;
        c.drag_accepted_kind = DropKind::None;
        if (old_surface) wayland::drag_leave(old_surface);
      }
      c.drag_offer = claim_offer(proxy);
      c.drag_surface = surface;
      c.drag_serial = serial;
      c.drag_x = wl_fixed_to_double(x);
      c.drag_y = wl_fixed_to_double(y);
      c.drag_active = true;
      c.drag_accepted_kind = DropKind::None;
      update_drag_target();
    },
    // leave
    [](void*, wl_data_device*) {
      wl_surface* surface = c.drag_surface;
      const bool was_active = c.drag_active;
      c.drag_offer.reset();
      c.drag_active = false;
      c.drag_surface = nullptr;
      c.drag_accepted_kind = DropKind::None;
      wayland::flush();
      if (was_active && surface) wayland::drag_leave(surface);
    },
    // motion
    [](void*, wl_data_device*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
      if (!c.drag_active) return;
      c.drag_x = wl_fixed_to_double(x);
      c.drag_y = wl_fixed_to_double(y);
      update_drag_target();
    },
    // drop
    [](void*, wl_data_device*) {
      if (!c.drag_active) return;
      wl_surface* surface = c.drag_surface;
      const double x = c.drag_x;
      const double y = c.drag_y;
      const uint32_t serial = c.drag_serial;
      const DropKind offered_kind = c.drag_accepted_kind;
      std::unique_ptr<Offer> offer = std::move(c.drag_offer);
      c.drag_active = false;
      c.drag_surface = nullptr;
      c.drag_accepted_kind = DropKind::None;
      if (!surface) {
        if (offer) offer.reset();
        return;
      }
      DropKind released_kind = DropKind::None;
      const uint64_t token = wayland::drag_release(
          surface, x, y, offered_kind, &released_kind);
      if (!token) {
        if (offer) {
          reject_offer(*offer, serial);
          offer.reset();
        }
        wayland::flush();
        wayland::drag_leave(surface);
        return;
      }
      const char* mime_c = nullptr;
      if (offer && (released_kind == DropKind::Files ||
                    released_kind == DropKind::Text))
        mime_c = mime_for_kind(*offer, released_kind);
      if (!offer || !mime_c) {
        if (offer) {
          reject_offer(*offer, serial);
          offer.reset();
        }
        wayland::flush();
        wayland::drag_fail(token);
        return;
      }
      const std::string mime(mime_c);
      if (offer->version >= 3)
        set_offer_accept(*offer, serial, mime.c_str());
      else
        wl_data_offer_accept(offer->proxy, serial, mime.c_str());
      int fds[2] = {-1, -1};
      if (pipe2(fds, O_CLOEXEC) < 0 ||
          fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK) < 0) {
        if (fds[0] >= 0) ::close(fds[0]);
        if (fds[1] >= 0) ::close(fds[1]);
        reject_offer(*offer, serial);
        offer.reset();
        wayland::flush();
        wayland::drag_fail(token);
        return;
      }
      uint64_t read_id = c.next_read_id++;
      if (read_id == 0) read_id = c.next_read_id++;
      auto read = std::make_unique<DropRead>();
      read->id = read_id;
      read->token = token;
      read->surface = surface;
      read->offer = std::move(offer);
      read->serial = serial;
      read->fd = fds[0];
      read->kind = released_kind;
      wl_data_offer* proxy = read->offer->proxy;
      c.reads[read_id] = std::move(read);
      c.reads_by_fd[fds[0]] = read_id;
      wl_data_offer_receive(proxy, mime.c_str(), fds[1]);
      wayland::flush();
      ::close(fds[1]);
      arm_drop_timer(read_id);
    },
    // selection
    [](void*, wl_data_device*, wl_data_offer* proxy) {
      c.selection = claim_offer(proxy);
    },
};

// Writes the whole text to the receiver's pipe. Runs on its own thread.
void send_text(std::shared_ptr<const std::string> text, int fd) {
  // The receiver may close early; that must not kill the process.
  sigset_t pipe_signal;
  sigemptyset(&pipe_signal);
  sigaddset(&pipe_signal, SIGPIPE);
  pthread_sigmask(SIG_BLOCK, &pipe_signal, nullptr);
  // The receiver may have created the pipe non-blocking.
  fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);

  const char* data = text->data();
  size_t left = text->size();
  while (left > 0) {
    const ssize_t n = write(fd, data, left);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    data += n;
    left -= static_cast<size_t>(n);
  }
  close(fd);
}

const wl_data_source_listener kSourceListener = {
    // target
    [](void*, wl_data_source*, const char*) {},
    // send
    [](void*, wl_data_source*, const char* mime, int32_t fd) {
      if (text_mime_index(mime) < 0 || !c.sel_text) {
        close(fd);
        return;
      }
      try {
        std::thread(send_text, c.sel_text, fd).detach();
      } catch (const std::system_error&) {
        close(fd);  // out of threads; the receiver sees an empty paste
      }
    },
    // cancelled
    [](void*, wl_data_source* source) {
      wl_data_source_destroy(source);
      if (c.source == source) {
        c.source = nullptr;
        c.sel_text.reset();
      }
    },
    // dnd_drop_performed / dnd_finished / action
    [](void*, wl_data_source*) {},
    [](void*, wl_data_source*) {},
    [](void*, wl_data_source*, uint32_t) {},
};

void update_drag_target() {
  if (!c.drag_active || !c.drag_surface) return;
  Offer* offer = c.drag_offer.get();
  const bool files = offer && offer->has_mime(kUriListMime);
  const bool text = offer && best_text_mime(*offer) != nullptr;
  wl_surface* surface = c.drag_surface;
  const double x = c.drag_x;
  const double y = c.drag_y;
  const uint32_t serial = c.drag_serial;
  const DropKind kind = wayland::drag_update(surface, x, y, files, text);
  if (!c.drag_active || c.drag_surface != surface || !c.drag_offer) return;
  offer = c.drag_offer.get();
  const char* mime = mime_for_kind(*offer, kind);
  c.drag_accepted_kind = mime ? kind : DropKind::None;
  if (offer->version >= 3) {
    set_offer_actions(*offer, mime != nullptr);
    set_offer_accept(*offer, serial, mime);
  } else {
    wl_data_offer_accept(offer->proxy, serial, mime);
  }
  wayland::flush();
}

// Reads the pipe to its end; empty when the owner stalls for a second.
std::string read_to_end(int fd) {
  std::string out;
  char buf[65536];
  while (true) {
    const ssize_t n = read(fd, buf, sizeof(buf));
    if (n > 0) {
      out.append(buf, static_cast<size_t>(n));
      continue;
    }
    if (n == 0) return out;
    if (errno == EINTR) continue;
    if (errno != EAGAIN) return {};
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(1);
    if (!unix::wait_readable(fd, -1, deadline)) return {};
  }
}

void close_read_fd(DropRead& read) {
  if (read.fd < 0) return;
  const int fd = read.fd;
  read.fd = -1;
  c.reads_by_fd.erase(fd);
  if (c.forget_fd) c.forget_fd(fd);
  ::close(fd);
}

void release_read_resources(DropRead& read) {
  if (read.timer) {
    cancel_timer(read.timer);
    read.timer = 0;
  }
  close_read_fd(read);
  if (read.offer) reject_offer(*read.offer, read.serial);
  read.offer.reset();
}

void fail_drop_read(uint64_t read_id, bool notify) {
  auto it = c.reads.find(read_id);
  if (it == c.reads.end()) return;
  std::unique_ptr<DropRead> read = std::move(it->second);
  c.reads.erase(it);
  const uint64_t token = read->token;
  release_read_resources(*read);
  wayland::flush();
  if (notify)
    wayland::drag_fail(token);
  else
    wayland::drag_discard(token);
}

void complete_drop_read(uint64_t read_id) {
  auto it = c.reads.find(read_id);
  if (it == c.reads.end()) return;
  std::unique_ptr<DropRead> read = std::move(it->second);
  c.reads.erase(it);
  const uint64_t token = read->token;
  const DropKind kind = read->kind;
  std::string data = std::move(read->data);
  if (read->timer) {
    cancel_timer(read->timer);
    read->timer = 0;
  }
  close_read_fd(*read);
  bool success = false;
  DropEvent event;
  event.kind = kind;
  if (kind == DropKind::Files) {
    event.files = drop_detail::parse_uri_list(data);
    success = !event.files.empty();
  } else if (kind == DropKind::Text) {
    event.text = drop_detail::sanitize_text(data);
    success = true;
  }
  if (success) {
    if (read->offer && read->offer->version >= 3)
      wl_data_offer_finish(read->offer->proxy);
    read->offer.reset();
    wayland::flush();
    wayland::drag_deliver(token, event);
  } else {
    if (read->offer) reject_offer(*read->offer, read->serial);
    read->offer.reset();
    wayland::flush();
    wayland::drag_fail(token);
  }
}

void arm_drop_timer(uint64_t read_id) {
  auto it = c.reads.find(read_id);
  if (it == c.reads.end()) return;
  if (it->second->timer) cancel_timer(it->second->timer);
  it->second->timer = set_timer(
      std::chrono::milliseconds(kDropDeadlineMs),
      [read_id] { fail_drop_read(read_id, true); });
}

class WaylandClipboard final : public Clipboard {
 public:
  void set_text(std::string_view utf8) override {
    if (!c.mgr || !c.device) return;
    if (c.source) wl_data_source_destroy(c.source);
    c.source = wl_data_device_manager_create_data_source(c.mgr);
    for (const char* mime : kTextMimes)
      wl_data_source_offer(c.source, mime);
    wl_data_source_add_listener(c.source, &kSourceListener, nullptr);
    c.sel_text = std::make_shared<const std::string>(utf8);
    wl_data_device_set_selection(c.device, c.source,
                                 wayland::input_serial());
  }

  std::string get_text() override {
    if (!c.device) return {};
    if (c.sel_text) return *c.sel_text;
    const char* mime =
        c.selection ? best_text_mime(*c.selection) : nullptr;
    if (!c.selection || !mime) return {};

    int fds[2];
    if (pipe2(fds, O_CLOEXEC) < 0) return {};
    // Only our end: the flag on the write end would reach the owner, which
    // may not expect it.
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
    wl_data_offer_receive(c.selection->proxy, mime, fds[1]);
    wayland::flush();  // duplicates the descriptor into the request
    close(fds[1]);
    std::string text = read_to_end(fds[0]);
    close(fds[0]);
    return text;
  }

  bool has_text() override {
    if (!c.device) return false;
    if (c.sel_text) return !c.sel_text->empty();
    return c.selection && best_text_mime(*c.selection) != nullptr;
  }
};

}  // namespace

namespace wayland {

void clipboard_init(wl_data_device_manager* mgr, wl_seat* seat) {
  c.mgr = mgr;
  c.device = wl_data_device_manager_get_data_device(mgr, seat);
  wl_data_device_add_listener(c.device, &kDeviceListener, nullptr);
}

void clipboard_surface_destroying(wl_surface* surface) {
  if (!surface) return;
  if (c.drag_active && c.drag_surface == surface) {
    c.drag_offer.reset();
    c.drag_active = false;
    c.drag_surface = nullptr;
    c.drag_accepted_kind = DropKind::None;
  }
  std::vector<uint64_t> ids;
  for (const auto& [id, read] : c.reads)
    if (read->surface == surface) ids.push_back(id);
  for (uint64_t id : ids) fail_drop_read(id, false);
}

void drop_collect_fds(std::vector<unix::UnixLoopFdWatch>& out) {
  for (const auto& [id, read] : c.reads) {
    (void)id;
    if (read->fd >= 0) out.push_back({read->fd, true, false});
  }
}

void drop_fd_ready(int fd, bool readable) {
  if (!readable) return;
  auto fit = c.reads_by_fd.find(fd);
  if (fit == c.reads_by_fd.end()) return;
  const uint64_t read_id = fit->second;
  while (true) {
    auto it = c.reads.find(read_id);
    if (it == c.reads.end()) return;
    DropRead& state = *it->second;
    char buf[65536];
    const ssize_t n = ::read(fd, buf, sizeof(buf));
    if (n > 0) {
      if (state.data.size() + static_cast<size_t>(n) >
          drop_detail::kMaxDropBytes) {
        fail_drop_read(read_id, true);
        return;
      }
      state.data.append(buf, static_cast<size_t>(n));
      arm_drop_timer(read_id);
      continue;
    }
    if (n == 0) {
      complete_drop_read(read_id);
      return;
    }
    if (errno == EINTR) continue;
    if (errno == EAGAIN || errno == EWOULDBLOCK) return;
    fail_drop_read(read_id, true);
    return;
  }
}

void drop_set_forget_fd(std::function<void(int)> forget) {
  c.forget_fd = std::move(forget);
}

}  // namespace wayland

Clipboard& Clipboard::instance() {
  static WaylandClipboard clipboard;
  return clipboard;
}

}  // namespace kumiko
