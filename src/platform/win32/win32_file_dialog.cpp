// Native open-file dialog on Win32 (GetOpenFileNameW).

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <commdlg.h>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "kumikokit/app.h"
#include "kumikokit/file_dialog.h"

namespace kumiko {
namespace {

std::mutex g_fd_mutex;
bool g_fd_open = false;

std::wstring wide_of(const std::string& utf8) {
  if (utf8.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(),
                                    static_cast<int>(utf8.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(),
                      static_cast<int>(utf8.size()), out.data(), n);
  return out;
}

std::string utf8_of(const wchar_t* wide) {
  if (!wide || !*wide) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr,
                                    nullptr);
  if (n <= 1) return {};
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), n, nullptr, nullptr);
  out.resize(static_cast<size_t>(n - 1));
  return out;
}

void deliver_async(std::function<void(FileDialogResult)> cb,
                   FileDialogResult result) {
  kumiko::post_to_ui([cb = std::move(cb), result = std::move(result)]() mutable {
    if (cb) cb(result);
  });
}

}  // namespace

void show_open_file_dialog(const OpenFileDialogOptions& options,
                           std::function<void(FileDialogResult)> callback) {
  {
    std::lock_guard<std::mutex> lock(g_fd_mutex);
    if (g_fd_open) {
      deliver_async(std::move(callback),
                    {{}, "A file dialog is already open"});
      return;
    }
    g_fd_open = true;
  }

  // Copy caller strings before invoking modal dialog or posting callbacks.
  const std::wstring title_w = wide_of(options.title.empty() ? "Open File"
                                                             : options.title);
  const std::wstring dir_w = wide_of(options.initial_directory);
  const std::wstring init_w = wide_of(options.initial_file);
  std::vector<wchar_t> filter;
  auto append_piece = [&filter](const std::wstring& s) {
    filter.insert(filter.end(), s.begin(), s.end());
    filter.push_back(L'\0');
  };
  for (const auto& f : options.filters) {
    std::wstring patterns;
    for (size_t i = 0; i < f.patterns.size(); ++i) {
      // Win32 lpstrFilter separates wildcard patterns with semicolons.
      if (i > 0) patterns += L';';
      patterns += wide_of(f.patterns[i]);
    }
    if (patterns.empty()) patterns = L"*";
    const std::wstring label =
        f.label.empty() ? patterns : wide_of(f.label);
    append_piece(label);
    append_piece(patterns);
  }
  append_piece(L"All files");
  append_piece(L"*");
  filter.push_back(L'\0');

  std::vector<wchar_t> file_buf(32768, L'\0');
  const size_t copy_n =
      init_w.size() < file_buf.size() - 1 ? init_w.size() : file_buf.size() - 1;
  for (size_t i = 0; i < copy_n; ++i) file_buf[i] = init_w[i];

  OPENFILENAMEW ofn{};
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = GetActiveWindow();
  ofn.lpstrFilter = filter.data();
  ofn.lpstrFile = file_buf.data();
  ofn.nMaxFile = static_cast<DWORD>(file_buf.size());
  ofn.lpstrTitle = title_w.c_str();
  ofn.lpstrInitialDir = dir_w.empty() ? nullptr : dir_w.c_str();
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR |
              OFN_HIDEREADONLY | OFN_EXPLORER;

  const BOOL accepted = GetOpenFileNameW(&ofn);
  FileDialogResult result;
  if (accepted) {
    result.path = utf8_of(file_buf.data());
  } else {
    const DWORD err = CommDlgExtendedError();
    if (err != 0) {
      result.error = "Windows file dialog failed (error " +
                     std::to_string(static_cast<unsigned long>(err)) + ")";
    }
  }

  {
    std::lock_guard<std::mutex> lock(g_fd_mutex);
    g_fd_open = false;
  }
  deliver_async(std::move(callback), std::move(result));
}

}  // namespace kumiko
