// Reads window titles back from each platform's native window or test
// compositor, including invalid UTF-8 and embedded NUL input.

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#import <Cocoa/Cocoa.h>
#elif defined(KUMIKOKIT_TEST_XCB)
#include <xcb/xcb.h>
#elif defined(KUMIKOKIT_TEST_WAYLAND)
#include "wayland_test_server.h"
#elif defined(__HAIKU__)
#include <Application.h>
#include <Window.h>
#endif

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

#include "kumikokit/canvas.h"
#include "kumikokit/window.h"

namespace {

constexpr int kSkipped = 77;

struct EmptyDelegate final : kumiko::WindowDelegate {
  void on_paint(kumiko::Canvas&) override {}
};

struct NativeWindow {
#if defined(_WIN32)
  HWND hwnd = nullptr;
  bool valid() const { return hwnd != nullptr; }
#elif defined(__APPLE__)
  __strong NSWindow* ns_window = nil;
  bool valid() const { return ns_window != nil; }
#elif defined(KUMIKOKIT_TEST_XCB)
  xcb_window_t id = 0;
  bool valid() const { return id != 0; }
#elif defined(KUMIKOKIT_TEST_WAYLAND)
  int index = -1;
  bool valid() const { return index >= 0; }
#elif defined(__HAIKU__)
  BWindow* bwin = nullptr;
  bool valid() const { return bwin != nullptr; }
#else
  bool valid() const { return false; }
#endif
};

#if defined(_WIN32)
std::string wide_to_utf8(const std::wstring& text) {
  if (text.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                    static_cast<int>(text.size()), nullptr, 0,
                                    nullptr, nullptr);
  if (n <= 0) return {};
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(),
                      static_cast<int>(text.size()), out.data(), n, nullptr,
                      nullptr);
  return out;
}

std::string read_title(const NativeWindow& native) {
  if (!native.hwnd) return {};
  const int len = GetWindowTextLengthW(native.hwnd);
  if (len <= 0) return {};
  std::wstring wide(static_cast<size_t>(len) + 1, L'\0');
  const int got = GetWindowTextW(native.hwnd, wide.data(), len + 1);
  if (got <= 0) return {};
  wide.resize(static_cast<size_t>(got));
  return wide_to_utf8(wide);
}

bool titles_equal(const NativeWindow& native, const std::string& expected) {
  return read_title(native) == expected;
}
#elif defined(__APPLE__)
std::string ns_to_utf8(NSString* text) {
  if (!text) return {};
  const char* utf8 = [text UTF8String];
  return utf8 ? std::string(utf8) : std::string();
}

std::string read_title(const NativeWindow& native) {
  if (!native.ns_window) return {};
  return ns_to_utf8([native.ns_window title]);
}

bool titles_equal(const NativeWindow& native, const std::string& expected) {
  return read_title(native) == expected;
}
#elif defined(KUMIKOKIT_TEST_XCB)
bool x11_read_titles(const NativeWindow& native, std::string* net_title,
                     std::string* wm_title) {
  xcb_connection_t* conn = xcb_connect(nullptr, nullptr);
  if (!conn || xcb_connection_has_error(conn)) {
    if (conn) xcb_disconnect(conn);
    return false;
  }
  const auto intern = [conn](const char* name) -> xcb_atom_t {
    xcb_intern_atom_cookie_t cookie = xcb_intern_atom(
        conn, 0, static_cast<uint16_t>(std::strlen(name)), name);
    xcb_intern_atom_reply_t* reply =
        xcb_intern_atom_reply(conn, cookie, nullptr);
    const xcb_atom_t atom = reply ? reply->atom : XCB_ATOM_NONE;
    std::free(reply);
    return atom;
  };
  const auto read_property =
      [conn](xcb_window_t window, xcb_atom_t property, xcb_atom_t* type,
             std::string* out) -> bool {
    xcb_get_property_cookie_t cookie =
        xcb_get_property(conn, 0, window, property, XCB_ATOM_ANY, 0, 65536);
    xcb_get_property_reply_t* reply =
        xcb_get_property_reply(conn, cookie, nullptr);
    if (!reply) return false;
    bool ok = false;
    if (reply->type != XCB_ATOM_NONE) {
      *type = reply->type;
      const int length = xcb_get_property_value_length(reply);
      const char* data =
          static_cast<const char*>(xcb_get_property_value(reply));
      if (length > 0 && data)
        out->assign(data, static_cast<size_t>(length));
      else
        out->clear();
      ok = true;
    }
    std::free(reply);
    return ok;
  };

  const xcb_atom_t net_wm_name = intern("_NET_WM_NAME");
  const xcb_atom_t utf8_string = intern("UTF8_STRING");
  xcb_atom_t net_type = XCB_ATOM_NONE;
  xcb_atom_t wm_type = XCB_ATOM_NONE;
  bool ok = net_wm_name != XCB_ATOM_NONE &&
            utf8_string != XCB_ATOM_NONE &&
            read_property(native.id, net_wm_name, &net_type, net_title) &&
            read_property(native.id, XCB_ATOM_WM_NAME, &wm_type, wm_title);
  ok = ok && net_type == utf8_string && wm_type == XCB_ATOM_STRING;
  // Wait for the server before closing this second connection.
  std::free(
      xcb_get_input_focus_reply(conn, xcb_get_input_focus(conn), nullptr));
  xcb_disconnect(conn);
  return ok;
}

std::string read_title(const NativeWindow& native) {
  std::string net_title;
  std::string wm_title;
  if (!x11_read_titles(native, &net_title, &wm_title)) return {};
  return net_title;
}

bool titles_equal(const NativeWindow& native, const std::string& expected) {
  std::string net_title;
  std::string wm_title;
  return x11_read_titles(native, &net_title, &wm_title) &&
         net_title == expected && wm_title == expected;
}
#elif defined(KUMIKOKIT_TEST_WAYLAND)
std::string read_title(const NativeWindow& native) {
  if (native.index < 0) return {};
  return wayland_test_server::window_title(native.index);
}

bool titles_equal(const NativeWindow& native, const std::string& expected) {
  return read_title(native) == expected;
}
#elif defined(__HAIKU__)
std::string read_title(const NativeWindow& native) {
  if (!native.bwin) return {};
  if (!native.bwin->Lock()) return {};
  const char* title = native.bwin->Title();
  const std::string out = title ? title : "";
  native.bwin->Unlock();
  return out;
}

bool titles_equal(const NativeWindow& native, const std::string& expected) {
  return read_title(native) == expected;
}
#else
std::string read_title(const NativeWindow&) { return {}; }
bool titles_equal(const NativeWindow&, const std::string&) { return false; }
#endif

NativeWindow attach_native(kumiko::Window* window,
                           const std::string& expected_title) {
  NativeWindow native;
  if (!window) return native;
#if defined(_WIN32)
  native.hwnd = reinterpret_cast<HWND>(window->native_handle());
#elif defined(__APPLE__)
  NSString* wanted = [NSString stringWithUTF8String:expected_title.c_str()];
  for (NSWindow* candidate in [NSApp windows]) {
    if ([[candidate title] isEqualToString:wanted]) {
      native.ns_window = candidate;
      break;
    }
  }
#elif defined(KUMIKOKIT_TEST_XCB)
  native.id = static_cast<xcb_window_t>(window->native_handle());
#elif defined(KUMIKOKIT_TEST_WAYLAND)
  // Server indices follow creation order, but windows_created() updates on
  // the server thread after the client request is processed.
  static int attached = 0;
  ++attached;
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(2000);
  while (wayland_test_server::windows_created() < attached &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  if (wayland_test_server::windows_created() < attached) {
    std::printf("FAIL: Wayland window was not created before the timeout\n");
    return native;
  }
  native.index = attached - 1;
#elif defined(__HAIKU__)
  if (be_app) {
    for (int32 i = 0; BWindow* candidate = be_app->WindowAt(i); ++i) {
      if (!candidate->Lock()) continue;
      const char* title = candidate->Title();
      const bool match = title && expected_title == title;
      candidate->Unlock();
      if (match) {
        native.bwin = candidate;
        break;
      }
    }
  }
#else
  (void)expected_title;
#endif
  return native;
}

bool wait_title(const NativeWindow& native, const std::string& expected,
                int timeout_ms = 2000) {
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(timeout_ms);
  while (true) {
    if (titles_equal(native, expected)) return true;
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
#if defined(KUMIKOKIT_TEST_WAYLAND)
  if (!wayland_test_server::start()) {
    std::printf("FAIL: Wayland test server did not start\n");
    return 1;
  }
#endif
  using namespace kumiko;
  const std::string replacement = "\xEF\xBF\xBD";
  const std::string initial_title = "Initial Документ";
  const std::string non_latin = "Документ 42 日本語";
  const std::string invalid =
      std::string("bad") + "\xFF" + "\xC3";
  const std::string invalid_expected =
      std::string("bad") + replacement + replacement;
  const std::string with_nul("left\0right", 10);
  const std::string with_nul_expected =
      std::string("left") + replacement + "right";
  const std::string bad_creation = std::string("bad") + "\xFF" +
                                  "\xC3" + '\0' + "end";
  const std::string bad_creation_expected =
      std::string("bad") + replacement + replacement + replacement + "end";
  std::string long_title;
  for (int i = 0; i < 2000; ++i) long_title += "\xE7\x95\x8C";
#if defined(KUMIKOKIT_TEST_WAYLAND)
  // "界" is three bytes; 4000-byte limit truncates to 1333 whole characters.
  const std::string long_expected = long_title.substr(0, 3999);
#else
  const std::string long_expected = long_title;
#endif

  EmptyDelegate delegate;
  WindowDesc desc;
  desc.title = initial_title;
  desc.width = 320;
  desc.height = 200;
  auto window = Window::create(desc, delegate);
  if (!window) {
    std::printf("no display, skipped\n");
    return kSkipped;
  }
  window->show();
  NativeWindow native = attach_native(window.get(), initial_title);
  int failures = 0;
  const auto check_title = [&](const NativeWindow& target,
                               const std::string& expected,
                               const char* what) {
    if (!wait_title(target, expected)) {
      std::printf("FAIL: %s: expected %zu bytes, got %zu bytes\n", what,
                  expected.size(), read_title(target).size());
      ++failures;
    }
  };

  if (!native.valid()) {
    std::printf("FAIL: could not find native window\n");
    ++failures;
  }
  check_title(native, initial_title, "creation title");

  window->set_title(non_latin);
  check_title(native, non_latin, "non-Latin title");
#if defined(__APPLE__)
  if (native.ns_window) {
    NSString* expected =
        [NSString stringWithUTF8String:non_latin.c_str()];
    if (![[native.ns_window accessibilityTitle] isEqualToString:expected]) {
      std::printf("FAIL: Accessibility title did not follow window title\n");
      ++failures;
    }
  }
#endif
  window->set_title("");
  check_title(native, "", "empty title");
  window->set_title(long_title);
  check_title(native, long_expected, "long title");
  window->set_title(invalid);
  check_title(native, invalid_expected, "invalid UTF-8 title");
  window->set_title(with_nul);
  check_title(native, with_nul_expected, "embedded NUL title");
  window->set_title(non_latin);
  check_title(native, non_latin, "repeated title first");
  window->set_title(non_latin);
  check_title(native, non_latin, "repeated title second");

  // Setting before show() and invalid bytes at creation.
  EmptyDelegate before_delegate;
  WindowDesc before_desc;
  before_desc.title = "Before show";
  before_desc.width = 260;
  before_desc.height = 160;
  auto before = Window::create(before_desc, before_delegate);
  NativeWindow before_native;
  if (!before) {
    std::printf("FAIL: could not create before-show window\n");
    ++failures;
  } else {
    before_native = attach_native(before.get(), "Before show");
    check_title(before_native, "Before show", "before-show creation title");
    before->set_title(non_latin);
    check_title(before_native, non_latin, "title before show");
    before->show();
    check_title(before_native, non_latin, "title after show");
  }

  EmptyDelegate bad_delegate;
  WindowDesc bad_desc;
  bad_desc.title = bad_creation;
  bad_desc.width = 240;
  bad_desc.height = 150;
  auto bad = Window::create(bad_desc, bad_delegate);
  NativeWindow bad_native;
  if (!bad) {
    std::printf("FAIL: could not create invalid-title window\n");
    ++failures;
  } else {
    bad_native = attach_native(bad.get(), bad_creation_expected);
    check_title(bad_native, bad_creation_expected,
                "creation invalid UTF-8 and NUL");
  }

#if defined(__APPLE__)
  // Keep AppKit from terminating the process when the tested window closes.
  EmptyDelegate keeper_delegate;
  WindowDesc keeper_desc;
  keeper_desc.title = "kk title keeper";
  keeper_desc.width = 200;
  keeper_desc.height = 120;
  auto keeper = Window::create(keeper_desc, keeper_delegate);
#endif

  window->close();
  window->set_title("After close");
#if defined(__APPLE__)
  if (native.ns_window) {
    NSString* expected_ns =
        [NSString stringWithUTF8String:non_latin.c_str()];
    if (![[native.ns_window title] isEqualToString:expected_ns]) {
      std::printf("FAIL: title changed after close\n");
      ++failures;
    }
  }
#endif
  if (before) {
    before->close();
    before->set_title("After close too");
  }
  if (bad) {
    bad->close();
    bad->set_title("After close bad");
  }

#if defined(__APPLE__)
  if (keeper) (void)keeper.release();
#endif
  if (failures) {
    std::printf("%d title check(s) failed\n", failures);
    return 1;
  }
  std::printf("window title: all checks passed\n");
  return 0;
}
