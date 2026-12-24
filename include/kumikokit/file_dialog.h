#pragma once

#include <functional>
#include <string>
#include <vector>

namespace kumiko {

struct FileDialogFilter {
  std::string label;                  // e.g. "Private keys"
  std::vector<std::string> patterns;  // e.g. {"*.pem", "*.key"}; empty = all
};

struct OpenFileDialogOptions {
  std::string title = "Open File";
  std::string initial_directory;  // UTF-8 directory path, optional
  std::string initial_file;       // UTF-8 file name hint, optional (best-effort)
  // Filters are advisory. Win32/macOS/Unix always allow picking any file
  // (an "All files" option or all-files type) so extensionless files such
  // as SSH keys can still be chosen; Haiku ignores filter lists.
  std::vector<FileDialogFilter> filters;
};

struct FileDialogResult {
  std::string path;   // UTF-8 selected file path; empty on cancel or error
  std::string error;  // Non-empty on failure (missing helper, spawn error,
                      // unexpected helper exit code/signal, bad output);
                      // empty for a clean selection or user cancel
};

// Presents the platform's native file-open dialog. Result `callback` is
// delivered asynchronously on the UI thread via post_to_ui (never before this
// function returns), at most once when non-null, when the UI loop runs posted
// callbacks. If the loop exits before a queued callback runs, that callback
// is not guaranteed to be delivered (tasks left in the queue only run if a
// loop or test pump later executes them). Presentation uses the native modal
// flow on Win32 (GetOpenFileNameW's own modal message loop) and non-blocking
// sheets/panels/processes on macOS, Haiku and Unix. Only one file dialog may
// be open per process at a time; a concurrent call reports an `error` result.
// Cancel reports empty `path` and empty `error` (Unix helper exit status 1,
// Win32 user cancel, macOS/Haiku cancel; on app quit without selection a
// callback is not delivered). On Unix, zenity/kdialog is spawned and reaped
// on a worker thread: hosts must keep normal SIGCHLD handling (not SIG_IGN
// or SA_NOCLDWAIT) and must not reap the helper child from their own signal
// handler, otherwise wait ownership can be lost and `error` results occur.
// Call on the UI thread with a running Kumiko loop (or pump post_to_ui
// callbacks for headless tests). Callers owning view/dialog state should
// guard callbacks with their own lifetime token.
void show_open_file_dialog(const OpenFileDialogOptions& options,
                           std::function<void(FileDialogResult)> callback);

}  // namespace kumiko
