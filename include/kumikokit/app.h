#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace kumiko {

class Widget;

// Runs the platform event loop until quit() is called (or the last window
// closes on platforms where that implies quit). Returns the exit code.
int run();

// Ends the event loop without asking the windows to close, so close request
// handlers are not called and cannot refuse.
void quit();

namespace app {

// Live widgets in creation order (M8.8 window list — e.g. for a Window
// menu or app-level iteration). Registered on Widget construction,
// removed on destruction.
std::vector<Widget*> widgets();

}  // namespace app

using TimerId = uint64_t;

// Schedules `cb` on the UI thread after `delay`; when repeat is true it
// keeps firing every `delay` until cancelled. UI-thread only. Safe to call
// before run() — the platform timer is armed when the loop comes up.
TimerId set_timer(std::chrono::milliseconds delay, std::function<void()> cb,
                  bool repeat = false);
void cancel_timer(TimerId id);

// Marshals `fn` onto the UI thread; safe to call from any thread, including
// before run() (queued work flushes when the loop starts). This is how
// background threads (network, workers) deliver events to the UI.
void post_to_ui(std::function<void()> fn);

namespace platform {

// Path to the platform's default UI font file (e.g. Segoe UI on Windows).
std::string default_ui_font_path();

enum class FontRole {
  kRegular,
  kBold,
  kMonospace,
  kItalic,
  kBoldItalic,
  kMonospaceBold,
  kMonospaceItalic,
  kMonospaceBoldItalic,
};

// Path to the platform UI font file for a role (e.g. segoeui/segoeuib/
// segoeuii/segoeuiz and the Consolas family on Windows).
std::string ui_font_path(FontRole role);

}  // namespace platform

namespace detail {

// Test hook: runs queued posts and timers due by `now` on the calling
// thread, without a platform loop. Returns actions run.
size_t pump_loop_for_test(std::chrono::steady_clock::time_point now);

}  // namespace detail

}  // namespace kumiko
