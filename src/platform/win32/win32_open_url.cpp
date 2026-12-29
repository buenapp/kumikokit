// Win32 link opening through ShellExecuteExW on an apartment-threaded worker
// thread, so COM initialization and any blocking shell work stay off the UI
// thread.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <objbase.h>
#include <shellapi.h>

#include <string>
#include <thread>
#include <utility>

#include "../../core/open_url_internal.h"

namespace kumiko::platform {
namespace {

std::wstring wide_of(const std::string& utf8) {
  if (utf8.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(),
                                    static_cast<int>(utf8.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                      out.data(), n);
  return out;
}

void open_url_thread(std::string url,
                     std::function<void(std::string)> callback) noexcept {
  std::string error;
  try {
    const std::wstring wide = wide_of(url);
    if (wide.empty()) {
      error = "Could not encode URL";
    } else if (FAILED(CoInitializeEx(
                   nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) {
      error = "Could not initialize COM for opening URL";
    } else {
      SHELLEXECUTEINFOW info{};
      info.cbSize = sizeof(info);
      info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
      info.lpFile = wide.c_str();
      info.lpParameters = nullptr;
      info.nShow = SW_SHOWNORMAL;
      if (!ShellExecuteExW(&info)) {
        const DWORD code = GetLastError();
        error = "Could not open URL (Windows error " +
                std::to_string(static_cast<unsigned long>(code)) + ")";
      }
      CoUninitialize();
    }
  } catch (...) {
    error.clear();
    try {
      error = "Could not open URL";
    } catch (...) {
    }
  }
  detail::complete_open_url(std::move(callback), std::move(error));
}

}  // namespace

void open_url_platform(const std::string& url,
                       std::function<void(std::string)> callback) {
  if (detail::open_url_shutting_down()) return;
  if (detail::dispatch_open_url_test_hook(url, &callback)) return;
  if (url.empty()) {
    detail::complete_open_url(std::move(callback), "URL is empty");
    return;
  }
  try {
    std::thread(open_url_thread, url, callback).detach();
  } catch (...) {
    detail::complete_open_url(std::move(callback),
                              "Could not start URL opener thread");
  }
}

}  // namespace kumiko::platform
