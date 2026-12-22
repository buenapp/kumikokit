#include "kumikokit/notify.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>

namespace kumiko {

// Shell_NotifyIcon balloon on a private message-only window: the only
// notification path that needs no app-id registration, no WinRT, and
// no manifest. Win11 still renders NIF_INFO balloons as toasts. The
// hidden window + icon live for the process lifetime (notifications
// must outlive whatever widget triggered them).
namespace {

struct NotifyHost {
  HWND hwnd = nullptr;
  bool icon_added = false;
};

NotifyHost& host() {
  static NotifyHost h;
  if (!h.hwnd) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = L"KumikoNotifyHost";
    RegisterClassW(&wc);
    h.hwnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0,
                             HWND_MESSAGE, nullptr, nullptr, nullptr);
  }
  return h;
}

void to_wide(const std::string& utf8, wchar_t* out, int out_len) {
  if (MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, out, out_len) == 0)
    out[0] = 0;
  out[out_len - 1] = 0;
}

}  // namespace

void notify(const std::string& title, const std::string& body) {
  NotifyHost& h = host();
  if (!h.hwnd) return;

  NOTIFYICONDATAW nid{};
  nid.cbSize = sizeof(nid);
  nid.hWnd = h.hwnd;
  nid.uID = 1;
  nid.hIcon = LoadIconW(nullptr, IDI_INFORMATION);
  nid.uFlags = NIF_ICON | NIF_TIP;
  if (!h.icon_added) {
    if (!Shell_NotifyIconW(NIM_ADD, &nid)) return;
    h.icon_added = true;
  }

  NOTIFYICONDATAW info{};
  info.cbSize = sizeof(info);
  info.hWnd = h.hwnd;
  info.uID = 1;
  info.uFlags = NIF_INFO;
  info.dwInfoFlags = NIIF_INFO;
  to_wide(title, info.szInfoTitle, ARRAYSIZE(info.szInfoTitle));
  to_wide(body, info.szInfo, ARRAYSIZE(info.szInfo));
  Shell_NotifyIconW(NIM_MODIFY, &info);
}

}  // namespace kumiko
