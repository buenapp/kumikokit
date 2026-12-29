// Native open and save file dialogs on Win32 (GetOpenFileNameW and
// GetSaveFileNameW).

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
#include "../file_dialog_common.h"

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

void show_dialog(bool save, const std::string& title,
                 const std::string& initial_directory,
                 const std::string& initial_file,
                 const std::vector<FileDialogFilter>& filters,
                 const std::string& default_extension,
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
  const std::wstring title_w =
      wide_of(title.empty() ? (save ? "Save File" : "Open File") : title);
  const std::wstring dir_w = wide_of(initial_directory);
  const std::wstring init_w =
      wide_of(save ? file_dialog_detail::clean_suggested_file_name(initial_file,
                                                                   true)
                   : initial_file);
  std::vector<wchar_t> filter;
  auto append_piece = [&filter](const std::wstring& s) {
    filter.insert(filter.end(), s.begin(), s.end());
    filter.push_back(L'\0');
  };
  for (const auto& f : filters) {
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
  ofn.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY |
              OFN_EXPLORER;
  if (save)
    ofn.Flags |= OFN_OVERWRITEPROMPT;
  else
    ofn.Flags |= OFN_FILEMUSTEXIST;

  const BOOL accepted =
      save ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn);
  FileDialogResult result;
  if (accepted) {
    const std::string chosen = utf8_of(file_buf.data());
    if (!chosen.empty() &&
        file_dialog_detail::windows_path_is_absolute(chosen)) {
      if (save) {
        const std::string final_path =
            file_dialog_detail::apply_default_extension(chosen,
                                                        default_extension,
                                                        true);
        const std::wstring final_w = wide_of(final_path);
        const bool exists =
            !final_w.empty() &&
            GetFileAttributesW(final_w.c_str()) != INVALID_FILE_ATTRIBUTES;
        result.path = final_path;
        result.overwrite_unprompted = file_dialog_detail::overwrite_unprompted(
            chosen, final_path, true, exists);
      } else {
        result.path = chosen;
      }
    }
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

}  // namespace

void show_open_file_dialog(const OpenFileDialogOptions& options,
                           std::function<void(FileDialogResult)> callback) {
  show_dialog(false, options.title, options.initial_directory,
              options.initial_file, options.filters, std::string(),
              std::move(callback));
}

void show_save_file_dialog(const SaveFileDialogOptions& options,
                           std::function<void(FileDialogResult)> callback) {
  show_dialog(true, options.title, options.initial_directory,
              options.initial_file, options.filters,
              options.default_extension, std::move(callback));
}

}  // namespace kumiko
