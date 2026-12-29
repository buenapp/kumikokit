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

struct SaveFileDialogOptions {
  std::string title = "Save File";
  std::string initial_directory;  // UTF-8 directory path, optional
  // UTF-8 suggested file name, optional (best-effort). Folder components are
  // dropped on every platform (slash always separates folders; backslash is
  // also a separator only on Windows). Control characters, newlines and '|'
  // become '_' on every platform; characters Windows forbids become '_' only
  // on Windows. Use initial_directory for the start folder. Unix helpers also
  // keep the suggestion from turning into an option.
  std::string initial_file;
  // Filters are advisory; Haiku ignores them. The macOS save panel leaves
  // content types unrestricted so NSSavePanel cannot add an extension of its
  // own, keeping the default-extension rule below identical on every
  // platform.
  std::vector<FileDialogFilter> filters;
  // Optional (empty means none), with or without a leading dot. The Kit adds
  // it after the dialog closes only when the chosen file name has no
  // extension: no dot in its last path component (slash, and backslash on
  // Windows), so .profile and archive.tar.gz stay as typed. Native dialogs
  // are not asked to append an extension, so the rule is the same everywhere.
  std::string default_extension;
};

struct FileDialogResult {
  std::string path;   // UTF-8 selected file path; empty on cancel or error
  std::string error;  // Non-empty on failure (missing helper, spawn error,
                      // unexpected helper exit code/signal, bad output);
                      // empty for a clean selection or user cancel
  // True only when path names an existing file and the user was not asked
  // before choosing it: the Kit added default_extension after the dialog
  // closed (the user confirmed a different name), or a helper does not ask
  // before replacing a file. False on cancel, errors, open-dialog results,
  // paths that do not exist, and when the dialog already asked. Existing
  // aggregate initializers such as {{}, "text"} keep it false.
  bool overwrite_unprompted = false;
};

// Presents the platform's native file-open dialog. Result `callback` is
// delivered asynchronously on the UI thread via post_to_ui (never before this
// function returns), at most once when non-null, when the UI loop runs posted
// callbacks. If the loop exits before a queued callback runs, that callback
// is not guaranteed to be delivered (tasks left in the queue only run if a
// loop or test pump later executes them). Presentation uses the native modal
// flow on Win32 (GetOpenFileNameW's own modal message loop) and non-blocking
// sheets/panels/processes on macOS, Haiku and Unix. Only one file dialog of
// either kind (open or save) may be open per process at a time; a concurrent
// call reports an `error` result. Cancel reports empty `path`, empty `error`
// and `overwrite_unprompted == false` (Unix helper exit status 1, Win32 user
// cancel, macOS/Haiku cancel; on app quit without selection a callback is not
// delivered). On Unix, zenity/kdialog is spawned and reaped on a worker
// thread: hosts must keep normal SIGCHLD handling (not SIG_IGN or
// SA_NOCLDWAIT) and must not reap the helper child from their own signal
// handler, otherwise wait ownership can be lost and `error` results occur.
// Call on the UI thread with a running Kumiko loop (or pump post_to_ui
// callbacks for headless tests). Callers owning view/dialog state should
// guard callbacks with their own lifetime token.
void show_open_file_dialog(const OpenFileDialogOptions& options,
                           std::function<void(FileDialogResult)> callback);

// Presents the platform's native save dialog with the same callback, cancel,
// error and single-dialog rules as show_open_file_dialog. The Kit does not
// create, write or truncate the file; the returned path may not exist yet.
// A default extension is appended by the Kit after the dialog closes; when
// that lands on an existing file, `overwrite_unprompted` is true so the app
// can ask before writing. Native dialogs ask where they can: Win32 cleans the
// suggested name, uses GetSaveFileNameW with OFN_OVERWRITEPROMPT,
// OFN_PATHMUSTEXIST and OFN_NOCHANGEDIR, and ignores a returned path that is
// not absolute (a real dialog error still reports its code); macOS uses an
// NSSavePanel sheet/panel with extensionHidden disabled and leaves content
// types unrestricted (save filters are not applied) so only the Kit adds an
// extension; Haiku uses B_SAVE_PANEL and receives B_SAVE_REQUESTED with
// `directory` and `name` (the panel itself confirms replacing a file; filters
// are ignored); Unix zenity uses --file-selection --save --confirm-overwrite
// (version 3 prompts with that option, version 4 always prompts and may warn
// on stderr about the option), while kdialog uses --getsavefilename with an
// absolute start path and Qt confirms overwrite in save mode.
void show_save_file_dialog(const SaveFileDialogOptions& options,
                           std::function<void(FileDialogResult)> callback);

}  // namespace kumiko
