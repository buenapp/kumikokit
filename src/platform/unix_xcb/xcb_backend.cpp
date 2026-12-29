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
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../../raster/blend2d_canvas.h"
#include "../../raster/platform_text.h"
#include "../folder_icon.h"
#include "../unix_common/atspi_bridge.h"
#include "../unix_common/default_font.h"
#include "../unix_common/unix_loop.h"
#include "../unix_common/xkb_keys.h"
#include "../unix_common/xsettings_parse.h"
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

struct XcbState {
  xcb_connection_t* conn = nullptr;
  xcb_screen_t* screen = nullptr;
  xcb_atom_t wm_protocols = XCB_ATOM_NONE;
  xcb_atom_t wm_delete_window = XCB_ATOM_NONE;
  float scale = 1.0f;

  xkb_context* xkb_ctx = nullptr;
  xkb_keymap* keymap = nullptr;
  xkb_state* xkb_st = nullptr;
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
      uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
      xcb_change_window_attributes(conn, xsettings_win, XCB_CW_EVENT_MASK,
                                   &mask);
      xcb_flush(conn);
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
    xcb_disconnect(conn);
    conn = nullptr;
    screen = nullptr;
    xsettings_win = 0;
    return false;
  }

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
    int32_t device_id = xkb_x11_get_core_keyboard_device_id(conn);
    if (device_id < 0) return false;
    keymap = xkb_x11_keymap_new_from_device(xkb_ctx, conn, device_id,
                                            XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!keymap) return false;
    xkb_st = xkb_x11_state_new_from_device(keymap, conn, device_id);
    return xkb_st != nullptr;
  }
};

XcbState g;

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
    uint32_t values[] = {
        g.screen->white_pixel,
        XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_KEY_PRESS |
            XCB_EVENT_MASK_KEY_RELEASE | XCB_EVENT_MASK_BUTTON_PRESS |
            XCB_EVENT_MASK_BUTTON_RELEASE | XCB_EVENT_MASK_POINTER_MOTION |
            XCB_EVENT_MASK_LEAVE_WINDOW | XCB_EVENT_MASK_STRUCTURE_NOTIFY |
            XCB_EVENT_MASK_FOCUS_CHANGE,
    };
    xcb_create_window(g.conn, XCB_COPY_FROM_PARENT, win_, g.screen->root, 0, 0,
                      w_px, h_px, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
                      g.screen->root_visual,
                      XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, values);

    gc_ = xcb_generate_id(g.conn);
    xcb_create_gc(g.conn, gc_, win_, 0, nullptr);

    net_wm_name_atom_ = g.intern("_NET_WM_NAME");
    utf8_string_atom_ = g.intern("UTF8_STRING");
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
    const uintptr_t key = static_cast<uintptr_t>(win_);
    if (g.pending_focus_key == key) g.pending_focus_key = 0;
    if (g.atspi_active_key == key) {
      platform::atspi::clear_active_window(key);
      g.atspi_active_key = 0;
    }
    platform::atspi::remove_window(key);
    g.windows.erase(win_);
    xcb_free_gc(g.conn, gc_);
    xcb_destroy_window(g.conn, win_);
    xcb_flush(g.conn);
    win_ = 0;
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

  void close() override { destroy(); }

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
    xkb_keycode_t keycode = detail;  // X keycodes are xkb keycodes
    xkb_state_update_mask(g.xkb_st, state & 0xff, 0, 0, 0, 0,
                          (state >> 13) & 3);
    const xcb_window_t win = win_;
    bool ctrl = mod_active(XKB_MOD_NAME_CTRL);
    bool alt = mod_active(XKB_MOD_NAME_ALT);
    bool shift = mod_active(XKB_MOD_NAME_SHIFT);
    xkb_keysym_t sym = xkb_state_key_get_one_sym(g.xkb_st, keycode);
    const bool repeat = pressed && keys_down_[detail];
    keys_down_[detail] = pressed;
    delegate_.on_key(
        {pressed ? KeyKind::Down : KeyKind::Up, 0, map_keysym(sym), ctrl,
         alt, shift, ctrl, repeat});

    // The key-down handler may have closed and deleted this window.
    if (!g.windows.count(win)) return;
    if (pressed && !ctrl && !alt) {
      char buf[32];
      int n = xkb_state_key_get_utf8(g.xkb_st, keycode, buf, sizeof(buf));
      if (n > 0 && static_cast<uint8_t>(buf[0]) >= 0x20)
        unix::emit_utf8_chars(delegate_, buf, n, ctrl, alt, shift,
                              [win] { return g.windows.count(win) != 0; });
    }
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
  }

 private:
  bool mod_active(const char* name) {
    return xkb_state_mod_name_is_active(g.xkb_st, name,
                                        XKB_STATE_MODS_EFFECTIVE) > 0;
  }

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
  bool dialog_ = false;
  bool dirty_ = false;  // repaint due at the end of this loop iteration
};

// Largest property written in one piece; more goes through INCR.
size_t selection_chunk() {
  return std::min<size_t>(g.max_payload(), 256 * 1024);
}

// Selects the events that drive transfers to another client's window, or
// drops them again. Each client has one event mask per window, so the
// selection we keep on the XSETTINGS window is preserved.
void watch_requestor(xcb_window_t requestor, bool watch) {
  uint32_t events =
      requestor == g.xsettings_win ? XCB_EVENT_MASK_PROPERTY_CHANGE : 0;
  if (watch)
    events |= XCB_EVENT_MASK_PROPERTY_CHANGE | XCB_EVENT_MASK_STRUCTURE_NOTIFY;
  xcb_change_window_attributes(g.conn, requestor, XCB_CW_EVENT_MASK, &events);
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
  watch_requestor(requestor, true);
  const uint32_t size = static_cast<uint32_t>(g.sel_text.size());
  xcb_change_property(g.conn, XCB_PROP_MODE_REPLACE, requestor, property,
                      g.atom_incr, 32, 1, &size);
  g.transfers[{requestor, property}] = {type, g.sel_text, 0};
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
  const auto other = g.transfers.lower_bound({requestor, XCB_ATOM_NONE});
  if (other == g.transfers.end() || other->first.first != requestor)
    watch_requestor(requestor, false);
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

void dispatch(xcb_generic_event_t* event) {
  uint8_t type = event->response_type & ~0x80;
  switch (type) {
    case XCB_SELECTION_REQUEST:
      on_selection_request(
          reinterpret_cast<xcb_selection_request_event_t*>(event));
      return;
    case XCB_SELECTION_CLEAR:
      g.sel_owned = false;
      g.sel_text.clear();
      return;
    case XCB_DESTROY_NOTIFY:
      drop_transfers(
          reinterpret_cast<xcb_destroy_notify_event_t*>(event)->window);
      return;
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
      if (g.windows.count(e->event) != 0)
        g.pending_focus_key = static_cast<uintptr_t>(e->event);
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
      if (it != g.windows.end() &&
          g.pending_focus_key == static_cast<uintptr_t>(e->event))
        g.pending_focus_key = 0;
      break;
    }
    case XCB_KEY_PRESS:
    case XCB_KEY_RELEASE: {
      auto* e = reinterpret_cast<xcb_key_press_event_t*>(event);
      auto it = g.windows.find(e->event);
      if (it != g.windows.end())
        it->second->on_key(e->detail, e->state, type == XCB_KEY_PRESS);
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
      auto it = g.windows.find(e->window);
      if (it != g.windows.end() && e->data.data32[0] == g.wm_delete_window &&
          it->second->close_requested()) {
        // The delegate may have deleted the window while answering.
        it = g.windows.find(e->window);
        if (it != g.windows.end()) it->second->destroy();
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
  unix::UnixLoopHandlers handlers;
  handlers.platform_fd = xcb_get_file_descriptor(g.conn);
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
    if (xcb_connection_has_error(g.conn)) g.quit = true;
  };
  handlers.quit_requested = [] { return g.quit.load(); };
  return unix::run_unix_loop(handlers);
}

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
