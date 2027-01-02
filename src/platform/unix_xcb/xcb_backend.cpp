// Kumiko Kit XCB platform backend (M3) — FreeBSD-first Unix backend.
//
// One shared X connection; each window renders into a Blend2D image and
// presents with xcb_put_image (32bpp ZPixmap into a 24-depth window).
// Keyboard goes through xkbcommon-x11 (same key handling as Wayland will).
// Logical units are DIP; scale comes from Xft.dpi (default 96 → 1.0).

#include <xcb/xcb.h>
#ifdef KUMIKOKIT_HAVE_XCB_XKB
// xcb/xkb.h names two struct fields `explicit`, which C++ reserves.
#define explicit xcb_xkb_explicit
#include <xcb/xkb.h>
#undef explicit
#endif
#ifdef KUMIKOKIT_HAVE_XCB_CURSOR
#include <xcb/xcb_cursor.h>
#endif
#include <xkbcommon/xkbcommon-x11.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../../core/drop_host.h"
#include "../../core/drop_utils.h"
#include "../../raster/blend2d_canvas.h"
#include "../../raster/platform_text.h"
#include "../folder_icon.h"
#include "../unix_common/atspi_bridge.h"
#include "../unix_common/default_font.h"
#include "../unix_common/unix_loop.h"
#include "../unix_common/xkb_keys.h"
#include "../unix_common/xsettings_parse.h"
#include "ibus_ime.h"
#include "kumikokit/app.h"
#include "kumikokit/clipboard.h"
#include "kumikokit/image.h"
#include "kumikokit/measure.h"
#include "kumikokit/ui/tree_row.h"
#include "kumikokit/window.h"
#include "platform/click_counter.h"
#include "platform/window_title.h"

namespace kumiko {
namespace {

using unix::map_keysym;

std::string keysym_text(xkb_keysym_t sym) {
  char buf[32];
  int n = xkb_keysym_to_utf8(sym, buf, sizeof(buf));
  if (n > 0) --n;  // counts the terminating NUL
  if (n <= 0 || static_cast<uint8_t>(buf[0]) < 0x20) return {};
  return std::string(buf, static_cast<size_t>(n));
}

constexpr uint32_t kWindowEventMask =
    XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_KEY_PRESS |
    XCB_EVENT_MASK_KEY_RELEASE | XCB_EVENT_MASK_BUTTON_PRESS |
    XCB_EVENT_MASK_BUTTON_RELEASE | XCB_EVENT_MASK_POINTER_MOTION |
    XCB_EVENT_MASK_LEAVE_WINDOW | XCB_EVENT_MASK_STRUCTURE_NOTIFY |
    XCB_EVENT_MASK_FOCUS_CHANGE;

void refresh_window_mask(xcb_window_t window);

// Test-only instrumentation, exposed through xcb_test_hooks.h.
[[maybe_unused]] int g_xkb_fail_next_rebuild = 0;
uint64_t g_xkb_keymap_rebuild_count = 0;

#ifdef KUMIKOKIT_HAVE_XCB_XKB
constexpr uint16_t kXkbEvents =
    XCB_XKB_EVENT_TYPE_NEW_KEYBOARD_NOTIFY | XCB_XKB_EVENT_TYPE_MAP_NOTIFY;
constexpr uint16_t kXkbMapParts =
    XCB_XKB_MAP_PART_KEY_TYPES | XCB_XKB_MAP_PART_KEY_SYMS |
    XCB_XKB_MAP_PART_MODIFIER_MAP | XCB_XKB_MAP_PART_VIRTUAL_MODS |
    XCB_XKB_MAP_PART_VIRTUAL_MOD_MAP;
uint64_t g_xkb_keymap_generation = 0;
// Bound the per-window (keyval, keycode) generation history. A new pair at
// the limit drops the lowest-sorted pair.
constexpr size_t kMaxKeyRequestGenerations = 1024;
#endif

struct XcbState {
  xcb_connection_t* conn = nullptr;
  xcb_screen_t* screen = nullptr;
  xcb_atom_t wm_protocols = XCB_ATOM_NONE;
  xcb_atom_t wm_delete_window = XCB_ATOM_NONE;
  float scale = 1.0f;

  xkb_context* xkb_ctx = nullptr;
  xkb_keymap* keymap = nullptr;
  xkb_state* xkb_st = nullptr;
  int32_t xkb_device_id = -1;
#ifdef KUMIKOKIT_HAVE_XCB_XKB
  uint8_t xkb_event_base = 0;
  bool xkb_stale = false;
#endif
  xcb_cursor_t cursor_resize_h = XCB_NONE;
  xcb_cursor_t cursor_resize_v = XCB_NONE;

  // CLIPBOARD selection state. clip_win is an unmapped 1x1 window used as
  // selection owner and convert requestor (standard toolkit practice).
  xcb_window_t clip_win = 0;
  xcb_atom_t atom_clipboard = XCB_ATOM_NONE;
  xcb_atom_t atom_targets = XCB_ATOM_NONE;
  xcb_atom_t atom_timestamp = XCB_ATOM_NONE;
  xcb_atom_t atom_utf8 = XCB_ATOM_NONE;
  xcb_atom_t atom_property = XCB_ATOM_NONE;
  xcb_atom_t atom_xsettings_s0 = XCB_ATOM_NONE;
  xcb_atom_t atom_xsettings_settings = XCB_ATOM_NONE;
  xcb_window_t xsettings_win = 0;

  // XDND drag-and-drop state. Reads own hidden requestor windows so an
  // incremental selection transfer never uses a blocking clipboard wait.
  xcb_atom_t atom_xdnd_aware = XCB_ATOM_NONE;
  xcb_atom_t atom_xdnd_enter = XCB_ATOM_NONE;
  xcb_atom_t atom_xdnd_position = XCB_ATOM_NONE;
  xcb_atom_t atom_xdnd_status = XCB_ATOM_NONE;
  xcb_atom_t atom_xdnd_leave = XCB_ATOM_NONE;
  xcb_atom_t atom_xdnd_drop = XCB_ATOM_NONE;
  xcb_atom_t atom_xdnd_finished = XCB_ATOM_NONE;
  xcb_atom_t atom_xdnd_selection = XCB_ATOM_NONE;
  xcb_atom_t atom_xdnd_type_list = XCB_ATOM_NONE;
  xcb_atom_t atom_xdnd_action_copy = XCB_ATOM_NONE;
  xcb_atom_t atom_uri_list = XCB_ATOM_NONE;
  xcb_atom_t atom_text_plain_utf8 = XCB_ATOM_NONE;
  xcb_atom_t atom_dnd_property = XCB_ATOM_NONE;

  struct XdndSession {
    xcb_window_t source = 0;
    xcb_window_t target = 0;
    uint8_t version = 0;
    std::vector<xcb_atom_t> types;
    bool files = false;
    bool text = false;
    xcb_timestamp_t time = 0;
    DropKind accepted_kind = DropKind::None;
    Point position{};
  };
  XdndSession xdnd;
  bool xdnd_active = false;

  struct XdndRead {
    uint64_t id = 0;
    uint64_t token = 0;
    bool raw = false;
    detail::DropHostHooks hooks;
    xcb_window_t target = 0;
    xcb_window_t source = 0;
    xcb_window_t requestor = 0;
    xcb_atom_t property = XCB_ATOM_NONE;
    xcb_atom_t requested_type = XCB_ATOM_NONE;
    DropKind kind = DropKind::None;
    Point position{};
    std::string data;
    bool incr = false;
    bool selection_notified = false;
    TimerId timer = 0;
  };
  std::map<uint64_t, XdndRead> xdnd_reads;
  std::map<xcb_window_t, uint64_t> xdnd_read_requestors;
  uint64_t next_xdnd_read_id = 0;
  std::map<xcb_window_t, int> xdnd_source_watches;
  std::string active_icon_theme;
  platform::ClickCounter click_counter;
  uint32_t double_click_ms = platform::kDefaultDoubleClickTimeMs;
  float double_click_distance = platform::kDefaultDoubleClickDistance;
  std::string sel_text;
  bool sel_owned = false;
  xcb_atom_t atom_incr = XCB_ATOM_NONE;
  // Selection data too large for one property, sent chunk by chunk as the
  // requestor deletes the property (ICCCM INCR). Keyed by requestor window
  // and property.
  struct OutgoingTransfer {
    xcb_atom_t type = XCB_ATOM_NONE;
    std::string data;
    size_t offset = 0;
  };
  std::map<std::pair<xcb_window_t, xcb_atom_t>, OutgoingTransfer> transfers;

  std::map<xcb_window_t, class XcbWindow*> windows;
  platform::ibus::Ime ibus;
  xcb_window_t focused_win = 0;
  xcb_window_t ime_win = 0;
  IMETarget* ime_target = nullptr;
  bool ime_active = false;
  bool ime_composing_seen = false;
  uint32_t ime_preedit_mode = 0;
  std::string ime_preedit_text;
  uintptr_t atspi_active_key = 0;
  uintptr_t pending_focus_key = 0;
  bool in_dispatch = false;
  // Events that arrived while a clipboard read was waiting for its reply;
  // the loop dispatches them before newer ones.
  std::deque<xcb_generic_event_t*> deferred;
  std::atomic<bool> quit{false};

  // Payload bytes that fit in one request, with room for the request header.
  size_t max_payload() const {
    return static_cast<size_t>(xcb_get_maximum_request_length(conn)) * 4 - 64;
  }

  xcb_atom_t intern(const char* name) {
    xcb_intern_atom_cookie_t ck =
        xcb_intern_atom(conn, 0, strlen(name), name);
    xcb_intern_atom_reply_t* reply =
        xcb_intern_atom_reply(conn, ck, nullptr);
    xcb_atom_t atom = reply ? reply->atom : XCB_ATOM_NONE;
    free(reply);
    return atom;
  }

  float read_xft_dpi() {
    xcb_get_property_cookie_t ck = xcb_get_property(
        conn, 0, screen->root, XCB_ATOM_RESOURCE_MANAGER, XCB_ATOM_STRING, 0,
        4096);
    xcb_get_property_reply_t* reply =
        xcb_get_property_reply(conn, ck, nullptr);
    float dpi = 96.0f;
    if (reply) {
      const char* data =
          static_cast<const char*>(xcb_get_property_value(reply));
      int len = xcb_get_property_value_length(reply);
      std::string res(data, len);
      size_t pos = res.find("Xft.dpi:");
      if (pos != std::string::npos)
        dpi = strtof(res.c_str() + pos + 8, nullptr);
      free(reply);
    }
    return dpi > 0 ? dpi : 96.0f;
  }

  // Reads Net/IconThemeName, Net/DoubleClickTime and
  // Net/DoubleClickDistance from the XSETTINGS manager window. Returns true
  // when the active theme changed since the previous read.
  bool update_xsettings_theme() {
    if (!conn || atom_xsettings_s0 == XCB_ATOM_NONE) return false;
    if (!xsettings_win) {
      xcb_get_selection_owner_cookie_t ck =
          xcb_get_selection_owner(conn, atom_xsettings_s0);
      xcb_get_selection_owner_reply_t* reply =
          xcb_get_selection_owner_reply(conn, ck, nullptr);
      if (!reply) return false;
      xsettings_win = reply->owner;
      free(reply);
      if (!xsettings_win) return false;
      refresh_window_mask(xsettings_win);
    }
    if (atom_xsettings_settings == XCB_ATOM_NONE) return false;
    xcb_get_property_cookie_t ck = xcb_get_property(
        conn, 0, xsettings_win, atom_xsettings_settings, XCB_ATOM_ANY, 0,
        1 << 20);
    xcb_get_property_reply_t* reply =
        xcb_get_property_reply(conn, ck, nullptr);
    if (!reply) return false;
    std::string theme;
    uint32_t click_ms = platform::kDefaultDoubleClickTimeMs;
    float click_distance = platform::kDefaultDoubleClickDistance;
    if (reply->format == 8) {
      xsettings::Settings settings;
      xsettings::parse_settings(
          static_cast<const uint8_t*>(xcb_get_property_value(reply)),
          static_cast<size_t>(xcb_get_property_value_length(reply)),
          &settings);
      theme = std::move(settings.icon_theme);
      if (settings.has_double_click_time &&
          settings.double_click_time_ms > 0)
        click_ms = static_cast<uint32_t>(settings.double_click_time_ms);
      if (settings.has_double_click_distance)
        click_distance = static_cast<float>(settings.double_click_distance);
    }
    free(reply);
    double_click_ms = click_ms;
    double_click_distance = click_distance;
    const bool changed = theme != active_icon_theme;
    active_icon_theme = theme;
    platform::set_freedesktop_icon_theme(theme);
    return changed;
  }

  // Leaves no half-initialized connection behind, so a later attempt starts
  // from scratch.
  bool init() {
    if (connect()) return true;
    if (xkb_st) xkb_state_unref(xkb_st);
    if (keymap) xkb_keymap_unref(keymap);
    if (xkb_ctx) xkb_context_unref(xkb_ctx);
    xkb_st = nullptr;
    keymap = nullptr;
    xkb_ctx = nullptr;
    xkb_device_id = -1;
#ifdef KUMIKOKIT_HAVE_XCB_XKB
    xkb_event_base = 0;
    xkb_stale = false;
#endif
    xcb_disconnect(conn);
    conn = nullptr;
    screen = nullptr;
    xsettings_win = 0;
    return false;
  }

#ifdef KUMIKOKIT_HAVE_XCB_XKB
  // Build the replacement pair first so a failure leaves the current keymap
  // and state in service.
  bool rebuild_keymap() {
    if (!conn || !xkb_ctx || xkb_device_id < 0) return false;
    if (g_xkb_fail_next_rebuild == 1) {
      g_xkb_fail_next_rebuild = 0;
      return false;
    }
    xkb_keymap* next_keymap = xkb_x11_keymap_new_from_device(
        xkb_ctx, conn, xkb_device_id, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!next_keymap) return false;
    if (g_xkb_fail_next_rebuild == 2) {
      g_xkb_fail_next_rebuild = 0;
      xkb_keymap_unref(next_keymap);
      return false;
    }
    xkb_state* next_state =
        xkb_x11_state_new_from_device(next_keymap, conn, xkb_device_id);
    if (!next_state) {
      xkb_keymap_unref(next_keymap);
      return false;
    }
    xkb_keymap* old_keymap = keymap;
    xkb_state* old_state = xkb_st;
    keymap = next_keymap;
    xkb_st = next_state;
    if (old_state) xkb_state_unref(old_state);
    if (old_keymap) xkb_keymap_unref(old_keymap);
    ++g_xkb_keymap_generation;
    ++g_xkb_keymap_rebuild_count;
    return true;
  }

  void ensure_keymap() {
    if (!xkb_stale) return;
    // A failed rebuild is retried at the next layout change, not every key.
    xkb_stale = false;
    rebuild_keymap();
  }

  void note_keymap_changed() { xkb_stale = true; }
#else
  void ensure_keymap() {}
#endif

  bool connect() {
    conn = xcb_connect(nullptr, nullptr);
    if (xcb_connection_has_error(conn)) return false;
    const xcb_setup_t* setup = xcb_get_setup(conn);
    xcb_screen_iterator_t it = xcb_setup_roots_iterator(setup);
    if (!it.rem) return false;
    screen = it.data;

    wm_protocols = intern("WM_PROTOCOLS");
    wm_delete_window = intern("WM_DELETE_WINDOW");
    atom_clipboard = intern("CLIPBOARD");
    atom_targets = intern("TARGETS");
    atom_timestamp = intern("TIMESTAMP");
    atom_utf8 = intern("UTF8_STRING");
    atom_property = intern("KUMIKOKIT_CLIPBOARD");
    atom_incr = intern("INCR");
    atom_xsettings_s0 = intern("_XSETTINGS_S0");
    atom_xsettings_settings = intern("_XSETTINGS_SETTINGS");
    atom_xdnd_aware = intern("XdndAware");
    atom_xdnd_enter = intern("XdndEnter");
    atom_xdnd_position = intern("XdndPosition");
    atom_xdnd_status = intern("XdndStatus");
    atom_xdnd_leave = intern("XdndLeave");
    atom_xdnd_drop = intern("XdndDrop");
    atom_xdnd_finished = intern("XdndFinished");
    atom_xdnd_selection = intern("XdndSelection");
    atom_xdnd_type_list = intern("XdndTypeList");
    atom_xdnd_action_copy = intern("XdndActionCopy");
    atom_uri_list = intern("text/uri-list");
    atom_text_plain_utf8 = intern("text/plain;charset=utf-8");
    atom_dnd_property = intern("KUMIKOKIT_DND");
    scale = read_xft_dpi() / 96.0f;
#ifdef KUMIKOKIT_HAVE_XCB_CURSOR
    if (xcb_cursor_context_t* cursor_ctx = nullptr;
        xcb_cursor_context_new(conn, screen, &cursor_ctx) >= 0) {
      cursor_resize_h = xcb_cursor_load_cursor(cursor_ctx, "ew-resize");
      if (cursor_resize_h == XCB_NONE)
        cursor_resize_h = xcb_cursor_load_cursor(cursor_ctx,
                                                 "sb_h_double_arrow");
      cursor_resize_v = xcb_cursor_load_cursor(cursor_ctx, "ns-resize");
      if (cursor_resize_v == XCB_NONE)
        cursor_resize_v = xcb_cursor_load_cursor(cursor_ctx,
                                                 "sb_v_double_arrow");
      xcb_cursor_context_free(cursor_ctx);
    }
#endif

    // Property changes report the chunks of an incoming INCR transfer.
    const uint32_t clip_events = XCB_EVENT_MASK_PROPERTY_CHANGE;
    clip_win = xcb_generate_id(conn);
    xcb_create_window(conn, XCB_COPY_FROM_PARENT, clip_win, screen->root, -10,
                      -10, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
                      screen->root_visual, XCB_CW_EVENT_MASK, &clip_events);
    update_xsettings_theme();

    xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!xkb_ctx) return false;
    uint16_t major = 0, minor = 0;
    uint8_t base_event = 0, base_error = 0;
    if (xkb_x11_setup_xkb_extension(conn, XKB_X11_MIN_MAJOR_XKB_VERSION,
                                    XKB_X11_MIN_MINOR_XKB_VERSION,
                                    XKB_X11_SETUP_XKB_EXTENSION_NO_FLAGS,
                                    &major, &minor, &base_event,
                                    &base_error) != 1)
      return false;
#ifdef KUMIKOKIT_HAVE_XCB_XKB
    // Repeated keys arrive as KeyPress alone (no synthetic KeyRelease) with
    // the key already tracked as down by the window.
    if (const xcb_query_extension_reply_t* ext =
            xcb_get_extension_data(conn, &xcb_xkb_id);
        ext && ext->present) {
      const uint32_t flag =
          XCB_XKB_PER_CLIENT_FLAG_DETECTABLE_AUTO_REPEAT;
      xcb_generic_error_t* error = nullptr;
      xcb_xkb_per_client_flags_cookie_t cookie = xcb_xkb_per_client_flags(
          conn, XCB_XKB_ID_USE_CORE_KBD, flag, flag, 0, 0, 0);
      if (auto* reply =
              xcb_xkb_per_client_flags_reply(conn, cookie, &error))
        free(reply);
      free(error);
    }
#endif
    xkb_device_id = xkb_x11_get_core_keyboard_device_id(conn);
    if (xkb_device_id < 0) return false;
    keymap = xkb_x11_keymap_new_from_device(xkb_ctx, conn, xkb_device_id,
                                            XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!keymap) return false;
    xkb_st = xkb_x11_state_new_from_device(keymap, conn, xkb_device_id);
    if (!xkb_st) return false;
#ifdef KUMIKOKIT_HAVE_XCB_XKB
    xkb_event_base = base_event;
    xcb_xkb_select_events_details_t details{};
    details.affectNewKeyboard = XCB_XKB_NKN_DETAIL_KEYCODES;
    details.newKeyboardDetails = XCB_XKB_NKN_DETAIL_KEYCODES;
    xcb_void_cookie_t select_cookie = xcb_xkb_select_events_aux_checked(
        conn, xkb_device_id, kXkbEvents, 0, 0, kXkbMapParts, kXkbMapParts,
        &details);
    if (xcb_generic_error_t* error =
            xcb_request_check(conn, select_cookie)) {
      free(error);
      xkb_event_base = 0;
    }
    xkb_stale = false;
#endif
    return true;
  }
};

XcbState g;

void sync_ime_state();
bool ime_target_allows_keys();
void xdnd_window_destroyed(xcb_window_t win);

void clear_ime_preedit_signal() {
  g.ime_preedit_mode = 0;
  g.ime_preedit_text.clear();
}

void sync_atspi_focus() {
  const uintptr_t desired = g.pending_focus_key;
  if (desired == g.atspi_active_key) return;
  if (desired != 0)
    platform::atspi::set_active_window(desired);
  else if (g.atspi_active_key != 0)
    platform::atspi::clear_active_window(g.atspi_active_key);
  g.atspi_active_key = desired;
}

class XcbWindow final : public Window {
 public:
  XcbWindow(const WindowDesc& desc, WindowDelegate& delegate)
      : delegate_(delegate) {
    canvas_->set_default_font_path(platform::default_ui_font_path());

    win_ = xcb_generate_id(g.conn);
    int w_px = static_cast<int>(desc.width * g.scale);
    int h_px = static_cast<int>(desc.height * g.scale);
    w_px_ = w_px;
    h_px_ = h_px;
    uint32_t values[] = {g.screen->white_pixel, kWindowEventMask};
    xcb_create_window(g.conn, XCB_COPY_FROM_PARENT, win_, g.screen->root, 0, 0,
                      w_px, h_px, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
                      g.screen->root_visual,
                      XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, values);

    gc_ = xcb_generate_id(g.conn);
    xcb_create_gc(g.conn, gc_, win_, 0, nullptr);

    net_wm_name_atom_ = g.intern("_NET_WM_NAME");
    utf8_string_atom_ = g.intern("UTF8_STRING");
    if (g.atom_xdnd_aware != XCB_ATOM_NONE) {
      uint32_t xdnd_version = 5;
      xcb_change_property(g.conn, XCB_PROP_MODE_REPLACE, win_,
                          g.atom_xdnd_aware, XCB_ATOM_ATOM, 32, 1,
                          &xdnd_version);
    }
    apply_title(platform::sanitize_window_title(desc.title));
    xcb_change_property(g.conn, XCB_PROP_MODE_REPLACE, win_, g.wm_protocols,
                        XCB_ATOM_ATOM, 32, 1, &g.wm_delete_window);
    apply_icon(desc);
    if (desc.dialog) {
      dialog_ = true;
      if (desc.owner_handle) {
        xcb_window_t owner = static_cast<xcb_window_t>(desc.owner_handle);
        xcb_change_property(g.conn, XCB_PROP_MODE_REPLACE, win_,
                            g.intern("WM_TRANSIENT_FOR"), XCB_ATOM_WINDOW, 32,
                            1, &owner);
        // A window manager reparents the owner into its frame, so the owner
        // position has to be translated to root coordinates.
        xcb_get_geometry_cookie_t ck = xcb_get_geometry(g.conn, owner);
        xcb_translate_coordinates_cookie_t origin_ck =
            xcb_translate_coordinates(g.conn, owner, g.screen->root, 0, 0);
        xcb_get_geometry_reply_t* geom =
            xcb_get_geometry_reply(g.conn, ck, nullptr);
        xcb_translate_coordinates_reply_t* origin =
            xcb_translate_coordinates_reply(g.conn, origin_ck, nullptr);
        if (geom && origin) {
          int x = origin->dst_x + (static_cast<int>(geom->width) - w_px) / 2;
          int y = origin->dst_y + (static_cast<int>(geom->height) - h_px) / 2;
          uint32_t coords[] = {
              static_cast<uint32_t>(x > 0 ? x : 0),
              static_cast<uint32_t>(y > 0 ? y : 0),
          };
          xcb_configure_window(g.conn, win_,
                               XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y,
                               coords);
        }
        free(geom);
        free(origin);
      }
      xcb_atom_t wt = g.intern("_NET_WM_WINDOW_TYPE");
      xcb_atom_t dlg = g.intern("_NET_WM_WINDOW_TYPE_DIALOG");
      if (wt != XCB_ATOM_NONE && dlg != XCB_ATOM_NONE) {
        xcb_change_property(g.conn, XCB_PROP_MODE_REPLACE, win_, wt,
                            XCB_ATOM_ATOM, 32, 1, &dlg);
      }
    }

    g.windows[win_] = this;
  }

  ~XcbWindow() override { destroy(); }

  void destroy() {
    if (!win_) return;
    const xcb_window_t win = win_;
    bool leave_ibus = false;
    if (g.ime_win == win) {
      g.ime_active = false;
      g.ime_win = 0;
      g.ime_target = nullptr;
      g.ime_composing_seen = false;
      clear_ime_preedit_signal();
      leave_ibus = true;
    }
    if (g.focused_win == win) g.focused_win = 0;
    const uintptr_t key = static_cast<uintptr_t>(win);
    if (g.pending_focus_key == key) g.pending_focus_key = 0;
    if (g.atspi_active_key == key) {
      platform::atspi::clear_active_window(key);
      g.atspi_active_key = 0;
    }
    platform::atspi::remove_window(key);
    xdnd_window_destroyed(win);
    g.windows.erase(win);
    xcb_free_gc(g.conn, gc_);
    xcb_destroy_window(g.conn, win);
    xcb_flush(g.conn);
    win_ = 0;
    if (leave_ibus) g.ibus.focus_out();
    if (!g.in_dispatch) sync_atspi_focus();
    if (g.windows.empty()) g.quit = true;
  }

  void set_cursor(CursorShape shape) override {
    if (!win_ || !g.conn) return;
    xcb_cursor_t cursor = XCB_NONE;
    if (shape == CursorShape::ResizeHorizontal)
      cursor = g.cursor_resize_h;
    else if (shape == CursorShape::ResizeVertical)
      cursor = g.cursor_resize_v;
    xcb_change_window_attributes(g.conn, win_, XCB_CW_CURSOR, &cursor);
    xcb_flush(g.conn);
  }

  void apply_icon(const WindowDesc& desc) {
    if (!win_ || desc.icon_png.empty()) return;
    auto image = Image::decode(desc.icon_png.data(), desc.icon_png.size());
    if (!image || image->empty()) return;
    const int width = static_cast<int>(image->size().w);
    const int height = static_cast<int>(image->size().h);
    if (width <= 0 || height <= 0) return;
    const std::vector<uint8_t> rgba = image->rgba();
    if (rgba.size() != static_cast<size_t>(width) * height * 4) return;

    // An over-long request closes the connection.
    if (rgba.size() + 2 * sizeof(uint32_t) > g.max_payload()) return;

    std::vector<uint32_t> data(2 + static_cast<size_t>(width) * height);
    data[0] = static_cast<uint32_t>(width);
    data[1] = static_cast<uint32_t>(height);
    for (size_t i = 0; i < static_cast<size_t>(width) * height; ++i) {
      const uint32_t r = rgba[i * 4 + 0];
      const uint32_t g = rgba[i * 4 + 1];
      const uint32_t b = rgba[i * 4 + 2];
      const uint32_t a = rgba[i * 4 + 3];
      data[2 + i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
    xcb_change_property(g.conn, XCB_PROP_MODE_REPLACE, win_,
                        g.intern("_NET_WM_ICON"), XCB_ATOM_CARDINAL, 32,
                        static_cast<uint32_t>(data.size()), data.data());
  }

  void show() override {
    if (!win_) return;
    xcb_map_window(g.conn, win_);
    update_origin();
    if (dialog_)
      xcb_set_input_focus(g.conn, XCB_INPUT_FOCUS_PARENT, win_,
                          XCB_CURRENT_TIME);
    xcb_flush(g.conn);
  }

  void close() override {
    const xcb_window_t win = win_;
    if (!win) return;
    cancel_ime_for_close();
    // The target's cancel callback may have deleted this window.
    auto it = g.windows.find(win);
    if (it != g.windows.end()) it->second->destroy();
  }

  void set_title(std::string_view title) override {
    if (!win_ || !g.conn) return;
    const std::string clean = platform::sanitize_window_title(title);
    if (clean == title_) return;
    apply_title(clean);
  }

  // The loop paints once after the current callbacks finish, however many
  // changes they made.
  void invalidate() override { dirty_ = true; }

  void paint_if_dirty() {
    if (!dirty_) return;
    dirty_ = false;
    if (!paint()) return;
    // Painting may ask for another frame; take it on the next iteration so
    // input and timers get their turn.
    if (dirty_) unix::wake_loop();
  }

  Size client_size() const override {
    return {static_cast<float>(w_px_) / g.scale,
            static_cast<float>(h_px_) / g.scale};
  }

  float scale_factor() const override { return g.scale; }
  uintptr_t native_handle() const override {
    return static_cast<uintptr_t>(win_);
  }

  void update_origin() {
    if (!g.conn || !win_) return;
    xcb_translate_coordinates_cookie_t ck =
        xcb_translate_coordinates(g.conn, win_, g.screen->root, 0, 0);
    xcb_translate_coordinates_reply_t* reply =
        xcb_translate_coordinates_reply(g.conn, ck, nullptr);
    if (reply) {
      origin_x_ = reply->dst_x;
      origin_y_ = reply->dst_y;
      free(reply);
    }
  }

  void on_configure(int w, int h) {
    update_origin();
    dirty_ = true;
    if (w > 0 && h > 0 && (w != w_px_ || h != h_px_)) {
      w_px_ = w;
      h_px_ = h;
      delegate_.on_resize(client_size());
    }
  }

  // Returns false when the delegate closed or deleted this window, which must
  // then not be touched.
  bool paint() {
    if (!win_ || w_px_ <= 0 || h_px_ <= 0) return true;
    // Held here because the delegate may delete this window while painting.
    const auto canvas = canvas_;
    if (!canvas->attach(w_px_, h_px_, g.scale)) return true;
    const xcb_window_t win = win_;
    canvas->begin_frame();
    delegate_.on_paint(*canvas);
    canvas->end_frame();
    if (!g.windows.count(win)) return false;
    if (platform::atspi::enabled()) {
      platform::atspi::publish_window(
          static_cast<uintptr_t>(win_), &delegate_, title_, origin_x_,
          origin_y_, g.scale, delegate_.on_a11y_snapshot());
    }

    BLImageData data;
    bl_image_get_data(&canvas->image(), &data);
    // Blend2D pads rows to its alloc alignment; repack when the stride
    // is not tight or put_image shears the image.
    const size_t packed = static_cast<size_t>(w_px_) * 4;
    const uint8_t* bits = static_cast<const uint8_t*>(data.pixel_data);
    if (static_cast<size_t>(data.stride) != packed) {
      present_scratch_.resize(packed * h_px_);
      for (int y = 0; y < h_px_; ++y)
        memcpy(present_scratch_.data() + y * packed,
               bits + static_cast<size_t>(y) * data.stride, packed);
      bits = present_scratch_.data();
    }
    // A large window does not fit in one request, and an over-long request
    // closes the connection, so the image goes out in bands of whole rows.
    const int band_rows = static_cast<int>(
        std::clamp<size_t>(g.max_payload() / packed, 1, h_px_));
    for (int y = 0; y < h_px_; y += band_rows) {
      const int rows = std::min(band_rows, h_px_ - y);
      xcb_put_image(g.conn, XCB_IMAGE_FORMAT_Z_PIXMAP, win_, gc_, w_px_, rows,
                    0, static_cast<int16_t>(y), 0, 24,
                    static_cast<uint32_t>(packed * rows),
                    bits + static_cast<size_t>(y) * packed);
    }
    xcb_flush(g.conn);
    return true;
  }

  // `state` is the server's modifier state just before the event. Taking it
  // from every event keeps modifiers right across focus changes, where the
  // release goes to another client.
  void on_key(uint8_t detail, uint16_t state, bool pressed) {
    g.ensure_keymap();
    xkb_keycode_t keycode = detail;  // X keycodes are xkb keycodes
    xkb_state_update_mask(g.xkb_st, state & 0xff, 0, 0, 0, 0,
                          (state >> 13) & 3);
    const xcb_window_t win = win_;
    const bool ctrl = mod_active(XKB_MOD_NAME_CTRL);
    const bool alt = mod_active(XKB_MOD_NAME_ALT);
    const bool shift = mod_active(XKB_MOD_NAME_SHIFT);
    const bool was_down = keys_down_[detail];
#ifdef KUMIKOKIT_HAVE_XCB_XKB
    const bool keep_pressed =
        was_down && keys_down_gen_[detail] != g_xkb_keymap_generation;
    const uint64_t key_generation =
        keep_pressed ? keys_down_gen_[detail] : g_xkb_keymap_generation;
    const xkb_keysym_t sym =
        keep_pressed ? keys_down_sym_[detail]
                     : xkb_state_key_get_one_sym(g.xkb_st, keycode);
#else
    const bool keep_pressed = false;
    const xkb_keysym_t sym = xkb_state_key_get_one_sym(g.xkb_st, keycode);
#endif
    const bool repeat = pressed && was_down;
#ifdef KUMIKOKIT_HAVE_XCB_XKB
    if (pressed && !was_down) {
      keys_down_sym_[detail] = sym;
      keys_down_gen_[detail] = g_xkb_keymap_generation;
    } else if (!pressed) {
      keys_down_sym_[detail] = 0;
      keys_down_gen_[detail] = 0;
    }
#endif
    keys_down_[detail] = pressed;
    const KeyEvent event{pressed ? KeyKind::Down : KeyKind::Up, 0,
                         map_keysym(sym), ctrl, alt, shift, ctrl, repeat};
    std::string chars;
    if (pressed && !ctrl && !alt) {
      if (keep_pressed) {
        chars = keysym_text(sym);
      } else {
        char buf[32];
        const int n =
            xkb_state_key_get_utf8(g.xkb_st, keycode, buf, sizeof(buf));
        if (n > 0 && static_cast<uint8_t>(buf[0]) >= 0x20)
          chars.assign(buf, static_cast<size_t>(n));
      }
    }

    sync_ime_state();
    if (!g.windows.count(win)) return;
    IMETarget* ime_target = delegate_.ime_target();
    if ((g.ime_active && g.ime_win == win && g.ibus.available() &&
         ime_target != nullptr && !ime_target->ime_is_password()) ||
        g.ibus.has_pending_keys()) {
      const bool composing_before =
          ime_target != nullptr && ime_target->ime_composing();
      const bool space_repeat = delegate_.note_ime_key(event);
      if (!g.windows.count(win)) return;
      platform::ibus::KeyRequest request;
      request.window = win;
      request.keyval = sym;
      request.keycode = detail >= 8 ? detail - 8 : detail;
      request.state = static_cast<uint32_t>(state) |
                      (pressed ? 0u : (1u << 30));
      request.event = event;
      request.text = std::move(chars);
      request.drop_space_repeat = space_repeat && !composing_before;
#ifdef KUMIKOKIT_HAVE_XCB_XKB
      record_key_request_generation(request.keyval, request.keycode,
                                    key_generation);
#endif
      g.ibus.queue_key(std::move(request));
      return;
    }

    deliver_key(event, chars);
  }

  void deliver_key(const KeyEvent& event, std::string_view text) {
    const xcb_window_t win = win_;
    delegate_.on_key(event);
    if (!g.windows.count(win)) return;
    if (!text.empty()) {
      unix::emit_utf8_chars(
          delegate_, text.data(), static_cast<int>(text.size()), event.ctrl,
          event.alt, event.shift,
          [win] { return g.windows.count(win) != 0; });
    }
  }

  void deliver_forwarded_key(uint32_t keyval, uint32_t keycode,
                             uint32_t state, bool repeat) {
    const bool pressed = (state & (1u << 30)) == 0;
    bool layout_changed = false;
#ifdef KUMIKOKIT_HAVE_XCB_XKB
    g.ensure_keymap();
    const auto generation =
        key_request_generations_.find({keyval, keycode});
    layout_changed =
        generation != key_request_generations_.end() &&
        generation->second != g_xkb_keymap_generation;
#endif
    xkb_state_update_mask(g.xkb_st, state & 0xff, 0, 0, 0, 0,
                          (state >> 13) & 3);
    const bool ctrl = mod_active(XKB_MOD_NAME_CTRL);
    const bool alt = mod_active(XKB_MOD_NAME_ALT);
    const bool shift = mod_active(XKB_MOD_NAME_SHIFT);
    const KeyEvent event{pressed ? KeyKind::Down : KeyKind::Up, 0,
                         map_keysym(static_cast<xkb_keysym_t>(keyval)), ctrl,
                         alt, shift, ctrl, repeat};
    std::string chars;
    if (pressed && !ctrl && !alt) {
      const xkb_keycode_t xcode =
          static_cast<xkb_keycode_t>(keycode) + 8;
      char buf[32];
      const int n =
          xkb_state_key_get_utf8(g.xkb_st, xcode, buf, sizeof(buf));
      if (layout_changed || n <= 0) {
        chars = keysym_text(static_cast<xkb_keysym_t>(keyval));
      } else if (static_cast<uint8_t>(buf[0]) >= 0x20) {
        chars.assign(buf, static_cast<size_t>(n));
      }
    }
    deliver_key(event, chars);
  }

  IMETarget* ime_target() { return delegate_.ime_target(); }
  WindowDelegate& window_delegate() { return delegate_; }
  DropKind deliver_drag(const DragInfo& info) {
    return delegate_.on_drag(info);
  }
  void deliver_drag_leave() { delegate_.on_drag_leave(); }
  xcb_window_t win_id() const { return win_; }
  int origin_x() const { return origin_x_; }
  int origin_y() const { return origin_y_; }

  void cancel_ime_composition() {
    if (IMETarget* ime = delegate_.ime_target()) {
      if (ime->ime_composing()) ime->ime_composition_cancel();
    }
  }

  // Ends the composition before a backend event changes the caret or focus.
  // Mode 1 commits the shown preedit into this target where it was composed;
  // other modes cancel. Callbacks may delete this window.
  void end_ime_composition() {
    const xcb_window_t win = win_;
    IMETarget* ime = delegate_.ime_target();
    if (!ime) {
      if (g.ime_win == win) clear_ime_preedit_signal();
      return;
    }
    const bool composing = ime->ime_composing();
    if (!composing) {
      if (g.ime_win == win) clear_ime_preedit_signal();
      return;
    }
    const bool active = g.ime_win == win;
    const bool commit = active && g.ime_preedit_mode == 1 &&
                        !g.ime_preedit_text.empty() &&
                        !ime->ime_is_password();
    std::string preedit;
    if (commit) preedit = g.ime_preedit_text;
    if (active) clear_ime_preedit_signal();
    if (commit)
      ime->ime_composition_commit(preedit);
    else
      ime->ime_composition_cancel();
  }

  void cancel_ime_for_close() {
    if (g.ime_win != win_) return;
    g.ime_active = false;
    g.ime_win = 0;
    g.ime_target = nullptr;
    g.ime_composing_seen = false;
    clear_ime_preedit_signal();
    cancel_ime_composition();
    g.ibus.focus_out();
  }

  void apply_preedit(bool visible, std::string_view text, size_t caret,
                     uint32_t mode) {
    const xcb_window_t win = win_;
    if (!visible || text.empty()) {
      if (IMETarget* ime = delegate_.ime_target()) {
        if (ime->ime_composing()) ime->ime_composition_cancel();
      }
      if (g.ime_win == win) {
        g.ime_composing_seen = false;
        clear_ime_preedit_signal();
      }
      return;
    }
    IMETarget* ime = delegate_.ime_target();
    if (!ime) return;
    if (!ime->ime_composing()) {
      ime->ime_composition_begin();
      if (!g.windows.count(win) || delegate_.ime_target() != ime) return;
    }
    IMEComposition comp;
    comp.text.assign(text);
    comp.caret = std::min(caret, comp.text.size());
    ime->ime_composition_update(comp);
    if (g.ime_win == win && g.windows.count(win) &&
        delegate_.ime_target() == ime) {
      g.ime_composing_seen = true;
      g.ime_preedit_mode = mode;
      g.ime_preedit_text.assign(text);
    }
  }

  void apply_commit(std::string_view text) {
    const xcb_window_t win = win_;
    if (g.ime_win == win) clear_ime_preedit_signal();
    if (IMETarget* ime = delegate_.ime_target()) {
      ime->ime_composition_commit(text);
      if (g.ime_win == win) g.ime_composing_seen = false;
      return;
    }
    if (!g.windows.count(win)) return;
    unix::emit_utf8_chars(
        delegate_, text.data(), static_cast<int>(text.size()), false, false,
        false, [win] { return g.windows.count(win) != 0; });
  }

  void on_button(uint8_t detail, int16_t x, int16_t y, uint32_t time,
                 bool pressed) {
    Point pos{static_cast<float>(x) / g.scale,
              static_cast<float>(y) / g.scale};
    if (detail == 4 || detail == 5) {  // wheel
      if (pressed)
        delegate_.on_mouse({MouseKind::Wheel, pos, MouseButton::None,
                            detail == 4 ? 3.0f : -3.0f});
      return;
    }
    // Horizontal wheel (6, 7) and the back/forward buttons (8, 9) have no
    // MouseButton equivalent.
    if (detail < 1 || detail > 3) return;
    // A click into the window ends an IBus composition; the shared widgets
    // leave composition policy to the backend.
    if (pressed && detail == 1) {
      const xcb_window_t win = win_;
      end_ime_composition();
      if (!g.windows.count(win)) return;
    }
    // Implicit grab while any button is down (win32 SetCapture parity), so
    // drags keep reporting motion and the release always reaches us.
    if (pressed && buttons_down_++ == 0) {
      xcb_grab_pointer_cookie_t ck = xcb_grab_pointer(
          g.conn, 0, win_,
          XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE |
              XCB_EVENT_MASK_POINTER_MOTION | XCB_EVENT_MASK_LEAVE_WINDOW,
          XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC, XCB_NONE, XCB_NONE,
          XCB_CURRENT_TIME);
      free(xcb_grab_pointer_reply(g.conn, ck, nullptr));
    } else if (!pressed && buttons_down_ > 0 && --buttons_down_ == 0) {
      xcb_ungrab_pointer(g.conn, XCB_CURRENT_TIME);
    }
    xcb_flush(g.conn);
    MouseButton btn = detail == 1   ? MouseButton::Left
                      : detail == 2 ? MouseButton::Middle
                                    : MouseButton::Right;
    int click_count = 0;
    if (pressed) {
      // XSETTINGS distances are toolkit pixels; event positions are scaled
      // to logical DIP, so the setting is compared in logical pixels.
      const platform::ClickThresholds thresholds{
          g.double_click_ms, g.double_click_distance,
          g.double_click_distance};
      click_count = g.click_counter.press(
          time, pos, btn, static_cast<uintptr_t>(win_), thresholds);
    }
    delegate_.on_mouse({pressed ? MouseKind::Down : MouseKind::Up, pos, btn,
                        0, click_count});
  }

  void on_motion(int16_t x, int16_t y) {
    delegate_.on_mouse({MouseKind::Move,
                        {static_cast<float>(x) / g.scale,
                         static_cast<float>(y) / g.scale},
                        MouseButton::None, 0});
  }

  void on_leave() {
    delegate_.on_mouse({MouseKind::Leave, {}, MouseButton::None, 0});
  }

  bool close_requested() { return delegate_.on_close_requested(); }

  // A release outside this window (focus moved while a key was held) is
  // never delivered, so forget those keys when the window loses focus.
  void clear_keys_down() {
    for (bool& down : keys_down_) down = false;
#ifdef KUMIKOKIT_HAVE_XCB_XKB
    for (xkb_keysym_t& sym : keys_down_sym_) sym = 0;
    for (uint64_t& gen : keys_down_gen_) gen = 0;
#endif
  }

 private:
  bool mod_active(const char* name) {
    return xkb_state_mod_name_is_active(g.xkb_st, name,
                                        XKB_STATE_MODS_EFFECTIVE) > 0;
  }

#ifdef KUMIKOKIT_HAVE_XCB_XKB
  void record_key_request_generation(uint32_t keyval, uint32_t keycode,
                                     uint64_t generation) {
    const auto key = std::make_pair(keyval, keycode);
    auto it = key_request_generations_.find(key);
    if (it != key_request_generations_.end()) {
      it->second = generation;
      return;
    }
    if (key_request_generations_.size() >= kMaxKeyRequestGenerations)
      key_request_generations_.erase(key_request_generations_.begin());
    key_request_generations_[key] = generation;
  }
#endif

  void apply_title(const std::string& clean) {
    if (!win_ || !g.conn || net_wm_name_atom_ == XCB_ATOM_NONE ||
        utf8_string_atom_ == XCB_ATOM_NONE)
      return;
    title_ = clean;
    xcb_change_property(g.conn, XCB_PROP_MODE_REPLACE, win_,
                        net_wm_name_atom_, utf8_string_atom_, 8,
                        static_cast<uint32_t>(title_.size()), title_.data());
    xcb_change_property(g.conn, XCB_PROP_MODE_REPLACE, win_, XCB_ATOM_WM_NAME,
                        XCB_ATOM_STRING, 8,
                        static_cast<uint32_t>(title_.size()), title_.data());
    xcb_flush(g.conn);
    platform::atspi::set_window_title(static_cast<uintptr_t>(win_), title_);
  }

  xcb_window_t win_ = 0;
  xcb_gcontext_t gc_ = 0;
  xcb_atom_t net_wm_name_atom_ = XCB_ATOM_NONE;
  xcb_atom_t utf8_string_atom_ = XCB_ATOM_NONE;
  WindowDelegate& delegate_;
  std::string title_;
  int origin_x_ = 0;
  int origin_y_ = 0;
  const std::shared_ptr<Blend2DCanvas> canvas_ =
      std::make_shared<Blend2DCanvas>();
  std::vector<uint8_t> present_scratch_;
  int w_px_ = 0;
  int h_px_ = 0;
  int buttons_down_ = 0;
  bool keys_down_[256] = {};
#ifdef KUMIKOKIT_HAVE_XCB_XKB
  xkb_keysym_t keys_down_sym_[256] = {};
  uint64_t keys_down_gen_[256] = {};
  std::map<std::pair<uint32_t, uint32_t>, uint64_t>
      key_request_generations_;
#endif
  bool dialog_ = false;
  bool dirty_ = false;  // repaint due at the end of this loop iteration
};

void deliver_ibus_key(uintptr_t window, const KeyEvent& event,
                      std::string_view text) {
  auto it = g.windows.find(static_cast<xcb_window_t>(window));
  if (it != g.windows.end()) it->second->deliver_key(event, text);
}

void deliver_ibus_forward(uint32_t keyval, uint32_t keycode, uint32_t state,
                          bool repeat) {
  const xcb_window_t target = g.ime_win ? g.ime_win : g.focused_win;
  auto it = g.windows.find(target);
  if (it != g.windows.end())
    it->second->deliver_forwarded_key(keyval, keycode, state, repeat);
}

void apply_ibus_preedit(bool visible, std::string_view text, size_t caret,
                        uint32_t mode) {
  auto it = g.windows.find(g.ime_win);
  if (it != g.windows.end())
    it->second->apply_preedit(visible, text, caret, mode);
}

void apply_ibus_commit(std::string_view text) {
  auto it = g.windows.find(g.ime_win);
  if (it != g.windows.end()) it->second->apply_commit(text);
}

void sync_ime_state() {
  const auto leave_ime = [] {
    if (!g.ime_active) return;
    const xcb_window_t old = g.ime_win;
    g.ime_active = false;
    g.ime_win = 0;
    g.ime_target = nullptr;
    g.ime_composing_seen = false;
    clear_ime_preedit_signal();
    auto it = g.windows.find(old);
    if (it != g.windows.end()) it->second->cancel_ime_composition();
    g.ibus.focus_out();
  };

  if (!g.ibus.available()) {
    leave_ime();
    return;
  }
  XcbWindow* win = nullptr;
  if (g.focused_win) {
    auto it = g.windows.find(g.focused_win);
    if (it != g.windows.end()) win = it->second;
  }
  IMETarget* target = win ? win->ime_target() : nullptr;
  if (!target || target->ime_is_password()) {
    leave_ime();
    return;
  }

  const xcb_window_t win_id = win->win_id();
  if (!g.ime_active || g.ime_win != win_id) {
    leave_ime();
    auto it = g.windows.find(win_id);
    if (it == g.windows.end()) return;
    win = it->second;
    target = win->ime_target();
    if (!target || target->ime_is_password()) return;
    g.ime_active = true;
    g.ime_win = win_id;
    g.ime_target = target;
    g.ime_composing_seen = target->ime_composing();
    g.ibus.focus_in();
    auto after = g.windows.find(win_id);
    if (after == g.windows.end()) return;
    win = after->second;
    target = win->ime_target();
    if (!target || target->ime_is_password()) return;
    g.ime_target = target;
  } else if (g.ime_target != target || (g.ime_composing_seen &&
                                        !target->ime_composing())) {
    g.ime_target = target;
    g.ime_composing_seen = target->ime_composing();
    clear_ime_preedit_signal();
    g.ibus.reset();
    auto after = g.windows.find(win_id);
    if (after == g.windows.end()) return;
    win = after->second;
    target = win->ime_target();
    if (!target || target->ime_is_password()) return;
    g.ime_target = target;
  } else if (target->ime_composing()) {
    g.ime_composing_seen = true;
  } else {
    g.ime_target = target;
  }

  const int origin_x = win->origin_x();
  const int origin_y = win->origin_y();
  const Rect r = target->ime_caret_rect();
  if (g.windows.find(win_id) == g.windows.end()) return;
  const double scale = g.scale > 0.0f ? static_cast<double>(g.scale) : 1.0;
  const auto px = [scale](float value) {
    return static_cast<int>(std::lround(static_cast<double>(value) * scale));
  };
  g.ibus.set_cursor_location(origin_x + px(r.x), origin_y + px(r.y),
                             std::max(1, px(r.w)), std::max(1, px(r.h)));
}

bool ime_target_allows_keys() {
  if (!g.ime_active || !g.ibus.available()) return false;
  if (!g.focused_win || g.ime_win != g.focused_win) return false;
  auto it = g.windows.find(g.focused_win);
  if (it == g.windows.end()) return false;
  IMETarget* target = it->second->ime_target();
  return target != nullptr && !target->ime_is_password();
}

// Largest property written in one piece; more goes through INCR.
size_t selection_chunk() {
  return std::min<size_t>(g.max_payload(), 256 * 1024);
}

// A client has one event mask per window. This recomputes the mask for
// `window` from every role it plays for this connection: the XSETTINGS
// window, an outgoing clipboard transfer and a watched drag source. Our own
// windows keep their normal event mask.
void refresh_window_mask(xcb_window_t window) {
  if (!window) return;
  uint32_t mask = 0;
  if (window == g.xsettings_win) mask |= XCB_EVENT_MASK_PROPERTY_CHANGE;
  const auto transfer = g.transfers.lower_bound({window, XCB_ATOM_NONE});
  if (transfer != g.transfers.end() && transfer->first.first == window)
    mask |= XCB_EVENT_MASK_PROPERTY_CHANGE | XCB_EVENT_MASK_STRUCTURE_NOTIFY;
  if (g.xdnd_source_watches.find(window) != g.xdnd_source_watches.end())
    mask |= XCB_EVENT_MASK_STRUCTURE_NOTIFY;
  if (g.windows.find(window) != g.windows.end()) mask |= kWindowEventMask;
  xcb_change_window_attributes(g.conn, window, XCB_CW_EVENT_MASK, &mask);
  xcb_flush(g.conn);
}

void watch_requestor(xcb_window_t requestor) {
  refresh_window_mask(requestor);
}

// Puts selection data on the requestor's property, starting an INCR transfer
// when it does not fit in one piece.
void send_selection_text(xcb_window_t requestor, xcb_atom_t property,
                         xcb_atom_t type) {
  if (g.sel_text.size() <= selection_chunk()) {
    xcb_change_property(g.conn, XCB_PROP_MODE_REPLACE, requestor, property,
                        type, 8, static_cast<uint32_t>(g.sel_text.size()),
                        g.sel_text.data());
    return;
  }
  g.transfers[{requestor, property}] = {type, g.sel_text, 0};
  watch_requestor(requestor);
  const uint32_t size = static_cast<uint32_t>(g.sel_text.size());
  xcb_change_property(g.conn, XCB_PROP_MODE_REPLACE, requestor, property,
                      g.atom_incr, 32, 1, &size);
}

// The requestor consumed a chunk: sends the next one. An empty chunk ends
// the transfer.
void continue_transfer(xcb_window_t requestor, xcb_atom_t property) {
  auto it = g.transfers.find({requestor, property});
  if (it == g.transfers.end()) return;
  XcbState::OutgoingTransfer& t = it->second;
  const size_t n = std::min(selection_chunk(), t.data.size() - t.offset);
  xcb_change_property(g.conn, XCB_PROP_MODE_REPLACE, requestor, property,
                      t.type, 8, static_cast<uint32_t>(n),
                      t.data.data() + t.offset);
  t.offset += n;
  if (n > 0) return;
  g.transfers.erase(it);
  watch_requestor(requestor);
}

void drop_transfers(xcb_window_t requestor) {
  std::erase_if(g.transfers, [requestor](const auto& entry) {
    return entry.first.first == requestor;
  });
}

// Serves one SelectionRequest against our CLIPBOARD ownership.
void on_selection_request(xcb_selection_request_event_t* e) {
  xcb_atom_t prop = e->property == XCB_ATOM_NONE ? e->target : e->property;
  xcb_selection_notify_event_t notify{};
  notify.response_type = XCB_SELECTION_NOTIFY;
  notify.requestor = e->requestor;
  notify.selection = e->selection;
  notify.target = e->target;
  notify.time = e->time;
  notify.property = XCB_ATOM_NONE;  // refusal; set on success below

  if (e->target == g.atom_targets) {
    xcb_atom_t targets[] = {g.atom_targets, g.atom_timestamp, g.atom_utf8,
                            XCB_ATOM_STRING};
    xcb_change_property(g.conn, XCB_PROP_MODE_REPLACE, e->requestor, prop,
                        XCB_ATOM_ATOM, 32, 4, targets);
    notify.property = prop;
  } else if (e->target == g.atom_utf8 || e->target == XCB_ATOM_STRING) {
    send_selection_text(e->requestor, prop, e->target);
    notify.property = prop;
  } else if (e->target == g.atom_timestamp) {
    xcb_timestamp_t time = 0;  // acquired with CURRENT_TIME
    xcb_change_property(g.conn, XCB_PROP_MODE_REPLACE, e->requestor, prop,
                        XCB_ATOM_INTEGER, 32, 1, &time);
    notify.property = prop;
  }
  xcb_send_event(g.conn, 0, e->requestor, XCB_EVENT_MASK_NO_EVENT,
                 reinterpret_cast<const char*>(&notify));
  xcb_flush(g.conn);
}

constexpr int kDropDeadlineMs = 5000;

void send_xdnd_message(xcb_window_t destination, xcb_atom_t type,
                       const uint32_t data[5]) {
  if (!destination || type == XCB_ATOM_NONE) return;
  xcb_client_message_event_t event{};
  event.response_type = XCB_CLIENT_MESSAGE;
  event.format = 32;
  event.window = destination;
  event.type = type;
  memcpy(event.data.data32, data, sizeof(event.data.data32));
  xcb_send_event(g.conn, 0, destination, XCB_EVENT_MASK_NO_EVENT,
                 reinterpret_cast<const char*>(&event));
  xcb_flush(g.conn);
}

void send_xdnd_status(xcb_window_t target, xcb_window_t source, bool accept) {
  uint32_t data[5] = {target, accept ? 1u : 0u, 0, 0,
                      accept ? g.atom_xdnd_action_copy : 0u};
  send_xdnd_message(source, g.atom_xdnd_status, data);
}

void send_xdnd_finished(xcb_window_t target, xcb_window_t source,
                        bool success) {
  uint32_t data[5] = {target, success ? 1u : 0u,
                      success ? g.atom_xdnd_action_copy : 0u, 0, 0};
  send_xdnd_message(source, g.atom_xdnd_finished, data);
}

void watch_xdnd_source(xcb_window_t source, bool watch) {
  if (!source) return;
  if (watch) {
    auto [it, inserted] = g.xdnd_source_watches.emplace(source, 0);
    if (it->second++ == 0) refresh_window_mask(source);
    return;
  }
  auto it = g.xdnd_source_watches.find(source);
  if (it == g.xdnd_source_watches.end()) return;
  if (--it->second > 0) return;
  g.xdnd_source_watches.erase(it);
  refresh_window_mask(source);
}

std::vector<xcb_atom_t> read_xdnd_type_list(xcb_window_t source) {
  std::vector<xcb_atom_t> types;
  xcb_get_property_cookie_t ck = xcb_get_property(
      g.conn, 0, source, g.atom_xdnd_type_list, XCB_ATOM_ATOM, 0, 4096);
  xcb_get_property_reply_t* reply =
      xcb_get_property_reply(g.conn, ck, nullptr);
  if (!reply) return types;
  if (reply->type == XCB_ATOM_ATOM && reply->format == 32) {
    const int length = xcb_get_property_value_length(reply);
    const auto* atoms = static_cast<const xcb_atom_t*>(
        xcb_get_property_value(reply));
    const size_t count = static_cast<size_t>(length) / sizeof(xcb_atom_t);
    types.assign(atoms, atoms + count);
  }
  free(reply);
  return types;
}

bool has_type(const std::vector<xcb_atom_t>& types, xcb_atom_t atom) {
  return atom != XCB_ATOM_NONE &&
         std::find(types.begin(), types.end(), atom) != types.end();
}

xcb_atom_t drop_mime_for(const XcbState::XdndSession& session,
                         DropKind kind) {
  if (kind == DropKind::Files)
    return has_type(session.types, g.atom_uri_list) ? g.atom_uri_list
                                                    : XCB_ATOM_NONE;
  if (kind == DropKind::Text) {
    if (has_type(session.types, g.atom_utf8)) return g.atom_utf8;
    if (has_type(session.types, g.atom_text_plain_utf8))
      return g.atom_text_plain_utf8;
  }
  return XCB_ATOM_NONE;
}

Point translate_root_point(xcb_window_t window, int16_t root_x,
                           int16_t root_y) {
  xcb_translate_coordinates_cookie_t ck = xcb_translate_coordinates(
      g.conn, g.screen->root, window, root_x, root_y);
  xcb_translate_coordinates_reply_t* reply =
      xcb_translate_coordinates_reply(g.conn, ck, nullptr);
  if (!reply) return {};
  const float x = static_cast<float>(reply->dst_x) / g.scale;
  const float y = static_cast<float>(reply->dst_y) / g.scale;
  free(reply);
  return {x, y};
}

// Reads and deletes a selection property. For an INCR marker the property
// is deleted to start the chunks and *is_incr is set.
bool read_dnd_property(xcb_window_t requestor, xcb_atom_t property,
                       bool* is_incr, std::string* out) {
  if (is_incr) *is_incr = false;
  out->clear();
  uint32_t offset = 0;
  std::string data;
  bool first = true;
  while (true) {
    xcb_get_property_cookie_t ck =
        xcb_get_property(g.conn, 0, requestor, property, XCB_ATOM_ANY, offset,
                         1 << 18);
    xcb_get_property_reply_t* reply =
        xcb_get_property_reply(g.conn, ck, nullptr);
    if (!reply) return false;
    if (first) {
      first = false;
      if (reply->type == XCB_ATOM_NONE) {
        free(reply);
        return false;
      }
      if (reply->type == g.atom_incr && reply->format == 32) {
        const int length = xcb_get_property_value_length(reply);
        bool too_big = false;
        if (length >= static_cast<int>(sizeof(uint32_t))) {
          uint32_t hint = 0;
          memcpy(&hint, xcb_get_property_value(reply), sizeof(hint));
          too_big = hint > drop_detail::kMaxDropBytes;
        }
        free(reply);
        xcb_delete_property(g.conn, requestor, property);
        xcb_flush(g.conn);
        if (too_big) return false;
        if (is_incr) *is_incr = true;
        return true;
      }
    }
    const int length = xcb_get_property_value_length(reply);
    if (data.size() + static_cast<size_t>(length) >
        drop_detail::kMaxDropBytes) {
      free(reply);
      xcb_delete_property(g.conn, requestor, property);
      xcb_flush(g.conn);
      return false;
    }
    if (length > 0)
      data.append(static_cast<const char*>(xcb_get_property_value(reply)),
                  static_cast<size_t>(length));
    const bool more = reply->bytes_after > 0;
    offset += static_cast<uint32_t>((length + 3) / 4);
    free(reply);
    if (!more) break;
  }
  xcb_delete_property(g.conn, requestor, property);
  xcb_flush(g.conn);
  *out = std::move(data);
  return true;
}

void arm_drop_deadline(uint64_t read_id);

void erase_drop_read(uint64_t read_id, XcbState::XdndRead* out) {
  auto it = g.xdnd_reads.find(read_id);
  if (it == g.xdnd_reads.end()) return;
  *out = std::move(it->second);
  g.xdnd_reads.erase(it);
  g.xdnd_read_requestors.erase(out->requestor);
  if (out->timer) {
    cancel_timer(out->timer);
    out->timer = 0;
  }
  if (out->requestor) {
    xcb_destroy_window(g.conn, out->requestor);
    xcb_flush(g.conn);
    out->requestor = 0;
  }
}

void deliver_read_leave(const XcbState::XdndRead& read) {
  if (read.raw) {
    auto it = g.windows.find(read.target);
    if (it != g.windows.end()) it->second->deliver_drag_leave();
  } else if (read.hooks.fail) {
    read.hooks.fail(read.hooks.context, read.token);
  }
}

void deliver_read_drop(const XcbState::XdndRead& read,
                       const DropEvent& event) {
  if (read.raw) {
    auto it = g.windows.find(read.target);
    if (it != g.windows.end())
      it->second->window_delegate().on_drop(event);
  } else if (read.hooks.deliver) {
    read.hooks.deliver(read.hooks.context, read.token, event);
  }
}

void fail_drop_read(uint64_t read_id, bool send_finished, bool notify_source) {
  XcbState::XdndRead read;
  erase_drop_read(read_id, &read);
  if (read.id == 0) return;
  if (send_finished)
    send_xdnd_finished(read.target, read.source, false);
  if (notify_source) watch_xdnd_source(read.source, false);
  deliver_read_leave(read);
}

void discard_drop_read(uint64_t read_id, bool send_finished,
                       bool notify_source) {
  XcbState::XdndRead read;
  erase_drop_read(read_id, &read);
  if (read.id == 0) return;
  if (send_finished)
    send_xdnd_finished(read.target, read.source, false);
  if (notify_source) watch_xdnd_source(read.source, false);
  if (!read.raw && read.hooks.discard)
    read.hooks.discard(read.hooks.context, read.token);
}

void complete_drop_read(uint64_t read_id) {
  XcbState::XdndRead read;
  erase_drop_read(read_id, &read);
  if (read.id == 0) return;
  DropEvent event;
  event.position = read.position;
  event.kind = read.kind;
  bool success = false;
  if (read.kind == DropKind::Files) {
    event.files = drop_detail::parse_uri_list(read.data);
    success = !event.files.empty();
  } else if (read.kind == DropKind::Text) {
    event.text = drop_detail::sanitize_text(read.data);
    success = true;
  }
  send_xdnd_finished(read.target, read.source, success);
  watch_xdnd_source(read.source, false);
  if (success)
    deliver_read_drop(read, event);
  else
    deliver_read_leave(read);
}

void arm_drop_deadline(uint64_t read_id) {
  auto it = g.xdnd_reads.find(read_id);
  if (it == g.xdnd_reads.end()) return;
  if (it->second.timer) cancel_timer(it->second.timer);
  it->second.timer = set_timer(
      std::chrono::milliseconds(kDropDeadlineMs),
      [read_id] { fail_drop_read(read_id, true, true); });
}

bool on_drop_read_selection_notify(xcb_selection_notify_event_t* e) {
  if (e->selection != g.atom_xdnd_selection) return false;
  auto rid = g.xdnd_read_requestors.find(e->requestor);
  if (rid == g.xdnd_read_requestors.end()) return false;
  const uint64_t read_id = rid->second;
  auto it = g.xdnd_reads.find(read_id);
  if (it == g.xdnd_reads.end()) return true;
  if (e->target != it->second.requested_type) return true;
  if (e->property == XCB_ATOM_NONE || e->property != it->second.property) {
    fail_drop_read(read_id, true, true);
    return true;
  }
  if (it->second.selection_notified) return true;
  it->second.selection_notified = true;
  bool is_incr = false;
  std::string data;
  if (!read_dnd_property(it->second.requestor, it->second.property, &is_incr,
                         &data)) {
    fail_drop_read(read_id, true, true);
    return true;
  }
  it = g.xdnd_reads.find(read_id);
  if (it == g.xdnd_reads.end()) return true;
  if (is_incr) {
    it->second.incr = true;
    arm_drop_deadline(read_id);
    return true;
  }
  it->second.data = std::move(data);
  complete_drop_read(read_id);
  return true;
}

bool on_drop_read_property_notify(xcb_property_notify_event_t* e) {
  auto rid = g.xdnd_read_requestors.find(e->window);
  if (rid == g.xdnd_read_requestors.end()) return false;
  const uint64_t read_id = rid->second;
  auto it = g.xdnd_reads.find(read_id);
  if (it == g.xdnd_reads.end()) return true;
  if (e->atom != it->second.property ||
      e->state != XCB_PROPERTY_NEW_VALUE)
    return true;
  if (!it->second.incr) return true;
  bool is_incr = false;
  std::string chunk;
  if (!read_dnd_property(e->window, e->atom, &is_incr, &chunk) || is_incr) {
    fail_drop_read(read_id, true, true);
    return true;
  }
  it = g.xdnd_reads.find(read_id);
  if (it == g.xdnd_reads.end()) return true;
  if (chunk.empty()) {
    complete_drop_read(read_id);
    return true;
  }
  if (it->second.data.size() + chunk.size() > drop_detail::kMaxDropBytes) {
    fail_drop_read(read_id, true, true);
    return true;
  }
  it->second.data += chunk;
  arm_drop_deadline(read_id);
  return true;
}

void on_xdnd_enter(xcb_client_message_event_t* e) {
  if (g.windows.find(e->window) == g.windows.end()) return;
  const uint32_t* data = e->data.data32;
  const xcb_window_t source = data[0];
  if (!source) return;
  const uint8_t version = static_cast<uint8_t>(data[1] >> 24);
  if (version < 3 || version > 5) return;
  if (g.xdnd_active) {
    const XcbState::XdndSession old = g.xdnd;
    g.xdnd_active = false;
    g.xdnd = {};
    if (auto it = g.windows.find(old.target); it != g.windows.end())
      it->second->deliver_drag_leave();
    watch_xdnd_source(old.source, false);
    if (g.windows.find(e->window) == g.windows.end()) return;
  }
  std::vector<xcb_atom_t> types;
  if (data[1] & 1u) types = read_xdnd_type_list(source);
  if (types.empty()) {
    for (int i = 2; i <= 4; ++i)
      if (data[i] != 0 && data[i] != XCB_ATOM_NONE) types.push_back(data[i]);
  }
  XcbState::XdndSession session;
  session.source = source;
  session.target = e->window;
  session.version = version;
  session.types = std::move(types);
  session.files = has_type(session.types, g.atom_uri_list);
  session.text = has_type(session.types, g.atom_utf8) ||
                 has_type(session.types, g.atom_text_plain_utf8);
  g.xdnd = std::move(session);
  g.xdnd_active = true;
  watch_xdnd_source(source, true);
}

void on_xdnd_position(xcb_client_message_event_t* e) {
  if (!g.xdnd_active || g.xdnd.source != e->data.data32[0] ||
      g.xdnd.target != e->window)
    return;
  auto wit = g.windows.find(e->window);
  if (wit == g.windows.end()) return;
  const uint32_t packed = e->data.data32[2];
  const int16_t root_x = static_cast<int16_t>(packed >> 16);
  const int16_t root_y = static_cast<int16_t>(packed & 0xffffu);
  Point local = translate_root_point(e->window, root_x, root_y);
  DragInfo info{local, g.xdnd.files, g.xdnd.text};
  XcbWindow* target = wit->second;
  DropKind kind = target->deliver_drag(info);
  if (g.windows.find(e->window) == g.windows.end() || !g.xdnd_active ||
      g.xdnd.source != e->data.data32[0] || g.xdnd.target != e->window)
    return;
  g.xdnd.position = local;
  g.xdnd.accepted_kind = kind;
  g.xdnd.time = e->data.data32[3];
  send_xdnd_status(e->window, g.xdnd.source, kind != DropKind::None);
}

void on_xdnd_leave(xcb_client_message_event_t* e) {
  if (!g.xdnd_active || g.xdnd.source != e->data.data32[0] ||
      g.xdnd.target != e->window)
    return;
  const XcbState::XdndSession session = g.xdnd;
  g.xdnd_active = false;
  g.xdnd = {};
  watch_xdnd_source(session.source, false);
  if (auto it = g.windows.find(session.target); it != g.windows.end())
    it->second->deliver_drag_leave();
}

void on_xdnd_drop(xcb_client_message_event_t* e) {
  if (!g.xdnd_active || g.xdnd.source != e->data.data32[0] ||
      g.xdnd.target != e->window)
    return;
  const XcbState::XdndSession session = g.xdnd;
  g.xdnd_active = false;
  g.xdnd = {};
  auto wit = g.windows.find(session.target);
  if (wit == g.windows.end()) {
    send_xdnd_finished(session.target, session.source, false);
    watch_xdnd_source(session.source, false);
    return;
  }
  WindowDelegate& delegate = wit->second->window_delegate();
  detail::DropHostHooks hooks;
  const bool has_hooks =
      detail::drop_host_for(&delegate, &hooks) && hooks.release;
  DropKind kind = DropKind::None;
  uint64_t token = 0;
  if (has_hooks) {
    token = hooks.release(hooks.context, &kind);
  } else {
    kind = session.accepted_kind;
  }
  if (kind != DropKind::Files && kind != DropKind::Text) {
    send_xdnd_finished(session.target, session.source, false);
    watch_xdnd_source(session.source, false);
    if (auto it = g.windows.find(session.target); it != g.windows.end())
      it->second->deliver_drag_leave();
    return;
  }
  xcb_atom_t mime = drop_mime_for(session, kind);
  if (mime == XCB_ATOM_NONE) {
    send_xdnd_finished(session.target, session.source, false);
    watch_xdnd_source(session.source, false);
    if (has_hooks) {
      if (hooks.fail) hooks.fail(hooks.context, token);
    } else if (auto it = g.windows.find(session.target);
               it != g.windows.end()) {
      it->second->deliver_drag_leave();
    }
    return;
  }
  uint64_t read_id = ++g.next_xdnd_read_id;
  if (read_id == 0) read_id = ++g.next_xdnd_read_id;
  xcb_window_t requestor = xcb_generate_id(g.conn);
  uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
  xcb_create_window(g.conn, XCB_COPY_FROM_PARENT, requestor, g.screen->root,
                    -10, -10, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
                    g.screen->root_visual, XCB_CW_EVENT_MASK, &mask);
  XcbState::XdndRead read;
  read.id = read_id;
  read.token = token;
  read.raw = !has_hooks;
  read.hooks = hooks;
  read.target = session.target;
  read.source = session.source;
  read.requestor = requestor;
  read.property = g.atom_dnd_property;
  read.requested_type = mime;
  read.kind = kind;
  read.position = session.position;
  g.xdnd_reads[read_id] = std::move(read);
  g.xdnd_read_requestors[requestor] = read_id;
  const xcb_timestamp_t time = e->data.data32[2] ? e->data.data32[2]
                                                 : session.time;
  xcb_convert_selection(g.conn, requestor, g.atom_xdnd_selection, mime,
                        g.atom_dnd_property,
                        time ? time : XCB_CURRENT_TIME);
  xcb_flush(g.conn);
  arm_drop_deadline(read_id);
}

void xdnd_on_source_destroyed(xcb_window_t source) {
  if (!source) return;
  g.xdnd_source_watches.erase(source);
  std::vector<uint64_t> reads;
  for (const auto& [id, read] : g.xdnd_reads)
    if (read.source == source) reads.push_back(id);
  for (uint64_t id : reads) fail_drop_read(id, false, false);
  if (g.xdnd_active && g.xdnd.source == source) {
    const XcbState::XdndSession session = g.xdnd;
    g.xdnd_active = false;
    g.xdnd = {};
    if (auto it = g.windows.find(session.target); it != g.windows.end())
      it->second->deliver_drag_leave();
  }
}

void xdnd_window_destroyed(xcb_window_t win) {
  if (g.xdnd_active && g.xdnd.target == win) {
    const XcbState::XdndSession session = g.xdnd;
    g.xdnd_active = false;
    g.xdnd = {};
    watch_xdnd_source(session.source, false);
  }
  std::vector<uint64_t> reads;
  for (const auto& [id, read] : g.xdnd_reads)
    if (read.target == win) reads.push_back(id);
  for (uint64_t id : reads) discard_drop_read(id, true, true);
}

#ifdef KUMIKOKIT_HAVE_XCB_XKB
void handle_xkb_event(xcb_generic_event_t* event) {
  const auto* header =
      reinterpret_cast<const xcb_xkb_new_keyboard_notify_event_t*>(event);
  if (static_cast<int32_t>(header->deviceID) != g.xkb_device_id) return;
  switch (header->xkbType) {
    case XCB_XKB_NEW_KEYBOARD_NOTIFY: {
      const auto* e = reinterpret_cast<
          const xcb_xkb_new_keyboard_notify_event_t*>(event);
      if (e->changed & XCB_XKB_NKN_DETAIL_KEYCODES) g.note_keymap_changed();
      break;
    }
    case XCB_XKB_MAP_NOTIFY: {
      const auto* e =
          reinterpret_cast<const xcb_xkb_map_notify_event_t*>(event);
      if (e->changed & kXkbMapParts) g.note_keymap_changed();
      break;
    }
    default:
      break;
  }
}
#endif

void dispatch(xcb_generic_event_t* event) {
  uint8_t type = event->response_type & ~0x80;
#ifdef KUMIKOKIT_HAVE_XCB_XKB
  if (g.xkb_event_base != 0 && type == g.xkb_event_base) {
    handle_xkb_event(event);
    return;
  }
#endif
  switch (type) {
    case XCB_SELECTION_REQUEST:
      on_selection_request(
          reinterpret_cast<xcb_selection_request_event_t*>(event));
      return;
    case XCB_SELECTION_NOTIFY:
      on_drop_read_selection_notify(
          reinterpret_cast<xcb_selection_notify_event_t*>(event));
      return;
    case XCB_SELECTION_CLEAR:
      g.sel_owned = false;
      g.sel_text.clear();
      return;
    case XCB_DESTROY_NOTIFY: {
      auto* e = reinterpret_cast<xcb_destroy_notify_event_t*>(event);
      drop_transfers(e->window);
      xdnd_on_source_destroyed(e->window);
      if (e->event != e->window) xdnd_on_source_destroyed(e->event);
      return;
    }
    case XCB_EXPOSE: {
      auto* e = reinterpret_cast<xcb_expose_event_t*>(event);
      auto it = g.windows.find(e->window);
      if (it != g.windows.end()) it->second->invalidate();
      break;
    }
    case XCB_CONFIGURE_NOTIFY: {
      auto* e = reinterpret_cast<xcb_configure_notify_event_t*>(event);
      auto it = g.windows.find(e->window);
      if (it != g.windows.end()) it->second->on_configure(e->width, e->height);
      break;
    }
    case XCB_PROPERTY_NOTIFY: {
      auto* e = reinterpret_cast<xcb_property_notify_event_t*>(event);
      if (on_drop_read_property_notify(e)) return;
      if (e->state == XCB_PROPERTY_DELETE) continue_transfer(e->window, e->atom);
      if (e->window == g.xsettings_win &&
          e->atom == g.atom_xsettings_settings &&
          g.update_xsettings_theme()) {
        tree::refresh_native_icons();
        for (auto& [win, window] : g.windows) window->invalidate();
      }
      break;
    }
    case XCB_FOCUS_IN: {
      auto* e = reinterpret_cast<xcb_focus_in_event_t*>(event);
      // Fallback for desktops without an XSETTINGS manager: pick up icon
      // changes when the user returns from a settings dialog.
      if (!g.xsettings_win) {
        tree::refresh_native_icons();
        for (auto& [win, window] : g.windows) window->invalidate();
      }
      // Grabs and pointer-following focus changes do not represent a window
      // activation; Normal and WhileGrabbed (for example while a window
      // manager holds a grab during Alt+Tab) do.
      if (e->mode == XCB_NOTIFY_MODE_GRAB ||
          e->mode == XCB_NOTIFY_MODE_UNGRAB ||
          e->detail == XCB_NOTIFY_DETAIL_POINTER ||
          e->detail == XCB_NOTIFY_DETAIL_POINTER_ROOT)
        break;
      if (g.windows.count(e->event) != 0) {
        g.pending_focus_key = static_cast<uintptr_t>(e->event);
        g.focused_win = e->event;
      }
      break;
    }
    case XCB_FOCUS_OUT: {
      auto* e = reinterpret_cast<xcb_focus_out_event_t*>(event);
      auto it = g.windows.find(e->event);
      if (it != g.windows.end()) it->second->clear_keys_down();
      if (e->mode == XCB_NOTIFY_MODE_GRAB ||
          e->mode == XCB_NOTIFY_MODE_UNGRAB ||
          e->detail == XCB_NOTIFY_DETAIL_POINTER ||
          e->detail == XCB_NOTIFY_DETAIL_POINTER_ROOT)
        break;
      const xcb_window_t win = e->event;
      if (g.ime_win == win) {
        auto active = g.windows.find(win);
        if (active != g.windows.end())
          active->second->end_ime_composition();
      }
      if (g.pending_focus_key == static_cast<uintptr_t>(win))
        g.pending_focus_key = 0;
      if (g.focused_win == win) g.focused_win = 0;
      break;
    }
    case XCB_KEY_PRESS:
    case XCB_KEY_RELEASE: {
      auto* e = reinterpret_cast<xcb_key_press_event_t*>(event);
      auto it = g.windows.find(e->event);
      if (it != g.windows.end()) {
        if (type == XCB_KEY_PRESS) g.focused_win = e->event;
        it->second->on_key(e->detail, e->state, type == XCB_KEY_PRESS);
      }
      break;
    }
    case XCB_BUTTON_PRESS:
    case XCB_BUTTON_RELEASE: {
      auto* e = reinterpret_cast<xcb_button_press_event_t*>(event);
      auto it = g.windows.find(e->event);
      if (it != g.windows.end())
        it->second->on_button(e->detail, e->event_x, e->event_y, e->time,
                              type == XCB_BUTTON_PRESS);
      break;
    }
    case XCB_MOTION_NOTIFY: {
      auto* e = reinterpret_cast<xcb_motion_notify_event_t*>(event);
      auto it = g.windows.find(e->event);
      if (it != g.windows.end()) it->second->on_motion(e->event_x, e->event_y);
      break;
    }
    case XCB_LEAVE_NOTIFY: {
      auto* e = reinterpret_cast<xcb_leave_notify_event_t*>(event);
      auto it = g.windows.find(e->event);
      if (it != g.windows.end()) it->second->on_leave();
      break;
    }
    case XCB_CLIENT_MESSAGE: {
      auto* e = reinterpret_cast<xcb_client_message_event_t*>(event);
      if (e->type == g.atom_xdnd_enter) {
        on_xdnd_enter(e);
        return;
      }
      if (e->type == g.atom_xdnd_position) {
        on_xdnd_position(e);
        return;
      }
      if (e->type == g.atom_xdnd_leave) {
        on_xdnd_leave(e);
        return;
      }
      if (e->type == g.atom_xdnd_drop) {
        on_xdnd_drop(e);
        return;
      }
      auto it = g.windows.find(e->window);
      if (it != g.windows.end() && e->data.data32[0] == g.wm_delete_window &&
          it->second->close_requested()) {
        // The delegate may have deleted the window while answering.
        it = g.windows.find(e->window);
        if (it != g.windows.end()) {
          it->second->cancel_ime_for_close();
          // The target's cancel callback may have deleted the window.
          it = g.windows.find(e->window);
          if (it != g.windows.end()) it->second->destroy();
        }
      }
      break;
    }
  }
}

xcb_generic_event_t* next_event() {
  if (g.deferred.empty()) return xcb_poll_for_event(g.conn);
  xcb_generic_event_t* event = g.deferred.front();
  g.deferred.pop_front();
  return event;
}

void paint_dirty_windows() {
  // Painting runs app code, which may create or delete windows.
  std::vector<xcb_window_t> ids;
  ids.reserve(g.windows.size());
  for (const auto& [id, window] : g.windows) ids.push_back(id);
  for (xcb_window_t id : ids) {
    auto it = g.windows.find(id);
    if (it != g.windows.end()) it->second->paint_if_dirty();
  }
}

}  // namespace

std::unique_ptr<Window> Window::create(const WindowDesc& desc,
                                       WindowDelegate& delegate) {
  if (!g.conn && !g.init()) return nullptr;
  set_ui_scale(g.scale);
  return std::make_unique<XcbWindow>(desc, delegate);
}

namespace {

// XCB clipboard: CLIPBOARD selection with UTF8_STRING (+ legacy STRING).
// Ownership is held by the unmapped clip_win; reading another client's
// selection is a synchronous convert round-trip with a deadline for owners
// that do not answer. Large data moves in chunks (INCR) in both directions.
class XcbClipboard final : public Clipboard {
 public:
  void set_text(std::string_view utf8) override {
    if (!g.conn) return;
    g.sel_text = utf8;
    g.sel_owned = true;
    xcb_set_selection_owner(g.conn, g.clip_win, g.atom_clipboard,
                            XCB_CURRENT_TIME);
    xcb_flush(g.conn);
  }

  std::string get_text() override {
    if (!g.conn) return {};
    if (g.sel_owned) return g.sel_text;
    std::string text = request(g.atom_utf8);
    if (text.empty()) text = request(XCB_ATOM_STRING);
    return text;
  }

  bool has_text() override {
    if (!g.conn) return false;
    if (g.sel_owned) return !g.sel_text.empty();
    std::string targets = request(g.atom_targets);
    for (size_t i = 0; i + sizeof(xcb_atom_t) <= targets.size();
         i += sizeof(xcb_atom_t)) {
      xcb_atom_t atom;
      memcpy(&atom, targets.data() + i, sizeof(atom));
      if (atom == g.atom_utf8 || atom == XCB_ATOM_STRING) return true;
    }
    return false;
  }

 private:
  // Converts the CLIPBOARD selection to `target` into our property and
  // returns its contents; empty on refusal/timeout.
  std::string request(xcb_atom_t target) {
    xcb_delete_property(g.conn, g.clip_win, g.atom_property);
    xcb_convert_selection(g.conn, g.clip_win, g.atom_clipboard, target,
                          g.atom_property, XCB_CURRENT_TIME);

    bool refused = false;
    const bool answered = wait_for([&](const xcb_generic_event_t* event) {
      if ((event->response_type & ~0x80) != XCB_SELECTION_NOTIFY) return false;
      auto* e = reinterpret_cast<const xcb_selection_notify_event_t*>(event);
      if (e->requestor != g.clip_win || e->target != target) return false;
      refused = e->property == XCB_ATOM_NONE;
      return true;
    });
    if (!answered || refused) return {};

    xcb_atom_t type = XCB_ATOM_NONE;
    std::string out = take_property(&type);
    if (type != g.atom_incr) return out;

    // Incremental transfer: taking the property asks the owner for the next
    // chunk, and an empty chunk ends the data.
    out.clear();
    const auto new_chunk = [](const xcb_generic_event_t* event) {
      if ((event->response_type & ~0x80) != XCB_PROPERTY_NOTIFY) return false;
      auto* e = reinterpret_cast<const xcb_property_notify_event_t*>(event);
      return e->window == g.clip_win && e->atom == g.atom_property &&
             e->state == XCB_PROPERTY_NEW_VALUE;
    };
    while (wait_for(new_chunk)) {
      const std::string chunk = take_property(&type);
      if (chunk.empty()) return out;
      out += chunk;
    }
    return {};  // the owner stopped midway; a partial paste is worse
  }

  // Waits up to a second for an event accepted by `match`. Requests for our
  // own selection are answered meanwhile, so two clients reading from each
  // other cannot deadlock; everything else is left to the loop, because
  // widgets are in the middle of handling an event here.
  template <typename Match>
  bool wait_for(const Match& match) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (true) {
      xcb_generic_event_t* event = xcb_poll_for_event(g.conn);
      if (!event) {
        if (xcb_flush(g.conn) <= 0) return false;
        event = xcb_poll_for_queued_event(g.conn);
      }
      if (!event) {
        if (!unix::wait_readable(xcb_get_file_descriptor(g.conn), -1,
                                 deadline))
          return false;
        continue;
      }
      if (match(event)) {
        free(event);
        return true;
      }
      const uint8_t type = event->response_type & ~0x80;
      if (type == XCB_SELECTION_REQUEST || type == XCB_SELECTION_CLEAR) {
        dispatch(event);
        free(event);
      } else {
        g.deferred.push_back(event);
      }
    }
  }

  // Reads and deletes our transfer property. The server deletes it only
  // when a read reaches its end.
  static std::string take_property(xcb_atom_t* type) {
    std::string out;
    uint32_t offset = 0;  // in 32-bit units
    while (true) {
      xcb_get_property_cookie_t ck =
          xcb_get_property(g.conn, 1, g.clip_win, g.atom_property,
                           XCB_ATOM_ANY, offset, 1 << 20);
      xcb_get_property_reply_t* reply =
          xcb_get_property_reply(g.conn, ck, nullptr);
      if (!reply) return out;
      const int length = xcb_get_property_value_length(reply);
      out.append(static_cast<const char*>(xcb_get_property_value(reply)),
                 static_cast<size_t>(length));
      *type = reply->type;
      const bool more = reply->bytes_after > 0 && length > 0;
      offset += static_cast<uint32_t>(length) / 4;
      free(reply);
      if (!more) return out;
    }
  }
};

}  // namespace

Clipboard& Clipboard::instance() {
  static XcbClipboard clipboard;
  return clipboard;
}

int run() {
  if (!g.conn) return 1;  // no window was ever created
  g.ibus.set_handlers(&deliver_ibus_key, &apply_ibus_preedit,
                      &apply_ibus_commit);
  g.ibus.set_forward_handler(&deliver_ibus_forward);
  g.ibus.set_key_allowed_handler(&ime_target_allows_keys);
  g.ibus.start();
  unix::UnixLoopHandlers handlers;
  handlers.platform_fd = xcb_get_file_descriptor(g.conn);
  handlers.collect_extra_fds = [](std::vector<unix::UnixLoopFdWatch>& out) {
    g.ibus.collect_fds(out);
  };
  handlers.extra_fd_ready = [](int fd, bool readable, bool writable) {
    g.ibus.fd_ready(fd, readable, writable);
  };
  handlers.drain_platform = [] {
    // Painting makes round trips and flushing may read, and both can queue
    // new events, so repeat until the queue stays empty.
    do {
      g.in_dispatch = true;
      while (xcb_generic_event_t* event = next_event()) {
        dispatch(event);
        free(event);
        if (g.quit) break;
      }
      g.in_dispatch = false;
      sync_atspi_focus();
      if (g.quit) return;
      paint_dirty_windows();
      xcb_flush(g.conn);
      if (xcb_generic_event_t* queued = xcb_poll_for_queued_event(g.conn))
        g.deferred.push_back(queued);
    } while (!g.deferred.empty());
    if (!g.quit) sync_ime_state();
    if (xcb_connection_has_error(g.conn)) g.quit = true;
  };
  handlers.quit_requested = [] { return g.quit.load(); };
  g.ibus.set_watch_removed_handler([&handlers](int fd) {
    if (handlers.forget_extra_fd) handlers.forget_extra_fd(fd);
  });
  const int result = unix::run_unix_loop(handlers);
  g.ibus.set_watch_removed_handler({});
  g.ibus.shutdown();
  return result;
}

namespace detail {

uint64_t xcb_keymap_rebuild_count_for_test() {
  return g_xkb_keymap_rebuild_count;
}

void xcb_keymap_reset_rebuild_count_for_test() {
  g_xkb_keymap_rebuild_count = 0;
}

void xcb_keymap_fail_next_rebuild_for_test(int failure) {
  g_xkb_fail_next_rebuild = failure;
}

}  // namespace detail

void quit() {
  g.quit = true;
  unix::wake_loop();
}

float platform::main_display_scale() { return 1.0f; }

std::string platform::default_ui_font_path() {
  return unix::default_ui_font_path();
}

std::string platform::ui_font_path(platform::FontRole role) {
  return unix::ui_font_path(role);
}

}  // namespace kumiko
