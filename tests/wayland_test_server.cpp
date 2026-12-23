#include "wayland_test_server.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-server.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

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

// Used by the server thread only, except where atomic.
struct State {
  wl_display* display = nullptr;
  wl_resource* surface = nullptr;  // the newest one
  wl_resource* toplevel = nullptr;
  wl_resource* keyboard = nullptr;
  wl_resource* text_input = nullptr;
  bool shown = false;  // whether `surface` has been committed
  uint32_t serial = 0;
  int command_fd = -1;
  std::atomic<int> windows_shown{0};
};
State g;

void destroy_resource(wl_client*, wl_resource* resource) {
  wl_resource_destroy(resource);
}

// Creates the resource and clears `slot`, if any, when it goes away.
wl_resource* create(wl_client* client, const wl_interface* type,
                    uint32_t version, uint32_t id, const void* handlers,
                    wl_resource** slot = nullptr) {
  wl_resource* resource =
      wl_resource_create(client, type, static_cast<int>(version), id);
  wl_resource_set_implementation(
      resource, handlers, slot, [](wl_resource* gone) {
        auto** held = static_cast<wl_resource**>(wl_resource_get_user_data(gone));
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
        [](wl_client*, wl_resource* surface) {
          if (surface != g.surface || g.shown) return;
          g.shown = true;
          ++g.windows_shown;
        },
    .set_buffer_transform = [](wl_client*, wl_resource*, int32_t) {},
    .set_buffer_scale = [](wl_client*, wl_resource*, int32_t) {},
    .damage_buffer = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t,
                        int32_t) {},
};

const struct wl_compositor_interface kCompositor = {
    .create_surface =
        [](wl_client* client, wl_resource* self, uint32_t id) {
          g.shown = false;
          create(client, &wl_surface_interface, version_of(self), id,
                 &kSurface, &g.surface);
        },
    .create_region =
        [](wl_client* client, wl_resource* self, uint32_t id) {
          create(client, &wl_region_interface, version_of(self), id, &kRegion);
        },
};

using ToplevelSize = void (*)(wl_client*, wl_resource*, int32_t, int32_t);
constexpr ToplevelSize kIgnoreSize = [](wl_client*, wl_resource*, int32_t,
                                        int32_t) {};
using ToplevelText = void (*)(wl_client*, wl_resource*, const char*);
constexpr ToplevelText kIgnoreText = [](wl_client*, wl_resource*,
                                        const char*) {};
using ToplevelCall = void (*)(wl_client*, wl_resource*);
constexpr ToplevelCall kIgnoreCall = [](wl_client*, wl_resource*) {};

const struct xdg_toplevel_interface kToplevel = {
    .destroy = destroy_resource,
    .set_parent = [](wl_client*, wl_resource*, wl_resource*) {},
    .set_title = kIgnoreText,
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
          create(client, &xdg_toplevel_interface, version_of(self), id,
                 &kToplevel, &g.toplevel);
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
        [](wl_client* client, wl_resource* self, uint32_t id, wl_resource*) {
          create(client, &xdg_surface_interface, version_of(self), id,
                 &kXdgSurface);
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

void deliver(Input input) {
  if (!g.surface || !g.keyboard || !g.text_input) return;
  if (input == Input::kCloseButton) {
    if (g.toplevel) xdg_toplevel_send_close(g.toplevel);
    return;
  }
  wl_array keys;
  wl_array_init(&keys);
  wl_keyboard_send_enter(g.keyboard, ++g.serial, g.surface, &keys);
  wl_array_release(&keys);
  zwp_text_input_v3_send_enter(g.text_input, g.surface);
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
        zwp_text_input_v3_send_leave(g.text_input, g.surface);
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

template <const wl_interface* kType, const auto* kHandlers>
void add_global(int version) {
  wl_global_create(g.display, kType, version, nullptr,
                   [](wl_client* client, void*, uint32_t v, uint32_t id) {
                     create(client, kType, v, id, kHandlers);
                   });
}

}  // namespace

bool start() {
  int client_fds[2];
  int command_fds[2];
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, client_fds) != 0 ||
      pipe2(command_fds, O_CLOEXEC) != 0)
    return false;
  g.display = wl_display_create();
  if (!g.display || !wl_client_create(g.display, client_fds[0])) return false;
  wl_display_init_shm(g.display);
  add_global<&wl_compositor_interface, &kCompositor>(4);
  add_global<&xdg_wm_base_interface, &kWmBase>(1);
  add_global<&zwp_text_input_manager_v3_interface, &kTextInputManager>(1);
  wl_global_create(g.display, &wl_seat_interface, 5, nullptr,
                   [](wl_client* client, void*, uint32_t v, uint32_t id) {
                     wl_seat_send_capabilities(
                         create(client, &wl_seat_interface, v, id, &kSeat),
                         WL_SEAT_CAPABILITY_KEYBOARD);
                   });
  wl_event_loop_add_fd(
      wl_display_get_event_loop(g.display), command_fds[0], WL_EVENT_READABLE,
      [](int fd, uint32_t, void*) {
        char command;
        if (read(fd, &command, 1) == 1) deliver(static_cast<Input>(command));
        return 0;
      },
      nullptr);
  g.command_fd = command_fds[1];
  setenv("WAYLAND_SOCKET", std::to_string(client_fds[1]).c_str(), 1);
  // Runs until the process exits.
  std::thread([] { wl_display_run(g.display); }).detach();
  return true;
}

int windows_shown() { return g.windows_shown; }

void send(Input input) {
  const char command = static_cast<char>(input);
  if (write(g.command_fd, &command, 1) != 1) abort();
}

}  // namespace wayland_test_server
