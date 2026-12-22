// wlinject — synthetic input for Wayland integration testing.
//
// Injects pointer and keyboard events into a wlroots compositor via
// wlr-virtual-pointer-unstable-v1 and virtual-keyboard-unstable-v1, so
// Kumiko Kit demos can be exercised headlessly with deterministic geometry.
// Each invocation connects, performs one self-contained action and exits;
// the compositor releases the virtual device's keys on disconnect.
//
// Commands:
//   key <spec>        e.g. tab, enter, space, backspace, a, ctrl+a,
//                     ctrl+shift+v — press+release with modifiers
//   text <string>     type a string (US layout: a-z A-Z 0-9 and common
//                     punctuation)
//   move <x> <y>      absolute pointer motion (output coordinates)
//   click <button>    left|right|middle — press+release
//   wheel <up|down>   one wheel detent
//   wait <ms>         sleep (no compositor round-trip)

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

#include "virtual-keyboard-unstable-v1-client.h"
#include "wlr-virtual-pointer-unstable-v1-client.h"

namespace {

wl_display* g_display = nullptr;
wl_seat* g_seat = nullptr;
zwlr_virtual_pointer_manager_v1* g_pointer_mgr = nullptr;
zwp_virtual_keyboard_manager_v1* g_keyboard_mgr = nullptr;
zwlr_virtual_pointer_v1* g_pointer = nullptr;
zwp_virtual_keyboard_v1* g_keyboard = nullptr;

const wl_registry_listener kRegistryListener = {
    [](void*, wl_registry* registry, uint32_t name, const char* iface,
       uint32_t version) {
      if (strcmp(iface, wl_seat_interface.name) == 0) {
        g_seat = static_cast<wl_seat*>(wl_registry_bind(
            registry, name, &wl_seat_interface, version < 5 ? version : 5));
      } else if (strcmp(iface,
                        zwlr_virtual_pointer_manager_v1_interface.name) ==
                 0) {
        g_pointer_mgr = static_cast<zwlr_virtual_pointer_manager_v1*>(
            wl_registry_bind(registry, name,
                             &zwlr_virtual_pointer_manager_v1_interface, 1));
      } else if (strcmp(iface,
                        zwp_virtual_keyboard_manager_v1_interface.name) ==
                 0) {
        g_keyboard_mgr = static_cast<zwp_virtual_keyboard_manager_v1*>(
            wl_registry_bind(registry, name,
                             &zwp_virtual_keyboard_manager_v1_interface, 1));
      }
    },
    [](void*, wl_registry*, uint32_t) {},
};

uint32_t now_ms() {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<uint32_t>(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

// xkb modifier masks from the uploaded keymap. wlroots does NOT derive
// modifier state from virtual-keyboard key events; the client must
// declare it via zwp_virtual_keyboard_v1.modifiers.
xkb_mod_mask_t g_mod_ctrl = 0;
xkb_mod_mask_t g_mod_shift = 0;
xkb_mod_mask_t g_mod_alt = 0;
xkb_mod_mask_t g_depressed = 0;

xkb_mod_mask_t mask_for(uint32_t keycode) {
  if (keycode == 29) return g_mod_ctrl;
  if (keycode == 42) return g_mod_shift;
  if (keycode == 56) return g_mod_alt;
  return 0;
}

void send_modifiers() {
  zwp_virtual_keyboard_v1_modifiers(g_keyboard, g_depressed, 0, 0, 0);
}

int create_anon_fd(size_t size) {
#ifdef __FreeBSD__
  int fd = shm_open(SHM_ANON, O_RDWR | O_CLOEXEC, 0600);
#else
  int fd = memfd_create("wlinject", MFD_CLOEXEC);
#endif
  if (fd >= 0 && ftruncate(fd, static_cast<off_t>(size)) < 0) {
    close(fd);
    fd = -1;
  }
  return fd;
}

uint32_t letter_keycode(char c) {
  static const uint32_t kLetter[26] = {
      30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50,
      49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44};
  return kLetter[c - 'a'];
}

// US-layout evdev keycodes.
uint32_t keycode_for(char c, bool& shift) {
  shift = false;
  if (c >= 'a' && c <= 'z') return letter_keycode(c);
  if (c >= 'A' && c <= 'Z') {
    shift = true;
    return letter_keycode(static_cast<char>(c - 'A' + 'a'));
  }
  if (c >= '1' && c <= '9') return static_cast<uint32_t>(c - '1') + 2;
  switch (c) {
    case '0': return 11;
    case ' ': return 57;
    case '.': return 52;
    case ',': return 51;
    case '-': return 12;
    case '=': return 13;
    case '/': return 53;
    case ';': return 39;
    case '\'': return 40;
    case '!': shift = true; return 2;
    case '?': shift = true; return 53;
    case ':': shift = true; return 39;
    case '_': shift = true; return 12;
    case '+': shift = true; return 13;
    case '(': shift = true; return 10;
    case ')': shift = true; return 11;
    default: return 0;
  }
}

uint32_t named_key(const std::string& name, bool& shift) {
  shift = false;
  if (name == "tab") return 15;
  if (name == "enter") return 28;
  if (name == "space") return 57;
  if (name == "backspace") return 14;
  if (name == "escape") return 1;
  if (name == "delete") return 111;
  if (name == "left") return 105;
  if (name == "right") return 106;
  if (name == "up") return 103;
  if (name == "down") return 108;
  if (name == "home") return 102;
  if (name == "end") return 107;
  if (name.size() == 1) return keycode_for(name[0], shift);
  return 0;
}

const uint32_t kKeyLeftCtrl = 29;
const uint32_t kKeyLeftShift = 42;
const uint32_t kKeyLeftAlt = 56;

void press(uint32_t keycode, bool down) {
  zwp_virtual_keyboard_v1_key(g_keyboard, now_ms(), keycode,
                              down ? WL_KEYBOARD_KEY_STATE_PRESSED
                                   : WL_KEYBOARD_KEY_STATE_RELEASED);
  if (xkb_mod_mask_t mask = mask_for(keycode)) {
    g_depressed = down ? (g_depressed | mask) : (g_depressed & ~mask);
    send_modifiers();
  }
}

void tap(uint32_t keycode) {
  press(keycode, true);
  wl_display_flush(g_display);
  usleep(20000);
  press(keycode, false);
  wl_display_flush(g_display);
  usleep(20000);
}

bool init() {
  g_display = wl_display_connect(nullptr);
  if (!g_display) return false;
  wl_registry* registry = wl_display_get_registry(g_display);
  wl_registry_add_listener(registry, &kRegistryListener, nullptr);
  wl_display_roundtrip(g_display);
  return g_seat && g_pointer_mgr && g_keyboard_mgr;
}

void init_keyboard() {
  if (g_keyboard) return;
  g_keyboard = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(
      g_keyboard_mgr, g_seat);
  xkb_context* ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  xkb_keymap* keymap =
      xkb_keymap_new_from_names(ctx, nullptr, XKB_KEYMAP_COMPILE_NO_FLAGS);
  char* str = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
  size_t size = strlen(str) + 1;
  int fd = create_anon_fd(size);
  void* mem = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  memcpy(mem, str, size);
  munmap(mem, size);
  zwp_virtual_keyboard_v1_keymap(
      g_keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, size);
  close(fd);
  free(str);
  g_mod_ctrl = 1u << xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_CTRL);
  g_mod_shift = 1u << xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_SHIFT);
  g_mod_alt = 1u << xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_ALT);
  xkb_keymap_unref(keymap);
  xkb_context_unref(ctx);
}

void init_pointer() {
  if (!g_pointer)
    g_pointer = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(
        g_pointer_mgr, g_seat);
}

int cmd_key(const std::string& spec) {
  bool ctrl = spec.find("ctrl+") != std::string::npos;
  bool shift_mod = spec.find("shift+") != std::string::npos;
  bool alt = spec.find("alt+") != std::string::npos;
  std::string base = spec.substr(spec.rfind('+') == std::string::npos
                                     ? 0
                                     : spec.rfind('+') + 1);
  bool shift_char = false;
  uint32_t keycode = named_key(base, shift_char);
  if (!keycode) {
    fprintf(stderr, "wlinject: unknown key '%s'\n", base.c_str());
    return 1;
  }
  init_keyboard();
  if (ctrl) press(kKeyLeftCtrl, true);
  if (alt) press(kKeyLeftAlt, true);
  if (shift_mod || shift_char) press(kKeyLeftShift, true);
  wl_display_flush(g_display);
  usleep(20000);
  tap(keycode);
  if (shift_mod || shift_char) press(kKeyLeftShift, false);
  if (alt) press(kKeyLeftAlt, false);
  if (ctrl) press(kKeyLeftCtrl, false);
  wl_display_flush(g_display);
  wl_display_roundtrip(g_display);
  return 0;
}

int cmd_text(const std::string& text) {
  init_keyboard();
  for (char c : text) {
    bool shift = false;
    uint32_t keycode = keycode_for(c, shift);
    if (!keycode) {
      fprintf(stderr, "wlinject: no keycode for '%c'\n", c);
      continue;
    }
    if (shift) press(kKeyLeftShift, true);
    tap(keycode);
    if (shift) press(kKeyLeftShift, false);
  }
  wl_display_flush(g_display);
  wl_display_roundtrip(g_display);
  return 0;
}

int cmd_move(int x, int y) {
  init_pointer();
  zwlr_virtual_pointer_v1_motion_absolute(g_pointer, now_ms(),
                                          static_cast<uint32_t>(x),
                                          static_cast<uint32_t>(y), 1280,
                                          720);
  zwlr_virtual_pointer_v1_frame(g_pointer);
  wl_display_flush(g_display);
  wl_display_roundtrip(g_display);
  return 0;
}

int cmd_click(const std::string& which) {
  uint32_t button = which == "right"    ? 0x111
                    : which == "middle" ? 0x112
                                        : 0x110;
  init_pointer();
  zwlr_virtual_pointer_v1_button(g_pointer, now_ms(), button,
                                 WL_POINTER_BUTTON_STATE_PRESSED);
  zwlr_virtual_pointer_v1_frame(g_pointer);
  wl_display_flush(g_display);
  usleep(30000);
  zwlr_virtual_pointer_v1_button(g_pointer, now_ms(), button,
                                 WL_POINTER_BUTTON_STATE_RELEASED);
  zwlr_virtual_pointer_v1_frame(g_pointer);
  wl_display_flush(g_display);
  wl_display_roundtrip(g_display);
  return 0;
}

int cmd_wheel(bool up) {
  init_pointer();
  zwlr_virtual_pointer_v1_axis_discrete(
      g_pointer, now_ms(), WL_POINTER_AXIS_VERTICAL_SCROLL,
      wl_fixed_from_double(up ? -15.0 : 15.0), up ? -1 : 1);
  zwlr_virtual_pointer_v1_frame(g_pointer);
  wl_display_flush(g_display);
  wl_display_roundtrip(g_display);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr,
            "usage: wlinject key <spec> | text <string> | move <x> <y> | "
            "click <button> | wheel <up|down> | wait <ms>\n");
    return 2;
  }
  std::string cmd = argv[1];
  if (cmd == "wait" && argc >= 3) {
    usleep(static_cast<unsigned int>(atoi(argv[2])) * 1000);
    return 0;
  }
  if (!init()) {
    fprintf(stderr, "wlinject: compositor lacks virtual input protocols\n");
    return 1;
  }
  if (cmd == "key" && argc >= 3) return cmd_key(argv[2]);
  if (cmd == "text" && argc >= 3) return cmd_text(argv[2]);
  if (cmd == "move" && argc >= 4)
    return cmd_move(atoi(argv[2]), atoi(argv[3]));
  if (cmd == "click" && argc >= 3) return cmd_click(argv[2]);
  if (cmd == "wheel" && argc >= 3)
    return cmd_wheel(strcmp(argv[2], "up") == 0);
  fprintf(stderr, "wlinject: bad command\n");
  return 2;
}
