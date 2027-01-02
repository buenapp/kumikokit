#include "wayland_test_server.h"

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-server.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "text-input-unstable-v3-server.h"
#include "xdg-shell-server.h"

namespace wayland_test_server {
namespace {

// One key that types two characters.
constexpr uint32_t kEvdevKey = 16;
constexpr char kKeymap[] = R"(xkb_keymap {
  xkb_keycodes "test" { <KEY> = 24; };
  xkb_types "test" {
    type "ONE_LEVEL" { modifiers = none; level_name[Level1] = "Any"; };
  };
  xkb_compatibility "test" {};
  xkb_symbols "test" { key <KEY> { [ { a, b } ] }; };
};
)";

struct SurfaceState;
struct OfferState;

// Used by the server thread only, except where atomic.
struct State {
  wl_display* display = nullptr;
  std::vector<SurfaceState*> surfaces;
  SurfaceState* newest = nullptr;
  SurfaceState* focused = nullptr;
  wl_resource* keyboard = nullptr;
  wl_resource* text_input = nullptr;
  wl_resource* data_device = nullptr;
  int data_device_version = 3;
  uint32_t serial = 0;
  uint64_t next_index = 0;
  int command_fd = -1;
  std::atomic<int> windows_created{0};
  std::atomic<int> windows_shown{0};
  std::mutex titles_mutex;
  std::map<uint64_t, std::string> titles;
  std::mutex drag_mutex;
  std::vector<std::shared_ptr<OfferState>> offers;
  std::mutex command_mutex;
  std::deque<std::function<void()>> drag_commands;
  SurfaceState* drag_surface = nullptr;
  std::shared_ptr<OfferState> drag_offer;
  double drag_x = 0;
  double drag_y = 0;
  uint32_t drag_time = 0;
  bool drag_active = false;
};
State g;

struct OfferState {
  wl_resource* resource = nullptr;
  std::vector<DragMime> payloads;
  DragMode mode = DragMode::kNormal;
  uint32_t delay_ms = 0;
  std::vector<int> held_fds;
  DragOfferRecord record;
};

struct SurfaceState {
  wl_resource* resource = nullptr;
  wl_resource* xdg_surface = nullptr;
  wl_resource* toplevel = nullptr;
  uint64_t index = 0;
  bool committed = false;
};

void destroy_resource(wl_client*, wl_resource* resource) {
  wl_resource_destroy(resource);
}

wl_resource* create_resource(wl_client* client, const wl_interface* type,
                             uint32_t version, uint32_t id,
                             const void* handlers, void* data,
                             wl_resource_destroy_func_t destroy) {
  wl_resource* resource =
      wl_resource_create(client, type, static_cast<int>(version), id);
  if (!resource) return nullptr;
  wl_resource_set_implementation(resource, handlers, data, destroy);
  return resource;
}

// Creates the resource and clears `slot`, if any, when it goes away.
wl_resource* create(wl_client* client, const wl_interface* type,
                    uint32_t version, uint32_t id, const void* handlers,
                    wl_resource** slot = nullptr) {
  wl_resource* resource = create_resource(
      client, type, version, id, handlers, slot, [](wl_resource* gone) {
        auto** held =
            static_cast<wl_resource**>(wl_resource_get_user_data(gone));
        if (held && *held == gone) *held = nullptr;
      });
  if (slot) *slot = resource;
  return resource;
}

uint32_t version_of(wl_resource* resource) {
  return static_cast<uint32_t>(wl_resource_get_version(resource));
}

// --- Surfaces ---------------------------------------------------------------

const struct wl_region_interface kRegion = {
    .destroy = destroy_resource,
    .add = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) {},
    .subtract = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t,
                   int32_t) {},
};

using ToplevelSize = void (*)(wl_client*, wl_resource*, int32_t, int32_t);
constexpr ToplevelSize kIgnoreSize = [](wl_client*, wl_resource*, int32_t,
                                        int32_t) {};
using ToplevelText = void (*)(wl_client*, wl_resource*, const char*);
constexpr ToplevelText kIgnoreText = [](wl_client*, wl_resource*,
                                        const char*) {};
using ToplevelCall = void (*)(wl_client*, wl_resource*);
constexpr ToplevelCall kIgnoreCall = [](wl_client*, wl_resource*) {};

void destroy_toplevel(wl_resource* resource) {
  auto* s = static_cast<SurfaceState*>(wl_resource_get_user_data(resource));
  if (s && s->toplevel == resource) s->toplevel = nullptr;
}

void destroy_xdg_surface(wl_resource* resource) {
  auto* s = static_cast<SurfaceState*>(wl_resource_get_user_data(resource));
  if (s && s->xdg_surface == resource) s->xdg_surface = nullptr;
}

void destroy_surface(wl_resource* resource) {
  auto* s = static_cast<SurfaceState*>(wl_resource_get_user_data(resource));
  if (!s) return;
  {
    std::lock_guard<std::mutex> lock(g.titles_mutex);
    g.titles.erase(s->index);
  }
  s->resource = nullptr;
  if (s->xdg_surface) {
    wl_resource_set_user_data(s->xdg_surface, nullptr);
    s->xdg_surface = nullptr;
  }
  if (s->toplevel) {
    wl_resource_set_user_data(s->toplevel, nullptr);
    s->toplevel = nullptr;
  }
  auto it = std::find(g.surfaces.begin(), g.surfaces.end(), s);
  if (it != g.surfaces.end()) g.surfaces.erase(it);
  if (g.newest == s)
    g.newest = g.surfaces.empty() ? nullptr : g.surfaces.back();
  if (g.focused == s) g.focused = nullptr;
  delete s;
}

void send_configure(SurfaceState* s) {
  if (!s || !s->xdg_surface || !s->toplevel) return;
  wl_array states;
  wl_array_init(&states);
  xdg_toplevel_send_configure(s->toplevel, 0, 0, &states);
  wl_array_release(&states);
  xdg_surface_send_configure(s->xdg_surface, ++g.serial);
}

const struct wl_surface_interface kSurface = {
    .destroy = destroy_resource,
    .attach = [](wl_client*, wl_resource*, wl_resource*, int32_t, int32_t) {},
    .damage = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t,
                 int32_t) {},
    .frame =
        [](wl_client* client, wl_resource*, uint32_t id) {
          create(client, &wl_callback_interface, 1, id, nullptr);
        },
    .set_opaque_region = [](wl_client*, wl_resource*, wl_resource*) {},
    .set_input_region = [](wl_client*, wl_resource*, wl_resource*) {},
    .commit =
        [](wl_client*, wl_resource* resource) {
          auto* s =
              static_cast<SurfaceState*>(wl_resource_get_user_data(resource));
          if (!s || s->committed) return;
          s->committed = true;
          ++g.windows_shown;
          send_configure(s);
        },
    .set_buffer_transform = [](wl_client*, wl_resource*, int32_t) {},
    .set_buffer_scale = [](wl_client*, wl_resource*, int32_t) {},
    .damage_buffer = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t,
                        int32_t) {},
};

const struct wl_compositor_interface kCompositor = {
    .create_surface =
        [](wl_client* client, wl_resource* self, uint32_t id) {
          auto* s = new SurfaceState();
          s->index = g.next_index++;
          s->resource =
              create_resource(client, &wl_surface_interface, version_of(self),
                              id, &kSurface, s, destroy_surface);
          g.surfaces.push_back(s);
          g.newest = s;
          ++g.windows_created;
        },
    .create_region =
        [](wl_client* client, wl_resource* self, uint32_t id) {
          create(client, &wl_region_interface, version_of(self), id, &kRegion);
        },
};

void toplevel_set_title(wl_client*, wl_resource* resource, const char* title) {
  auto* s = static_cast<SurfaceState*>(wl_resource_get_user_data(resource));
  if (!s) return;
  std::lock_guard<std::mutex> lock(g.titles_mutex);
  g.titles[s->index] = title ? title : "";
}

const struct xdg_toplevel_interface kToplevel = {
    .destroy = destroy_resource,
    .set_parent = [](wl_client*, wl_resource*, wl_resource*) {},
    .set_title = toplevel_set_title,
    .set_app_id = kIgnoreText,
    .show_window_menu = [](wl_client*, wl_resource*, wl_resource*, uint32_t,
                           int32_t, int32_t) {},
    .move = [](wl_client*, wl_resource*, wl_resource*, uint32_t) {},
    .resize = [](wl_client*, wl_resource*, wl_resource*, uint32_t,
                 uint32_t) {},
    .set_max_size = kIgnoreSize,
    .set_min_size = kIgnoreSize,
    .set_maximized = kIgnoreCall,
    .unset_maximized = kIgnoreCall,
    .set_fullscreen = [](wl_client*, wl_resource*, wl_resource*) {},
    .unset_fullscreen = kIgnoreCall,
    .set_minimized = kIgnoreCall,
};

const struct xdg_surface_interface kXdgSurface = {
    .destroy = destroy_resource,
    .get_toplevel =
        [](wl_client* client, wl_resource* self, uint32_t id) {
          auto* s =
              static_cast<SurfaceState*>(wl_resource_get_user_data(self));
          wl_resource* resource =
              create_resource(client, &xdg_toplevel_interface,
                              version_of(self), id, &kToplevel, s,
                              destroy_toplevel);
          if (s) s->toplevel = resource;
        },
    .get_popup =
        [](wl_client*, wl_resource* self, uint32_t, wl_resource*,
           wl_resource*) {
          wl_resource_post_error(self, 0, "popups are not supported");
        },
    .set_window_geometry = [](wl_client*, wl_resource*, int32_t, int32_t,
                              int32_t, int32_t) {},
    .ack_configure = [](wl_client*, wl_resource*, uint32_t) {},
};

const struct xdg_wm_base_interface kWmBase = {
    .destroy = destroy_resource,
    .create_positioner =
        [](wl_client*, wl_resource* self, uint32_t) {
          wl_resource_post_error(self, 0, "popups are not supported");
        },
    .get_xdg_surface =
        [](wl_client* client, wl_resource* self, uint32_t id,
           wl_resource* surface_resource) {
          auto* s = static_cast<SurfaceState*>(
              wl_resource_get_user_data(surface_resource));
          wl_resource* resource =
              create_resource(client, &xdg_surface_interface,
                              version_of(self), id, &kXdgSurface, s,
                              destroy_xdg_surface);
          if (s) s->xdg_surface = resource;
        },
    .pong = [](wl_client*, wl_resource*, uint32_t) {},
};

// --- Input ------------------------------------------------------------------

int keymap_fd() {
#ifdef __FreeBSD__
  const int fd = shm_open(SHM_ANON, O_RDWR | O_CLOEXEC, 0600);
#else
  const int fd = memfd_create("keymap", MFD_CLOEXEC);
#endif
  if (fd < 0 || ftruncate(fd, sizeof(kKeymap)) < 0) abort();
  void* data =
      mmap(nullptr, sizeof(kKeymap), PROT_WRITE, MAP_SHARED, fd, 0);
  if (data == MAP_FAILED) abort();
  memcpy(data, kKeymap, sizeof(kKeymap));
  munmap(data, sizeof(kKeymap));
  return fd;
}

const struct wl_keyboard_interface kKeyboard = {.release = destroy_resource};

const struct wl_seat_interface kSeat = {
    .get_pointer =
        [](wl_client*, wl_resource* self, uint32_t) {
          wl_resource_post_error(self, 0, "no pointer");
        },
    .get_keyboard =
        [](wl_client* client, wl_resource* self, uint32_t id) {
          create(client, &wl_keyboard_interface, version_of(self), id,
                 &kKeyboard, &g.keyboard);
          const int fd = keymap_fd();
          wl_keyboard_send_keymap(g.keyboard,
                                  WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd,
                                  sizeof(kKeymap));
          close(fd);
          wl_keyboard_send_repeat_info(g.keyboard, 0, 0);
        },
    .get_touch =
        [](wl_client*, wl_resource* self, uint32_t) {
          wl_resource_post_error(self, 0, "no touch");
        },
    .release = destroy_resource,
};

const struct zwp_text_input_v3_interface kTextInput = {
    .destroy = destroy_resource,
    .enable = kIgnoreCall,
    .disable = kIgnoreCall,
    .set_surrounding_text = [](wl_client*, wl_resource*, const char*, int32_t,
                               int32_t) {},
    .set_text_change_cause = [](wl_client*, wl_resource*, uint32_t) {},
    .set_content_type = [](wl_client*, wl_resource*, uint32_t, uint32_t) {},
    .set_cursor_rectangle = [](wl_client*, wl_resource*, int32_t, int32_t,
                               int32_t, int32_t) {},
    .commit = kIgnoreCall,
};

const struct zwp_text_input_manager_v3_interface kTextInputManager = {
    .destroy = destroy_resource,
    .get_text_input =
        [](wl_client* client, wl_resource*, uint32_t id, wl_resource*) {
          create(client, &zwp_text_input_v3_interface, 1, id, &kTextInput,
                 &g.text_input);
        },
};

// --- Data device and drag source -------------------------------------------

bool write_all_fd(int fd, const char* data, size_t size) {
  while (size > 0) {
    const ssize_t n = write(fd, data, size);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return false;
    data += n;
    size -= static_cast<size_t>(n);
  }
  return true;
}

void write_drag_payload(std::string data, DragMode mode, uint32_t delay_ms,
                        int fd) {
  sigset_t pipe_signal;
  sigemptyset(&pipe_signal);
  sigaddset(&pipe_signal, SIGPIPE);
  pthread_sigmask(SIG_BLOCK, &pipe_signal, nullptr);
  if (mode == DragMode::kSlow) {
    constexpr size_t kChunk = 1024;
    size_t offset = 0;
    while (offset < data.size()) {
      if (delay_ms)
        std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
      const size_t n = std::min(kChunk, data.size() - offset);
      if (!write_all_fd(fd, data.data() + offset, n)) break;
      offset += n;
    }
  } else {
    write_all_fd(fd, data.data(), data.size());
  }
  ::close(fd);
}

void offer_destroyed(wl_resource* resource) {
  auto* state = static_cast<OfferState*>(wl_resource_get_user_data(resource));
  if (!state) return;
  std::vector<int> held;
  {
    std::lock_guard<std::mutex> lock(g.drag_mutex);
    state->record.destroyed = true;
    state->resource = nullptr;
    held.swap(state->held_fds);
  }
  for (int fd : held) ::close(fd);
}

const struct wl_data_offer_interface kDataOffer = {
    .accept =
        [](wl_client*, wl_resource* resource, uint32_t serial,
           const char* mime_type) {
          auto* state =
              static_cast<OfferState*>(wl_resource_get_user_data(resource));
          if (!state) return;
          std::lock_guard<std::mutex> lock(g.drag_mutex);
          state->record.accepted_called = true;
          state->record.accept_serial = serial;
          state->record.accepted_null = mime_type == nullptr;
          state->record.accepted_mime = mime_type ? mime_type : "";
          state->record.accepted_history.push_back(
              mime_type ? mime_type : "");
        },
    .receive =
        [](wl_client*, wl_resource* resource, const char* mime_type,
           int32_t fd) {
          auto* state =
              static_cast<OfferState*>(wl_resource_get_user_data(resource));
          if (!state) {
            ::close(fd);
            return;
          }
          std::string data;
          bool found = false;
          DragMode mode = DragMode::kNormal;
          uint32_t delay_ms = 0;
          {
            std::lock_guard<std::mutex> lock(g.drag_mutex);
            state->record.receive_called = true;
            ++state->record.receive_count;
            state->record.received_mime = mime_type ? mime_type : "";
            for (const DragMime& entry : state->payloads) {
              if (entry.mime == state->record.received_mime) {
                data = entry.data;
                found = true;
                break;
              }
            }
            mode = state->mode;
            delay_ms = state->delay_ms;
            if (found && mode == DragMode::kNever) {
              state->held_fds.push_back(fd);
              return;
            }
          }
          if (!found) {
            ::close(fd);
            return;
          }
          try {
            std::thread(write_drag_payload, std::move(data), mode, delay_ms,
                        fd)
                .detach();
          } catch (const std::system_error&) {
            ::close(fd);
          }
        },
    .destroy = destroy_resource,
    .finish =
        [](wl_client*, wl_resource* resource) {
          auto* state =
              static_cast<OfferState*>(wl_resource_get_user_data(resource));
          if (!state) return;
          std::lock_guard<std::mutex> lock(g.drag_mutex);
          state->record.finish_called = true;
        },
    .set_actions =
        [](wl_client*, wl_resource* resource, uint32_t dnd_actions,
           uint32_t preferred_action) {
          auto* state =
              static_cast<OfferState*>(wl_resource_get_user_data(resource));
          if (!state) return;
          const uint32_t action =
              (dnd_actions & WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY) &&
                      preferred_action ==
                          WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY
                  ? WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY
                  : WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;
          {
            std::lock_guard<std::mutex> lock(g.drag_mutex);
            state->record.set_actions_called = true;
            state->record.dnd_actions = dnd_actions;
            state->record.preferred_action = preferred_action;
            state->record.actions_history.push_back(dnd_actions);
            state->record.preferred_actions_history.push_back(
                preferred_action);
            state->record.action_sent = action;
            state->record.action_history.push_back(action);
          }
          if (resource &&
              wl_resource_get_version(resource) >= 3)
            wl_data_offer_send_action(resource, action);
        },
};

const struct wl_data_device_interface kDataDevice = {
    .start_drag = [](wl_client*, wl_resource*, wl_resource*, wl_resource*,
                     wl_resource*, uint32_t) {},
    .set_selection =
        [](wl_client*, wl_resource*, wl_resource*, uint32_t) {},
    .release = destroy_resource,
};

const struct wl_data_source_interface kDataSource = {
    .offer = [](wl_client*, wl_resource*, const char*) {},
    .destroy = destroy_resource,
    .set_actions = [](wl_client*, wl_resource*, uint32_t) {},
};

const struct wl_data_device_manager_interface kDataDeviceManager = {
    .create_data_source =
        [](wl_client* client, wl_resource* self, uint32_t id) {
          create(client, &wl_data_source_interface, version_of(self), id,
                 &kDataSource);
        },
    .get_data_device =
        [](wl_client* client, wl_resource* self, uint32_t id,
           wl_resource*) {
          create(client, &wl_data_device_interface, version_of(self), id,
                 &kDataDevice, &g.data_device);
        },
#ifdef WL_DATA_DEVICE_MANAGER_RELEASE_SINCE_VERSION
    .release = destroy_resource,
#endif
};

SurfaceState* find_surface(uint32_t index) {
  for (SurfaceState* s : g.surfaces)
    if (s->index == index) return s;
  return nullptr;
}

void leave_surface(SurfaceState* s) {
  if (!s || !s->resource) return;
  if (g.keyboard)
    wl_keyboard_send_leave(g.keyboard, ++g.serial, s->resource);
  if (g.text_input)
    zwp_text_input_v3_send_leave(g.text_input, s->resource);
}

void enter_surface(SurfaceState* s) {
  if (!s || !s->resource) return;
  if (g.keyboard) {
    wl_array keys;
    wl_array_init(&keys);
    wl_keyboard_send_enter(g.keyboard, ++g.serial, s->resource, &keys);
    wl_array_release(&keys);
  }
  if (g.text_input)
    zwp_text_input_v3_send_enter(g.text_input, s->resource);
}

void focus_surface(SurfaceState* target) {
  if (!target || !target->resource || !g.keyboard) return;
  if (g.focused == target) return;
  if (g.focused) leave_surface(g.focused);
  enter_surface(target);
  g.focused = target;
}

void refocus_surface(SurfaceState* target) {
  if (!target || !target->resource || !g.keyboard) return;
  if (g.focused) leave_surface(g.focused);
  enter_surface(target);
  g.focused = target;
}

void blur_surface() {
  if (!g.focused) return;
  SurfaceState* old = g.focused;
  g.focused = nullptr;
  leave_surface(old);
}

void deliver(Input input) {
  SurfaceState* s = g.newest;
  if (!s || !s->resource || !g.keyboard || !g.text_input) return;
  if (input == Input::kCloseButton) {
    if (s->toplevel) xdg_toplevel_send_close(s->toplevel);
    return;
  }
  if (g.focused != s) {
    if (g.focused) leave_surface(g.focused);
    enter_surface(s);
    g.focused = s;
  }
  switch (input) {
    case Input::kKey:
      wl_keyboard_send_key(g.keyboard, ++g.serial, 0, kEvdevKey,
                           WL_KEYBOARD_KEY_STATE_PRESSED);
      break;
    case Input::kCommit:
      zwp_text_input_v3_send_commit_string(g.text_input, "ab");
      zwp_text_input_v3_send_done(g.text_input, 0);
      break;
    case Input::kPreedit:
    case Input::kEndPreedit:
      zwp_text_input_v3_send_preedit_string(g.text_input, "ab", 2, 2);
      zwp_text_input_v3_send_done(g.text_input, 0);
      if (input == Input::kEndPreedit)
        zwp_text_input_v3_send_leave(g.text_input, s->resource);
      break;
    case Input::kCommitAndPreedit:
      zwp_text_input_v3_send_preedit_string(g.text_input, "cd", 2, 2);
      zwp_text_input_v3_send_commit_string(g.text_input, "ab");
      zwp_text_input_v3_send_done(g.text_input, 0);
      break;
    case Input::kCloseButton:
      break;
  }
}

enum class CommandKind : uint8_t {
  kInput,
  kFocus,
  kRefocus,
  kBlur,
  kClose,
  kDrag,
};

struct Command {
  CommandKind kind;
  uint32_t arg;
};

void post(CommandKind kind, uint32_t arg = 0) {
  const Command command{kind, arg};
  if (write(g.command_fd, &command, sizeof(command)) !=
      static_cast<ssize_t>(sizeof(command)))
    abort();
}

void post_drag(std::function<void()> fn) {
  {
    std::lock_guard<std::mutex> lock(g.command_mutex);
    g.drag_commands.push_back(std::move(fn));
  }
  post(CommandKind::kDrag);
}

template <const wl_interface* kType, const auto* kHandlers>
void add_global(int version) {
  wl_global_create(g.display, kType, version, nullptr,
                   [](wl_client* client, void*, uint32_t v, uint32_t id) {
                     create(client, kType, v, id, kHandlers);
                   });
}

}  // namespace

bool start(int data_device_manager_version) {
  int client_fds[2];
  int command_fds[2];
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, client_fds) != 0 ||
      pipe2(command_fds, O_CLOEXEC) != 0)
    return false;
  g.display = wl_display_create();
  if (!g.display || !wl_client_create(g.display, client_fds[0])) return false;
  wl_display_init_shm(g.display);
  g.data_device_version =
      std::clamp(data_device_manager_version, 1, 3);
  add_global<&wl_compositor_interface, &kCompositor>(4);
  add_global<&xdg_wm_base_interface, &kWmBase>(1);
  add_global<&zwp_text_input_manager_v3_interface, &kTextInputManager>(1);
  add_global<&wl_data_device_manager_interface, &kDataDeviceManager>(
      g.data_device_version);
  wl_global_create(g.display, &wl_seat_interface, 5, nullptr,
                   [](wl_client* client, void*, uint32_t v, uint32_t id) {
                     wl_resource* seat =
                         create(client, &wl_seat_interface, v, id, &kSeat);
                     wl_seat_send_capabilities(seat,
                                               WL_SEAT_CAPABILITY_KEYBOARD);
                   });
  wl_event_loop_add_fd(
      wl_display_get_event_loop(g.display), command_fds[0], WL_EVENT_READABLE,
      [](int fd, uint32_t, void*) {
        Command command{};
        if (read(fd, &command, sizeof(command)) !=
            static_cast<ssize_t>(sizeof(command)))
          return 0;
        switch (command.kind) {
          case CommandKind::kInput:
            deliver(static_cast<Input>(command.arg));
            break;
          case CommandKind::kFocus:
            focus_surface(find_surface(command.arg));
            break;
          case CommandKind::kRefocus:
            refocus_surface(find_surface(command.arg));
            break;
          case CommandKind::kBlur:
            blur_surface();
            break;
          case CommandKind::kClose: {
            SurfaceState* s = find_surface(command.arg);
            if (s && s->toplevel) xdg_toplevel_send_close(s->toplevel);
            break;
          }
          case CommandKind::kDrag: {
            std::function<void()> fn;
            {
              std::lock_guard<std::mutex> lock(g.command_mutex);
              if (g.drag_commands.empty()) break;
              fn = std::move(g.drag_commands.front());
              g.drag_commands.pop_front();
            }
            fn();
            break;
          }
        }
        return 0;
      },
      nullptr);
  g.command_fd = command_fds[1];
  setenv("WAYLAND_SOCKET", std::to_string(client_fds[1]).c_str(), 1);
  // Runs until the process exits.
  std::thread([] { wl_display_run(g.display); }).detach();
  return true;
}

int windows_created() { return g.windows_created.load(); }

int windows_shown() { return g.windows_shown.load(); }

std::string window_title(int index) {
  std::lock_guard<std::mutex> lock(g.titles_mutex);
  const auto it = g.titles.find(static_cast<uint64_t>(index));
  return it == g.titles.end() ? std::string() : it->second;
}

void send(Input input) { post(CommandKind::kInput, static_cast<uint32_t>(input)); }

void focus_window(int index) {
  post(CommandKind::kFocus, static_cast<uint32_t>(index));
}

void refocus_window(int index) {
  post(CommandKind::kRefocus, static_cast<uint32_t>(index));
}

void blur() { post(CommandKind::kBlur); }

void close_window(int index) {
  post(CommandKind::kClose, static_cast<uint32_t>(index));
}

void drag_enter(int surface_index, double x, double y,
                std::vector<DragMime> offers, DragMode mode,
                uint32_t delay_ms) {
  post_drag([surface_index, x, y, offers = std::move(offers), mode,
             delay_ms] {
    SurfaceState* surface = find_surface(static_cast<uint32_t>(surface_index));
    if (!surface || !surface->resource || !g.data_device) return;
    wl_client* client = wl_resource_get_client(g.data_device);
    const int version =
        std::min(wl_resource_get_version(g.data_device), 3);
    auto state = std::make_shared<OfferState>();
    state->payloads = offers;
    state->mode = mode;
    state->delay_ms = delay_ms;
    wl_resource* offer = wl_resource_create(
        client, &wl_data_offer_interface, version, 0);
    if (!offer) return;
    state->resource = offer;
    wl_resource_set_implementation(offer, &kDataOffer, state.get(),
                                   offer_destroyed);
    {
      std::lock_guard<std::mutex> lock(g.drag_mutex);
      g.offers.push_back(state);
    }
    wl_data_device_send_data_offer(g.data_device, offer);
    for (const DragMime& entry : offers)
      wl_data_offer_send_offer(offer, entry.mime.c_str());
    if (version >= 3)
      wl_data_offer_send_source_actions(
          offer, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
    wl_data_device_send_enter(g.data_device, ++g.serial, surface->resource,
                              wl_fixed_from_double(x),
                              wl_fixed_from_double(y), offer);
    g.drag_active = true;
    g.drag_surface = surface;
    g.drag_offer = state;
    g.drag_x = x;
    g.drag_y = y;
    g.drag_time = 0;
    wl_display_flush_clients(g.display);
  });
}

void drag_motion(double x, double y) {
  post_drag([x, y] {
    if (!g.drag_active || !g.data_device) return;
    g.drag_x = x;
    g.drag_y = y;
    wl_data_device_send_motion(g.data_device, ++g.drag_time,
                               wl_fixed_from_double(x),
                               wl_fixed_from_double(y));
    wl_display_flush_clients(g.display);
  });
}

void drag_leave() {
  post_drag([] {
    if (!g.drag_active || !g.data_device) return;
    wl_data_device_send_leave(g.data_device);
    g.drag_active = false;
    g.drag_surface = nullptr;
    g.drag_offer.reset();
    wl_display_flush_clients(g.display);
  });
}

void drag_drop() {
  post_drag([] {
    if (!g.drag_active || !g.data_device) return;
    wl_data_device_send_drop(g.data_device);
    g.drag_active = false;
    g.drag_surface = nullptr;
    g.drag_offer.reset();
    wl_display_flush_clients(g.display);
  });
}

size_t drag_offer_count() {
  std::lock_guard<std::mutex> lock(g.drag_mutex);
  return g.offers.size();
}

DragOfferRecord drag_offer(size_t index) {
  std::lock_guard<std::mutex> lock(g.drag_mutex);
  if (index >= g.offers.size()) return {};
  return g.offers[index]->record;
}

}  // namespace wayland_test_server
