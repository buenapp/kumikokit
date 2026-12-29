#pragma once

#include <functional>
#include <string>

namespace kumiko {

// Opens an http, https or mailto link in the user's default browser or mail
// client without invoking a shell.
//
// The link is checked and normalized once here before any platform code runs:
// the scheme is matched case-insensitively (http, https, mailto) and kept as
// written. http and https require "://" and a non-empty host without spaces;
// a bracketed host must be a valid IPv6 address. Empty links, other schemes,
// invalid UTF-8, and any control character (U+0000-U+001F and U+007F-U+009F,
// including NUL, newline and tab) are refused without trimming or repair.
//
// Accepted text is converted to a plain ASCII link. Characters outside the
// ASCII URI characters (letters, digits, "-._~:/?@!$&()*+,;=") are
// percent-encoded with uppercase hex, with these rules: "[" and "]" are kept
// only around a valid IPv6 host in an http or https link; the first "#" stays
// and later ones become "%23"; a "%" followed by two hex digits is a valid
// escape and stays as written, while any other "%" becomes "%25". Spaces
// become "%20", double and single quotes become "%22" and "%27", and
// non-Latin UTF-8 bytes are encoded byte by byte.
//
// `callback` is optional and receives an empty string on success or a
// non-empty error text on failure. It is delivered asynchronously on the UI
// thread via post_to_ui, never before open_url returns, and exactly once when
// non-null if the UI loop still runs. With the same rules as
// show_open_file_dialog, a callback still queued at loop exit is not
// guaranteed to run, and app shutdown suppresses callbacks not yet delivered.
// Calls from a callback are allowed.
//
// Platform behavior:
// - Unix (X11 and Wayland): finds xdg-open on PATH before forking and execs it
//   with the link as its single argument, stdin as /dev/null, and all other
//   descriptors closed. xdg-open is reaped on a detached helper thread that
//   blocks in waitpid; the UI thread never waits. Success is reported after
//   xdg-open has run for 3 seconds via a one-shot timer, or when it exits with
//   status 0 before then, or when waitpid returns ECHILD because the app
//   ignores SIGCHLD. A failing exit before the deadline is an error; after the
//   deadline the exit status is ignored. If xdg-open stays alive as long as
//   the browser does, app exit does not wait for it and does not kill it.
// - Windows: ShellExecuteExW on an apartment-threaded worker thread with the
//   link as lpFile and no parameters.
// - macOS: NSWorkspace openURL:configuration:completionHandler:; the
//   completion runs on another thread and is posted back to the UI thread.
// - Haiku: be_roster->Launch with the scheme's application/x-vnd.Be.URL.* type
//   and the link as one argument on a worker thread.
void open_url(std::string url,
              std::function<void(std::string error)> callback = {});

}  // namespace kumiko
