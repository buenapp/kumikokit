#pragma once

#include <string>

namespace kumiko {

// Best-effort OS notification for application alerts. Fire-and-forget
// and safe to call at any time, from the UI thread, with or without a
// running window — platforms that cannot deliver (headless, no
// notification helper/daemon) silently no-op.
//
// Backends: freedesktop notify-send (XCB/Wayland), osascript display
// notification (macOS, works unbundled), Shell_NotifyIcon balloon
// (win32), BNotification (Haiku).
void notify(const std::string& title, const std::string& body);

}  // namespace kumiko
