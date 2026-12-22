// Kumiko Kit Wayland clipboard (M4): wl_data_device text/plain.
//
// Copy: we own a wl_data_source offering UTF-8 text flavors and serve
// wl_data_source.send requests from a worker thread, because the receiver
// decides how fast the pipe drains. Paste: the current selection offer is
// received over a pipe, synchronously, with a deadline for owners that do
// not answer. Self-paste short-circuits: when we own the selection the
// local text is returned directly.

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#include <wayland-client.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <thread>

#include "../unix_common/unix_loop.h"
#include "kumikokit/clipboard.h"
#include "wayland_internal.h"

namespace kumiko {
namespace {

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
  int best_mime = -1;  // index into kTextMimes

  explicit Offer(wl_data_offer* offer) : proxy(offer) {}
  Offer(const Offer&) = delete;
  Offer& operator=(const Offer&) = delete;
  ~Offer() { wl_data_offer_destroy(proxy); }
};

struct ClipboardState {
  wl_data_device_manager* mgr = nullptr;
  wl_data_device* device = nullptr;

  // Our selection ownership. The text is shared with in-flight sends.
  wl_data_source* source = nullptr;
  std::shared_ptr<const std::string> sel_text;

  std::unique_ptr<Offer> introduced;  // not yet assigned to a role
  std::unique_ptr<Offer> selection;   // another client's current selection
  std::unique_ptr<Offer> drag;        // drag in progress over our surface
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
      const int index = text_mime_index(mime);
      if (index >= 0 && (offer->best_mime < 0 || index < offer->best_mime))
        offer->best_mime = index;
    },
    // source_actions / action (DnD only)
    [](void*, wl_data_offer*, uint32_t) {},
    [](void*, wl_data_offer*, uint32_t) {},
};

const wl_data_device_listener kDeviceListener = {
    // data_offer: followed by the flavors, then by enter or selection
    [](void*, wl_data_device*, wl_data_offer* proxy) {
      c.introduced = std::make_unique<Offer>(proxy);
      wl_data_offer_add_listener(proxy, &kOfferListener, c.introduced.get());
    },
    // enter / leave / motion / drop: drops are not supported yet, so a drag
    // offer is only held until the drag leaves
    [](void*, wl_data_device*, uint32_t, wl_surface*, wl_fixed_t, wl_fixed_t,
       wl_data_offer* proxy) { c.drag = claim_offer(proxy); },
    [](void*, wl_data_device*) { c.drag.reset(); },
    [](void*, wl_data_device*, uint32_t, wl_fixed_t, wl_fixed_t) {},
    [](void*, wl_data_device*) { c.drag.reset(); },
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
    if (!c.selection || c.selection->best_mime < 0) return {};

    int fds[2];
    if (pipe2(fds, O_CLOEXEC) < 0) return {};
    // Only our end: the flag on the write end would reach the owner, which
    // may not expect it.
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
    wl_data_offer_receive(c.selection->proxy,
                          kTextMimes[c.selection->best_mime], fds[1]);
    wayland::flush();  // duplicates the descriptor into the request
    close(fds[1]);
    std::string text = read_to_end(fds[0]);
    close(fds[0]);
    return text;
  }

  bool has_text() override {
    if (!c.device) return false;
    if (c.sel_text) return !c.sel_text->empty();
    return c.selection && c.selection->best_mime >= 0;
  }
};

}  // namespace

namespace wayland {

void clipboard_init(wl_data_device_manager* mgr, wl_seat* seat) {
  c.mgr = mgr;
  c.device = wl_data_device_manager_get_data_device(mgr, seat);
  wl_data_device_add_listener(c.device, &kDeviceListener, nullptr);
}

}  // namespace wayland

Clipboard& Clipboard::instance() {
  static WaylandClipboard clipboard;
  return clipboard;
}

}  // namespace kumiko
