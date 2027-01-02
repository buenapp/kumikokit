// Kumiko Kit Win32 platform backend (M1).
//
// Paints with the native Direct2D/DirectWrite canvas straight into the
// window DC (Blend2D when KUMIKOKIT_WIN32_NATIVE_CANVAS is off).
// Logical units are DIP; physical = logical * (GetDpiForWindow / 96).

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>

#include <imm.h>
#include <objbase.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlguid.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "../../core/app_loop.h"
#include "../../core/drop_host.h"
#if KUMIKOKIT_WIN32_NATIVE_CANVAS
#include "../../raster/d2d_canvas.h"
#else
#include "../../raster/blend2d_canvas.h"
#endif
#include "../../raster/platform_text.h"
#include "kumikokit/app.h"
#include "kumikokit/embed.h"
#include "kumikokit/image.h"
#include "kumikokit/measure.h"
#include "kumikokit/ui/tree_row.h"
#include "kumikokit/window.h"
#include "platform/click_counter.h"
#include "platform/window_title.h"

#include "win32_a11y.h"
#include "win32_drop.h"

namespace kumiko {
namespace {

constexpr wchar_t kClassName[] = L"KumikoWindow";
int g_window_count = 0;
bool g_quit_posted = false;
platform::ClickCounter g_click_counter;

// Loop services (M8.1): one WM_TIMER re-armed to the nearest LoopCore
// deadline and a posted-message wake, both routed through a Kumiko-owned
// message-only HWND so DispatchMessage delivers them no matter who owns
// the pump — kumiko::run() in owned mode, the host's loop in embedded
// mode (docs/event-loop-embedding.md).
constexpr UINT_PTR kLoopTimerId = 1;
constexpr UINT kMsgPosted = WM_APP + 0x100;
constexpr wchar_t kLoopClassName[] = L"KumikoLoop";
HWND g_loop_hwnd = nullptr;

LRESULT CALLBACK loop_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == kMsgPosted) {
    detail::loop_core().run_pending();
    return 0;
  }
  if (msg == WM_TIMER && wp == kLoopTimerId) {
    detail::loop_core().run_due_timers(std::chrono::steady_clock::now());
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

// Creates the message-only loop window on the calling thread (idempotent;
// must be the UI thread).
void ensure_loop_window() {
  if (g_loop_hwnd) return;
  HINSTANCE inst = GetModuleHandleW(nullptr);
  WNDCLASSEXW wc{sizeof(wc)};
  wc.lpfnWndProc = &loop_wnd_proc;
  wc.hInstance = inst;
  wc.lpszClassName = kLoopClassName;
  RegisterClassExW(&wc);  // already-registered is fine
  g_loop_hwnd = CreateWindowExW(0, kLoopClassName, L"", 0, 0, 0, 0, 0,
                                HWND_MESSAGE, nullptr, inst, nullptr);
}

void install_win32_loop_hooks() {
  ensure_loop_window();
  detail::install_loop_hooks({
      .arm_timer = [](std::optional<std::chrono::milliseconds> delay) {
        if (delay) {
          SetTimer(g_loop_hwnd, kLoopTimerId,
                   static_cast<UINT>(
                       std::max<decltype(delay->count())>(delay->count(), 1)),
                   nullptr);
        } else {
          KillTimer(g_loop_hwnd, kLoopTimerId);
        }
      },
      .wake = [] {
        if (g_loop_hwnd) PostMessageW(g_loop_hwnd, kMsgPosted, 0, 0);
      },
  });
}

std::string utf8_of(const std::wstring& w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(),
                                    nullptr, 0, nullptr, nullptr);
  std::string out(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), out.data(), n,
                      nullptr, nullptr);
  return out;
}

std::wstring wide_of(std::string_view u) {
  if (u.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, u.data(), (int)u.size(),
                                    nullptr, 0);
  std::wstring out(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, u.data(), (int)u.size(), out.data(), n);
  return out;
}

std::wstring block_reason_wide(std::string_view reason) {
  std::wstring out = wide_of(platform::sanitize_window_title(reason));
  if (out.size() >= MAX_STR_BLOCKREASON) {
    out.resize(MAX_STR_BLOCKREASON - 1);
    if (out.back() >= 0xD800 && out.back() <= 0xDBFF) out.pop_back();
  }
  return out;
}

uint32_t map_vk(WPARAM vk) {
  switch (vk) {
    case VK_BACK: return kKeyBackspace;
    case VK_RETURN: return kKeyEnter;
    case VK_ESCAPE: return kKeyEscape;
    case VK_DELETE: return kKeyDelete;
    case VK_LEFT: return kKeyLeft;
    case VK_RIGHT: return kKeyRight;
    case VK_HOME: return kKeyHome;
    case VK_END: return kKeyEnd;
    case VK_PRIOR: return kKeyPageUp;
    case VK_NEXT: return kKeyPageDown;
    case VK_TAB: return kKeyTab;
    case VK_SPACE: return kKeySpace;
    case VK_UP: return kKeyUp;
    case VK_DOWN: return kKeyDown;
    default: return static_cast<uint32_t>(vk);  // VK letters are uppercase
  }
}

// Per-monitor v2 has to be requested before the process creates its
// first window; a process left DPI-unaware has its client area
// bitmap-stretched by the OS, which blurs every glyph and border.
void ensure_dpi_awareness() {
  static std::atomic<bool> requested{false};
  if (requested.exchange(true)) return;
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
}

// DPI a new window starts at: the owner's for dialogs, the system DPI
// otherwise (WM_DPICHANGED corrects it once the window lands).
UINT initial_dpi(HWND owner) {
  return owner ? GetDpiForWindow(owner) : GetDpiForSystem();
}

// Window rect for a logical client size at `dpi`.
RECT window_rect_for(int width, int height, UINT dpi, DWORD style,
                     DWORD ex_style) {
  RECT rc{0, 0, MulDiv(width, dpi, 96), MulDiv(height, dpi, 96)};
  AdjustWindowRectExForDpi(&rc, style, FALSE, ex_style, dpi);
  return rc;
}

bool ensure_ole_apartment() {
  static const bool entered = [] {
    if (SUCCEEDED(OleInitialize(nullptr))) return true;
    OutputDebugStringW(
        L"kumikokit: drag and drop is off because the UI thread is in COM's "
        L"multithreaded apartment; initialize it with "
        L"COINIT_APARTMENTTHREADED.\n");
    return false;
  }();
  return entered;
}

struct Win32DropState {
  HWND hwnd = nullptr;
  WindowDelegate* delegate = nullptr;
  float scale = 1.0f;
  bool open = false;
  bool drag_seen = false;
  bool drag_active = false;
};

class Win32DropTarget;

std::map<HWND, Win32DropTarget*> g_drop_targets;

class Win32DropTarget final : public IDropTarget {
 public:
  explicit Win32DropTarget(std::shared_ptr<Win32DropState> state)
      : state_(std::move(state)) {
    if (FAILED(CoCreateInstance(CLSID_DragDropHelper, nullptr,
                                CLSCTX_INPROC_SERVER,
                                __uuidof(IDropTargetHelper),
                                reinterpret_cast<void**>(&helper_))))
      helper_ = nullptr;
  }

  ~Win32DropTarget() {
    if (helper_) {
      if (helper_entered_) helper_->DragLeave();
      helper_->Release();
    }
  }

  ULONG STDMETHODCALLTYPE AddRef() override {
    return static_cast<ULONG>(InterlockedIncrement(&refs_));
  }

  ULONG STDMETHODCALLTYPE Release() override {
    const LONG left = InterlockedDecrement(&refs_);
    if (left == 0) delete this;
    return static_cast<ULONG>(left);
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid,
                                           void** out) override {
    if (!out) return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDropTarget)) {
      *out = static_cast<IDropTarget*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }

  HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD,
                                      POINTL pt, DWORD* effect) override {
    if (!effect) return E_POINTER;
    const DWORD allowed = *effect;
    *effect = DROPEFFECT_NONE;
    auto state = state_;
    if (!state) return S_OK;
    if (state->drag_seen) end_drag(true);
    if (!can_receive(*state) || !data ||
        (allowed & DROPEFFECT_COPY) == 0)
      return S_OK;
    bool files = false;
    bool text = false;
    if (!available_formats(data, &files, &text)) return S_OK;
    formats_files_ = files;
    formats_text_ = text;
    Point local;
    if (!point_to_logical(*state, pt, &local)) return S_OK;
    WindowDelegate* delegate = state->delegate;
    if (!delegate) return S_OK;
    state->drag_seen = true;
    state->drag_active = true;
    const DropKind kind = delegate->on_drag({local, files, text});
    if (!state->open) return S_OK;
    if (!can_receive(*state)) {
      end_drag(true);
      return S_OK;
    }
    last_kind_ =
        (kind == DropKind::Files || kind == DropKind::Text) ? kind
                                                             : DropKind::None;
    last_position_ = local;
    state->drag_active = last_kind_ != DropKind::None;
    *effect = last_kind_ != DropKind::None ? DROPEFFECT_COPY
                                           : DROPEFFECT_NONE;
    if (helper_) {
      POINT screen{pt.x, pt.y};
      if (SUCCEEDED(helper_->DragEnter(state->hwnd, data, &screen,
                                       *effect)))
        helper_entered_ = true;
    }
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL pt,
                                     DWORD* effect) override {
    if (!effect) return E_POINTER;
    const DWORD allowed = *effect;
    *effect = DROPEFFECT_NONE;
    auto state = state_;
    if (!state || !state->open) return S_OK;
    if (!can_receive(*state) || (allowed & DROPEFFECT_COPY) == 0 ||
        (!formats_files_ && !formats_text_) || !state->drag_seen) {
      end_drag(true);
      return S_OK;
    }
    Point local;
    if (!point_to_logical(*state, pt, &local)) return S_OK;
    WindowDelegate* delegate = state->delegate;
    if (!delegate) return S_OK;
    state->drag_active = true;
    const DropKind kind = delegate->on_drag(
        {local, formats_files_, formats_text_});
    if (!state->open) return S_OK;
    if (!can_receive(*state)) {
      end_drag(true);
      return S_OK;
    }
    last_kind_ =
        (kind == DropKind::Files || kind == DropKind::Text) ? kind
                                                             : DropKind::None;
    last_position_ = local;
    state->drag_active = last_kind_ != DropKind::None;
    *effect = last_kind_ != DropKind::None ? DROPEFFECT_COPY
                                           : DROPEFFECT_NONE;
    if (helper_ && helper_entered_) {
      POINT screen{pt.x, pt.y};
      helper_->DragOver(&screen, *effect);
    }
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE DragLeave() override {
    auto state = state_;
    if (!state || !state->open) return S_OK;
    end_drag(true);
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL pt,
                                 DWORD* effect) override {
    if (!effect) return E_POINTER;
    const DWORD allowed = *effect;
    *effect = DROPEFFECT_NONE;
    auto state = state_;
    if (!state || !state->open) return S_OK;
    if (!can_receive(*state) || !data ||
        (allowed & DROPEFFECT_COPY) == 0) {
      end_drag(true);
      return S_OK;
    }
    WindowDelegate* delegate = state->delegate;
    if (!delegate) {
      end_drag(true);
      return S_OK;
    }
    Point local;
    if (!point_to_logical(*state, pt, &local)) {
      end_drag(true);
      return S_OK;
    }
    if (!formats_files_ && !formats_text_) {
      end_drag(true);
      return S_OK;
    }
    if (local.x != last_position_.x || local.y != last_position_.y) {
      const DropKind asked = delegate->on_drag(
          {local, formats_files_, formats_text_});
      if (!state->open) return S_OK;
      if (!can_receive(*state)) {
        end_drag(true);
        return S_OK;
      }
      last_kind_ = (asked == DropKind::Files || asked == DropKind::Text)
                       ? asked
                       : DropKind::None;
      last_position_ = local;
    }
    if (last_kind_ != DropKind::Files && last_kind_ != DropKind::Text) {
      finish_helper(data, pt, DROPEFFECT_NONE);
      end_drag(true);
      return S_OK;
    }
    detail::DropHostHooks hooks;
    const bool has_hooks =
        detail::drop_host_for(delegate, &hooks) && hooks.release;
    DropKind kind = last_kind_;
    uint64_t token = 0;
    if (has_hooks) {
      token = hooks.release(hooks.context, &kind);
      if (!state->open) return S_OK;
      if (!token ||
          (kind != DropKind::Files && kind != DropKind::Text)) {
        state->drag_seen = false;
        state->drag_active = false;
        last_kind_ = DropKind::None;
        formats_files_ = false;
        formats_text_ = false;
        finish_helper(data, pt, DROPEFFECT_NONE);
        return S_OK;
      }
    }
    state->drag_seen = false;
    state->drag_active = false;
    last_kind_ = DropKind::None;
    formats_files_ = false;
    formats_text_ = false;
    DropEvent event;
    event.position = last_position_;
    event.kind = kind;
    bool ok = false;
    FORMATETC format{};
    format.cfFormat =
        static_cast<CLIPFORMAT>(kind == DropKind::Files ? CF_HDROP
                                                        : CF_UNICODETEXT);
    format.dwAspect = DVASPECT_CONTENT;
    format.lindex = -1;
    format.tymed = TYMED_HGLOBAL;
    STGMEDIUM medium{};
    const HRESULT hr = data->GetData(&format, &medium);
    if (SUCCEEDED(hr)) {
      if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal) {
        if (kind == DropKind::Files) {
          event.files = win32_drop::files_from_hdrop(medium.hGlobal);
          ok = !event.files.empty();
        } else {
          ok = win32_drop::text_from_hglobal(medium.hGlobal, event.text);
        }
      }
      ReleaseStgMedium(&medium);
    }
    if (!state->open) return S_OK;
    if (!ok) {
      finish_helper(data, pt, DROPEFFECT_NONE);
      if (has_hooks) {
        if (hooks.fail) hooks.fail(hooks.context, token);
      } else {
        delegate->on_drag_leave();
      }
      return S_OK;
    }
    *effect = DROPEFFECT_COPY;
    finish_helper(data, pt, *effect);
    if (!state->open) return S_OK;
    if (has_hooks) {
      if (hooks.deliver) hooks.deliver(hooks.context, token, event);
    } else {
      delegate->on_drop(event);
    }
    return S_OK;
  }

  // Called before the window is destroyed: no callbacks, and the object
  // stays safe for references held elsewhere.
  void window_closing() {
    AddRef();
    if (helper_ && helper_entered_) {
      helper_->DragLeave();
      helper_entered_ = false;
    }
    auto state = state_;
    if (state) {
      state->drag_seen = false;
      state->drag_active = false;
    }
    Release();
  }

  void detach() {
    auto state = state_;
    if (state) {
      state->open = false;
      state->drag_seen = false;
      state->drag_active = false;
      state->delegate = nullptr;
      state->hwnd = nullptr;
    }
    if (helper_) {
      if (helper_entered_) {
        helper_->DragLeave();
        helper_entered_ = false;
      }
      helper_->Release();
      helper_ = nullptr;
    }
    last_kind_ = DropKind::None;
    formats_files_ = false;
    formats_text_ = false;
  }

 private:
  static bool available_formats(IDataObject* data, bool* files,
                                bool* text) {
    *files = false;
    *text = false;
    if (!data) return false;
    FORMATETC format{};
    format.dwAspect = DVASPECT_CONTENT;
    format.lindex = -1;
    format.tymed = TYMED_HGLOBAL;
    format.cfFormat = static_cast<CLIPFORMAT>(CF_HDROP);
    *files = data->QueryGetData(&format) == S_OK;
    format.cfFormat = static_cast<CLIPFORMAT>(CF_UNICODETEXT);
    *text = data->QueryGetData(&format) == S_OK;
    return *files || *text;
  }

  static bool can_receive(const Win32DropState& state) {
    return state.open && state.hwnd && IsWindow(state.hwnd) &&
           IsWindowVisible(state.hwnd) && IsWindowEnabled(state.hwnd);
  }

  static bool point_to_logical(const Win32DropState& state, POINTL pt,
                               Point* out) {
    if (!state.hwnd || !out) return false;
    POINT point{pt.x, pt.y};
    if (!ScreenToClient(state.hwnd, &point)) return false;
    const float scale = state.scale > 0.0f ? state.scale : 1.0f;
    *out = {static_cast<float>(point.x) / scale,
            static_cast<float>(point.y) / scale};
    return true;
  }

  void end_drag(bool notify) {
    auto state = state_;
    const bool had_drag = state && state->drag_seen;
    if (state) {
      state->drag_seen = false;
      state->drag_active = false;
    }
    last_kind_ = DropKind::None;
    formats_files_ = false;
    formats_text_ = false;
    if (helper_ && helper_entered_) {
      helper_->DragLeave();
      helper_entered_ = false;
    }
    if (notify && had_drag && state && state->open && state->delegate) {
      WindowDelegate* delegate = state->delegate;
      delegate->on_drag_leave();
    }
  }

  void finish_helper(IDataObject* data, POINTL pt, DWORD effect) {
    if (!helper_ || !helper_entered_) return;
    if (data) {
      POINT screen{pt.x, pt.y};
      helper_->Drop(data, &screen, effect);
    } else {
      helper_->DragLeave();
    }
    helper_entered_ = false;
  }

  LONG refs_ = 1;
  std::shared_ptr<Win32DropState> state_;
  IDropTargetHelper* helper_ = nullptr;
  bool helper_entered_ = false;
  bool formats_files_ = false;
  bool formats_text_ = false;
  DropKind last_kind_ = DropKind::None;
  Point last_position_{};
};

class Win32Window;
void win32_window_created(Win32Window* window);
void win32_window_closed(Win32Window* window);
void win32_window_activated(Win32Window* window);
void win32_window_scale_changed(Win32Window* window);

class Win32Window final : public Window {
 public:
  Win32Window(const WindowDesc& desc, WindowDelegate& delegate,
              HWND parent = nullptr)
      : delegate_(delegate), embed_(parent != nullptr) {
    ensure_dpi_awareness();
#if !KUMIKOKIT_WIN32_NATIVE_CANVAS
    canvas_->set_default_font_path(platform::default_ui_font_path());
#endif

    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &Win32Window::wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);  // already-registered is fine

    DWORD style = WS_OVERLAPPEDWINDOW;
    DWORD ex_style = 0;
    HWND owner = nullptr;
    if (parent) {
      // Embed mode: host-owned geometry in physical pixels.
      style = WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS;
    } else if (desc.dialog) {
      style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
      ex_style = WS_EX_DLGMODALFRAME;
      if (desc.owner_handle)
        owner = reinterpret_cast<HWND>(desc.owner_handle);
      const RECT rc = window_rect_for(desc.width, desc.height,
                                      initial_dpi(owner), style, ex_style);
      hwnd_ = CreateWindowExW(ex_style, kClassName, L"", style,
                              CW_USEDEFAULT, CW_USEDEFAULT,
                              rc.right - rc.left, rc.bottom - rc.top, owner,
                              nullptr, inst, this);
      if (hwnd_) set_title(desc.title);
      if (hwnd_ && owner) {
        owner_hwnd_ = owner;
        modal_ = desc.modal;
        RECT orc, wr;
        GetWindowRect(owner, &orc);
        GetWindowRect(hwnd_, &wr);
        const int w = wr.right - wr.left;
        const int h = wr.bottom - wr.top;
        const int x = orc.left + ((orc.right - orc.left) - w) / 2;
        const int y = orc.top + ((orc.bottom - orc.top) - h) / 2;
        SetWindowPos(hwnd_, nullptr, x, y, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (modal_) EnableWindow(owner_hwnd_, FALSE);
      }
      if (hwnd_ && !embed_) {
        ++g_window_count;
        win32_window_created(this);
      }
      apply_icon(desc);
      setup_drop();
      return;
    }
    const RECT rc = window_rect_for(desc.width, desc.height,
                                    initial_dpi(nullptr), style, ex_style);

    hwnd_ = CreateWindowExW(ex_style, kClassName, L"", style,
                            CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left,
                            rc.bottom - rc.top, parent, nullptr, inst, this);
    if (hwnd_) set_title(desc.title);
    if (hwnd_ && !embed_) {
      ++g_window_count;
      win32_window_created(this);
    }
    apply_icon(desc);
    setup_drop();
  }

  ~Win32Window() override {
    const HWND hwnd = hwnd_;
    if (hwnd && owns(hwnd)) {
      if (drop_target_) drop_target_->window_closing();
      if (owns(hwnd)) DestroyWindow(hwnd);
    }
    win32_window_closed(this);
    release_owner();
    if (menu_bar_) DestroyMenu(menu_bar_);  // SetMenu menus are not freed
    if (icon_) DestroyIcon(icon_);
  }

  bool is_valid() const { return hwnd_ != nullptr; }
  HWND hwnd() const { return hwnd_; }
  uintptr_t native_handle() const override {
    return reinterpret_cast<uintptr_t>(hwnd_);
  }

  void set_title(std::string_view title) override {
    if (!hwnd_) return;
    const std::string clean = platform::sanitize_window_title(title);
    if (clean == title_) return;
    title_ = clean;
    SetWindowTextW(hwnd_, wide_of(title_).c_str());
  }

  void show() override {
    const HWND hwnd = hwnd_;
    if (!embed_) win32_window_activated(this);
    ShowWindow(hwnd, SW_SHOW);
    // Showing reports the size, and the delegate may delete this window then.
    if (!owns(hwnd)) return;
    if (owner_hwnd_) {
      SetForegroundWindow(hwnd);
      SetFocus(hwnd);
    }
    UpdateWindow(hwnd);
  }

  void close() override {
    const HWND hwnd = hwnd_;
    if (!hwnd || !owns(hwnd)) return;
    if (drop_target_) drop_target_->window_closing();
    if (owns(hwnd)) DestroyWindow(hwnd);
  }

  void invalidate() override {
    // A null handle would repaint every window on the desktop.
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
  }

  void set_cursor(CursorShape shape) override {
    LPCWSTR id = IDC_ARROW;
    if (shape == CursorShape::ResizeHorizontal) id = IDC_SIZEWE;
    else if (shape == CursorShape::ResizeVertical) id = IDC_SIZENS;
    if (hwnd_) SetCursor(LoadCursorW(nullptr, id));
  }

  Size client_size() const override {
    RECT rc{};  // stays empty once the window is closed
    GetClientRect(hwnd_, &rc);
    return {static_cast<float>(rc.right) / scale_,
            static_cast<float>(rc.bottom) / scale_};
  }

  float scale_factor() const override { return scale_; }

  bool supports_native_menu_bar() const override { return true; }

  void set_native_menu_bar(std::vector<Menu> menus,
                           MenuHandler handler) override {
    menu_handler_ = std::move(handler);
    HMENU bar = static_cast<HMENU>(platform::win32::create_menu_bar(menus));
    HMENU old = menu_bar_;
    SetMenu(hwnd_, bar);
    menu_bar_ = bar;
    if (old) DestroyMenu(old);
    DrawMenuBar(hwnd_);
  }

 private:
  static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Win32Window* self;
    if (msg == WM_NCCREATE) {
      auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
      self = static_cast<Win32Window*>(cs->lpCreateParams);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
      self->hwnd_ = hwnd;
      self->scale_ = GetDpiForWindow(hwnd) / 96.0f;
    } else {
      self = reinterpret_cast<Win32Window*>(
          GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (msg == WM_NCDESTROY) {
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
      self = nullptr;
    }
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    return self->handle_message(msg, wp, lp);
  }

  // Whether `hwnd` is still open and belongs to this window. Touches no
  // member, so it may be asked after a callback that may have deleted this.
  bool owns(HWND hwnd) const {
    return reinterpret_cast<const Win32Window*>(
               GetWindowLongPtrW(hwnd, GWLP_USERDATA)) == this;
  }

  LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
      case WM_ERASEBKGND:
        return 1;  // we paint everything

      case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
          set_cursor(delegate_.cursor_shape());
          return TRUE;
        }
        break;

      case WM_GETOBJECT:
        // UIA bridge (win32_a11y.cpp); other clients fall through.
        if (LRESULT r = a11y_wm_getobject(hwnd_, delegate_, wp, lp)) return r;
        break;

      case WM_SETFOCUS:
        if (!embed_) {
          win32_window_activated(this);
          a11y_window_focus_gained(hwnd_, delegate_);
        }
        break;

      case WM_KILLFOCUS:
        if (!embed_) a11y_window_focus_lost(hwnd_);
        break;

      case WM_IME_SETCONTEXT:
        // The preedit is drawn inline; suppress the system comp window.
        lp &= ~ISC_SHOWUICOMPOSITIONWINDOW;
        return DefWindowProcW(hwnd_, msg, wp, lp);

      case WM_IME_STARTCOMPOSITION: {
        const HWND hwnd = hwnd_;
        IMETarget* ime = delegate_.ime_target();
        if (!ime) break;
        ime->ime_composition_begin();
        // The target may have deleted itself or this window.
        if (!owns(hwnd)) return 0;
        ime = delegate_.ime_target();
        if (!ime) return 0;
        if (HIMC himc = ImmGetContext(hwnd)) {
          const Rect caret = ime->ime_caret_rect();
          COMPOSITIONFORM cf{};
          cf.dwStyle = CFS_POINT;
          cf.ptCurrentPos = {static_cast<LONG>(caret.x * scale_),
                             static_cast<LONG>(caret.y * scale_)};
          ImmSetCompositionWindow(himc, &cf);
          ImmReleaseContext(hwnd, himc);
        }
        return 0;
      }

      case WM_IME_COMPOSITION: {
        IMETarget* ime = delegate_.ime_target();
        if (!ime) break;
        const HWND hwnd = hwnd_;
        HIMC himc = ImmGetContext(hwnd);
        if (!himc) break;
        // Everything is read before the target is called, because the target
        // may delete itself or this window.
        const auto read = [himc](DWORD index) {
          const LONG bytes = ImmGetCompositionStringW(himc, index, nullptr, 0);
          std::wstring w(bytes > 0 ? bytes / sizeof(wchar_t) : 0, L'\0');
          if (!w.empty()) ImmGetCompositionStringW(himc, index, w.data(), bytes);
          return w;
        };
        const std::wstring result =
            lp & GCS_RESULTSTR ? read(GCS_RESULTSTR) : std::wstring();
        const bool preedit_changed = lp & (GCS_COMPSTR | GCS_CURSORPOS);
        const std::wstring preedit =
            preedit_changed ? read(GCS_COMPSTR) : std::wstring();
        const LONG cursor =
            lp & GCS_CURSORPOS
                ? ImmGetCompositionStringW(himc, GCS_CURSORPOS, nullptr, 0)
                : 0;
        ImmReleaseContext(hwnd, himc);

        if (lp & GCS_RESULTSTR) {
          ime->ime_composition_commit(utf8_of(result));
          if (!owns(hwnd)) return 0;
          ime = delegate_.ime_target();  // the commit may move focus
        }
        // One message can commit a clause and carry the next preedit.
        if (ime && preedit_changed) {
          if (preedit.empty()) {
            ime->ime_composition_cancel();
          } else {
            IMEComposition comp;
            comp.text = utf8_of(preedit);
            comp.caret = utf8_of(preedit.substr(0, cursor)).size();
            if (!ime->ime_composing()) {
              ime->ime_composition_begin();
              if (!owns(hwnd) || delegate_.ime_target() != ime) return 0;
            }
            ime->ime_composition_update(comp);
          }
        }
        return 0;  // consumed: no WM_CHAR for the result string
      }

      case WM_IME_ENDCOMPOSITION:
        if (IMETarget* ime = delegate_.ime_target())
          ime->ime_composition_cancel();
        return 0;

      case WM_PAINT: {
        PAINTSTRUCT ps;
        const HWND hwnd = hwnd_;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        int w_px = rc.right, h_px = rc.bottom;
        // Held here because the delegate may delete this window while
        // painting. Destroying the window also ends its BeginPaint.
        const auto canvas = canvas_;
#if KUMIKOKIT_WIN32_NATIVE_CANVAS
        bool device_lost = false;
        if (w_px > 0 && h_px > 0 && canvas->attach(hdc, w_px, h_px, scale_)) {
          canvas->begin_frame();
          delegate_.on_paint(*canvas);
          device_lost = !canvas->end_frame();
          if (!owns(hwnd)) return 0;
        }
#else
        if (w_px > 0 && h_px > 0 && canvas->attach(w_px, h_px, scale_)) {
          canvas->begin_frame();
          delegate_.on_paint(*canvas);
          canvas->end_frame();
          if (!owns(hwnd)) return 0;

          BLImageData data;
          bl_image_get_data(&canvas->image(), &data);
          // Blend2D pads rows to its alloc alignment; repack when the
          // stride is not tight or StretchDIBits shears the image.
          const size_t packed = static_cast<size_t>(w_px) * 4;
          const void* bits = data.pixel_data;
          if (static_cast<size_t>(data.stride) != packed) {
            present_scratch_.resize(packed * h_px);
            for (int y = 0; y < h_px; ++y)
              memcpy(present_scratch_.data() + y * packed,
                     static_cast<const uint8_t*>(data.pixel_data) +
                         static_cast<size_t>(y) * data.stride,
                     packed);
            bits = present_scratch_.data();
          }
          BITMAPINFO bmi{};
          bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
          bmi.bmiHeader.biWidth = w_px;
          bmi.bmiHeader.biHeight = -h_px;  // top-down
          bmi.bmiHeader.biPlanes = 1;
          bmi.bmiHeader.biBitCount = 32;
          bmi.bmiHeader.biCompression = BI_RGB;
          StretchDIBits(hdc, 0, 0, w_px, h_px, 0, 0, w_px, h_px, bits, &bmi,
                        DIB_RGB_COLORS, SRCCOPY);
        }
#endif
        EndPaint(hwnd, &ps);
#if KUMIKOKIT_WIN32_NATIVE_CANVAS
        if (device_lost) InvalidateRect(hwnd, nullptr, FALSE);
#endif
        if (owns(hwnd)) a11y_window_stale(hwnd);
        return 0;
      }

      case WM_SIZE: {
        const HWND hwnd = hwnd_;
        Size s = client_size();
        delegate_.on_resize(s);
        if (owns(hwnd)) a11y_window_stale(hwnd);
        return 0;
      }

      case WM_DPICHANGED: {
        scale_ = LOWORD(wp) / 96.0f;
        if (drop_state_) drop_state_->scale = scale_;
        win32_window_scale_changed(this);
        auto* suggested = reinterpret_cast<RECT*>(lp);
        SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left,
                     suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
      }

      case WM_THEMECHANGED:
      case WM_SYSCOLORCHANGE:
      case WM_SETTINGCHANGE:
        tree::refresh_native_icons();
        InvalidateRect(hwnd_, nullptr, FALSE);
        break;

      case WM_MOUSEMOVE: {
        if (!tracking_leave_) {
          TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
          TrackMouseEvent(&tme);
          tracking_leave_ = true;
        }
        mouse_event(MouseKind::Move, lp, MouseButton::None);
        return 0;
      }
      case WM_MOUSELEAVE:
        tracking_leave_ = false;
        delegate_.on_mouse({MouseKind::Leave, {}, MouseButton::None, 0});
        return 0;

      case WM_LBUTTONDOWN:
        SetCapture(hwnd_);
        mouse_event(MouseKind::Down, lp, MouseButton::Left);
        return 0;
      case WM_LBUTTONUP:
        ReleaseCapture();
        mouse_event(MouseKind::Up, lp, MouseButton::Left);
        return 0;
      case WM_MBUTTONDOWN:
        SetCapture(hwnd_);
        mouse_event(MouseKind::Down, lp, MouseButton::Middle);
        return 0;
      case WM_MBUTTONUP:
        ReleaseCapture();
        mouse_event(MouseKind::Up, lp, MouseButton::Middle);
        return 0;
      case WM_RBUTTONDOWN:
        SetCapture(hwnd_);
        mouse_event(MouseKind::Down, lp, MouseButton::Right);
        return 0;
      case WM_RBUTTONUP:
        ReleaseCapture();
        mouse_event(MouseKind::Up, lp, MouseButton::Right);
        return 0;
      case WM_MOUSEWHEEL: {
        float lines = GET_WHEEL_DELTA_WPARAM(wp) / 120.0f * 3.0f;
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd_, &pt);
        delegate_.on_mouse({MouseKind::Wheel,
                            {pt.x / scale_, pt.y / scale_},
                            MouseButton::None, lines});
        return 0;
      }

      case WM_CHAR: {
        char32_t ch = static_cast<char32_t>(wp);
        if (ch >= 0xD800 && ch <= 0xDBFF) {
          pending_high_surrogate_ = ch;  // pair arrives as next WM_CHAR
          return 0;
        }
        if (pending_high_surrogate_) {
          ch = 0x10000 + ((pending_high_surrogate_ - 0xD800) << 10) +
               (ch - 0xDC00);
          pending_high_surrogate_ = 0;
        }
        if (ch >= 0x20 && ch != 0x7F) {
          // AltGr reads as Ctrl+Alt but produces plain text.
          const bool alt_gr = ctrl() && alt();
          delegate_.on_key({KeyKind::Char, ch, 0, ctrl() && !alt_gr,
                            alt() && !alt_gr, shift()});
        }
        return 0;
      }
      case WM_KEYDOWN: {
        const bool repeat =
            (static_cast<ULONG_PTR>(lp) & (1u << 30)) != 0;
        delegate_.on_key({KeyKind::Down, 0, map_vk(wp), ctrl(), alt(),
                          shift(), ctrl(), repeat});
        return 0;
      }
      case WM_KEYUP:
        delegate_.on_key(
            {KeyKind::Up, 0, map_vk(wp), ctrl(), alt(), shift(), ctrl()});
        return 0;

      case WM_COMMAND:
        // Menu command (HIWORD==0): dispatch the item id. The handler may
        // replace the menu bar or close this window.
        if (HIWORD(wp) == 0) {
          const int id = static_cast<int>(LOWORD(wp));
          if (MenuHandler handler = menu_handler_) handler(id);
        }
        return 0;

      case WM_QUERYENDSESSION: {
        if (embed_) break;
        const HWND hwnd = hwnd_;
        const bool allow = delegate_.on_session_end_requested();
        if (!owns(hwnd)) return TRUE;
        if (allow) {
          ShutdownBlockReasonDestroy(hwnd);
          return TRUE;
        }
        const std::string reason = delegate_.session_end_block_reason();
        if (!owns(hwnd)) return TRUE;
        const std::wstring wide = block_reason_wide(reason);
        if (wide.empty()) {
          ShutdownBlockReasonDestroy(hwnd);
        } else {
          ShutdownBlockReasonCreate(hwnd, wide.c_str());
        }
        return FALSE;
      }

      case WM_ENDSESSION: {
        if (embed_) break;
        const HWND hwnd = hwnd_;
        ShutdownBlockReasonDestroy(hwnd);
        if (wp) delegate_.on_session_ending();
        return 0;
      }

      case WM_CLOSE: {
        const HWND hwnd = hwnd_;
        // The delegate may have deleted the window while answering.
        if (delegate_.on_close_requested() && owns(hwnd)) {
          if (drop_target_) drop_target_->window_closing();
          if (owns(hwnd)) DestroyWindow(hwnd);
        }
        return 0;
      }

      case WM_DESTROY:
        detach_drop_target();
        ShutdownBlockReasonDestroy(hwnd_);
        win32_window_closed(this);
        a11y_window_destroyed(hwnd_);
        hwnd_ = nullptr;
        release_owner();
        // Embed views are host-owned and never affect app quit.
        if (!embed_ && --g_window_count <= 0 && !g_quit_posted) {
          g_quit_posted = true;
          PostQuitMessage(0);
        }
        return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
  }

  platform::ClickThresholds click_thresholds() const {
    const UINT dpi = hwnd_ ? GetDpiForWindow(hwnd_) : 0;
    const UINT metric_dpi = dpi ? dpi : 96;
    // Metrics are physical pixels at the window DPI, matching the raw
    // client coordinates in LPARAM. The rectangle is centered on the first
    // click, so its width and height become half extents on each axis.
    const int width = GetSystemMetricsForDpi(SM_CXDOUBLECLK, metric_dpi);
    const int height = GetSystemMetricsForDpi(SM_CYDOUBLECLK, metric_dpi);
    return platform::thresholds_from_rectangle(
        static_cast<uint32_t>(GetDoubleClickTime()),
        static_cast<float>(width), static_cast<float>(height));
  }

  void mouse_event(MouseKind kind, LPARAM lp, MouseButton button) {
    const int x = GET_X_LPARAM(lp);
    const int y = GET_Y_LPARAM(lp);
    int click_count = 0;
    if (kind == MouseKind::Down) {
      click_count = g_click_counter.press(
          static_cast<uint32_t>(GetMessageTime()),
          {static_cast<float>(x), static_cast<float>(y)}, button,
          reinterpret_cast<uintptr_t>(hwnd_), click_thresholds());
    }
    delegate_.on_mouse({kind,
                        {x / scale_, y / scale_},
                        button, 0, click_count});
  }

  void setup_drop() {
    if (!hwnd_ || embed_) return;
    drop_state_ = std::make_shared<Win32DropState>();
    drop_state_->hwnd = hwnd_;
    drop_state_->delegate = &delegate_;
    drop_state_->scale = scale_;
    drop_state_->open = true;
    if (!ensure_ole_apartment()) return;
    auto* target = new Win32DropTarget(drop_state_);
    if (SUCCEEDED(RegisterDragDrop(hwnd_, target))) {
      drop_target_ = target;
      g_drop_targets[hwnd_] = target;
    } else {
      target->Release();
    }
  }

  void detach_drop_target() {
    if (drop_state_) {
      drop_state_->open = false;
      drop_state_->drag_seen = false;
      drop_state_->drag_active = false;
      drop_state_->delegate = nullptr;
      drop_state_->hwnd = nullptr;
    }
    if (!drop_target_) return;
    if (hwnd_) RevokeDragDrop(hwnd_);
    g_drop_targets.erase(hwnd_);
    drop_target_->detach();
    drop_target_->Release();
    drop_target_ = nullptr;
  }

  void release_owner() {
    if (!owner_hwnd_) return;
    if (modal_) EnableWindow(owner_hwnd_, TRUE);
    if (IsWindow(owner_hwnd_)) SetForegroundWindow(owner_hwnd_);
    owner_hwnd_ = nullptr;
    modal_ = false;
  }

  void apply_icon(const WindowDesc& desc) {
    if (!hwnd_ || desc.icon_png.empty()) return;
    auto image = Image::decode(desc.icon_png.data(), desc.icon_png.size());
    if (!image || image->empty()) return;
    const int width = static_cast<int>(image->size().w);
    const int height = static_cast<int>(image->size().h);
    if (width <= 0 || height <= 0 || width > 256 || height > 256) return;
    const std::vector<uint8_t> rgba = image->rgba();
    if (rgba.size() != static_cast<size_t>(width) * height * 4) return;

    // ICONINFO colour bitmaps use premultiplied BGRA in a 32-bit DIB.
    std::vector<uint8_t> bgra(rgba.size());
    for (size_t i = 0; i < rgba.size(); i += 4) {
      const uint32_t r = rgba[i + 0];
      const uint32_t g = rgba[i + 1];
      const uint32_t b = rgba[i + 2];
      const uint32_t a = rgba[i + 3];
      bgra[i + 0] = static_cast<uint8_t>((b * a + 127) / 255);
      bgra[i + 1] = static_cast<uint8_t>((g * a + 127) / 255);
      bgra[i + 2] = static_cast<uint8_t>((r * a + 127) / 255);
      bgra[i + 3] = static_cast<uint8_t>(a);
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height;  // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* pixels = nullptr;
    HBITMAP color =
        CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!color || !pixels) {
      if (color) DeleteObject(color);
      return;
    }
    std::memcpy(pixels, bgra.data(), bgra.size());
    const size_t mask_stride = ((static_cast<size_t>(width) + 15) / 16) * 2;
    std::vector<uint8_t> mask(mask_stride * static_cast<size_t>(height), 0);
    HBITMAP mask_bitmap = CreateBitmap(width, height, 1, 1, mask.data());

    ICONINFO info{};
    info.fIcon = TRUE;
    info.hbmColor = color;
    info.hbmMask = mask_bitmap;
    HICON icon = CreateIconIndirect(&info);
    DeleteObject(color);
    if (mask_bitmap) DeleteObject(mask_bitmap);
    if (!icon) return;

    icon_ = icon;
    SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon_));
    SendMessageW(hwnd_, WM_SETICON, ICON_SMALL,
                 reinterpret_cast<LPARAM>(icon_));
  }

  static bool ctrl() { return GetKeyState(VK_CONTROL) & 0x8000; }
  static bool alt() { return GetKeyState(VK_MENU) & 0x8000; }
  static bool shift() { return GetKeyState(VK_SHIFT) & 0x8000; }

  HWND hwnd_ = nullptr;
  WindowDelegate& delegate_;
#if KUMIKOKIT_WIN32_NATIVE_CANVAS
  const std::shared_ptr<D2DCanvas> canvas_ = std::make_shared<D2DCanvas>();
#else
  const std::shared_ptr<Blend2DCanvas> canvas_ =
      std::make_shared<Blend2DCanvas>();
  std::vector<uint8_t> present_scratch_;
#endif
  std::shared_ptr<Win32DropState> drop_state_;
  Win32DropTarget* drop_target_ = nullptr;
  float scale_ = 1.0f;
  bool embed_ = false;
  bool tracking_leave_ = false;
  char32_t pending_high_surrogate_ = 0;
  HMENU menu_bar_ = nullptr;
  HICON icon_ = nullptr;
  HWND owner_hwnd_ = nullptr;
  bool modal_ = false;
  std::string title_;
  MenuHandler menu_handler_;
};

// Windows in most-recently-activated order. The global ui_scale follows
// the back; closing it falls back to the next live window or main display.
std::vector<Win32Window*> g_active_win32_windows;

void win32_window_activated(Win32Window* window) {
  if (!window) return;
  auto it = std::find(g_active_win32_windows.begin(),
                      g_active_win32_windows.end(), window);
  if (it != g_active_win32_windows.end()) g_active_win32_windows.erase(it);
  g_active_win32_windows.push_back(window);
  const float scale = window->scale_factor();
  if (scale > 0.0f) set_ui_scale(scale);
}

void win32_window_created(Win32Window* window) {
  win32_window_activated(window);
}

void win32_window_closed(Win32Window* window) {
  auto it = std::find(g_active_win32_windows.begin(),
                      g_active_win32_windows.end(), window);
  if (it == g_active_win32_windows.end()) return;
  g_active_win32_windows.erase(it);
  if (!g_active_win32_windows.empty()) {
    const float scale = g_active_win32_windows.back()->scale_factor();
    if (scale > 0.0f) {
      set_ui_scale(scale);
      return;
    }
  }
  set_ui_scale(platform::main_display_scale());
}

void win32_window_scale_changed(Win32Window* window) {
  if (g_active_win32_windows.empty() ||
      g_active_win32_windows.back() != window)
    return;
  const float scale = window->scale_factor();
  if (scale > 0.0f) set_ui_scale(scale);
}

class Win32EmbedView final : public platform::win32::EmbedView {
 public:
  Win32EmbedView(HWND parent, WindowDelegate& delegate) {
    window_ = std::make_unique<Win32Window>(WindowDesc{"", 0, 0}, delegate,
                                          parent);
  }

  bool is_valid() const { return window_->is_valid(); }

  void set_bounds(int x, int y, int w, int h) override {
    SetWindowPos(window_->hwnd(), nullptr, x, y, w, h,
                 SWP_NOZORDER | SWP_NOACTIVATE);
  }
  void invalidate() override { window_->invalidate(); }
  Size client_size() const override { return window_->client_size(); }
  float scale_factor() const override { return window_->scale_factor(); }
  void* native_handle() const override { return window_->hwnd(); }

 private:
  std::unique_ptr<Win32Window> window_;
};

}  // namespace

namespace win32_drop {

IDropTarget* target_for_test(HWND hwnd) {
  const auto it = g_drop_targets.find(hwnd);
  if (it == g_drop_targets.end() || !it->second) return nullptr;
  it->second->AddRef();
  return it->second;
}

}  // namespace win32_drop

std::unique_ptr<Window> Window::create(const WindowDesc& desc,
                                       WindowDelegate& delegate) {
  auto w = std::make_unique<Win32Window>(desc, delegate);
  if (!w->is_valid()) return nullptr;
  return w;
}

std::unique_ptr<platform::win32::EmbedView> platform::win32::create_embed_view(
    void* parent_hwnd, WindowDelegate& delegate) {
  auto view = std::make_unique<Win32EmbedView>(
      static_cast<HWND>(parent_hwnd), delegate);
  if (!view->is_valid()) return nullptr;
  return view;
}

int run() {
  ensure_dpi_awareness();
  install_win32_loop_hooks();
  detail::loop_core().run_pending();  // flush work queued before run()

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  detail::install_loop_hooks({});
  return static_cast<int>(msg.wParam);
}

void quit() {
  g_quit_posted = true;
  PostQuitMessage(0);
}

EmbedSurface embed_init() {
  // Shared thread queue: Kumiko windows and the loop HWND live on the
  // host's UI thread, whose GetMessage/DispatchMessage reaches them all —
  // nothing to poll and nothing to clamp, so the surface is empty.
  install_win32_loop_hooks();
  return {};
}

float platform::main_display_scale() {
  ensure_dpi_awareness();
  const UINT dpi = GetDpiForSystem();
  return dpi > 0 ? static_cast<float>(dpi) / 96.0f : 1.0f;
}

std::string platform::default_ui_font_path() {
  return ui_font_path(platform::FontRole::kRegular);
}

std::string platform::ui_font_path(platform::FontRole role) {
  char windir[MAX_PATH];
  GetWindowsDirectoryA(windir, MAX_PATH);
  const char* file = "segoeui.ttf";
  switch (role) {
    case platform::FontRole::kRegular: file = "segoeui.ttf"; break;
    case platform::FontRole::kBold: file = "segoeuib.ttf"; break;
    case platform::FontRole::kMonospace: file = "consola.ttf"; break;
    case platform::FontRole::kItalic: file = "segoeuii.ttf"; break;
    case platform::FontRole::kBoldItalic: file = "segoeuiz.ttf"; break;
    case platform::FontRole::kMonospaceBold: file = "consolab.ttf"; break;
    case platform::FontRole::kMonospaceItalic: file = "consolai.ttf"; break;
    case platform::FontRole::kMonospaceBoldItalic:
      file = "consolaz.ttf";
      break;
  }
  return std::string(windir) + "\\Fonts\\" + file;
}

}  // namespace kumiko
