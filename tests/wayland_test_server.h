#pragma once

// A minimal in-process Wayland compositor with a keyboard and an input
// method. It never shows a window on screen; tests drive input and keyboard
// focus explicitly. No display is needed.

#include <cstdint>
#include <string>
#include <vector>

namespace wayland_test_server {

enum class Input : char {
  kKey,          // presses a key that types "ab"
  kCommit,       // the input method confirms "ab"
  kPreedit,      // the input method shows unconfirmed "ab"
  kEndPreedit,   // the input method leaves
  kCommitAndPreedit,  // confirms "ab" and shows "cd" in one step
  kCloseButton,  // asks the newest window to close
};

// Starts the server thread and points this process's Wayland client at it.
// Call it before the first window is created. The data device manager
// version may be lowered to exercise clients that respect older protocol
// versions.
bool start(int data_device_manager_version = 3);

// How many windows have been created and shown so far. Input sent once the
// shown count has risen reaches the new window.
int windows_created();
int windows_shown();
// Title set by the newest xdg_toplevel.set_title for creation index `index`,
// or empty when unset or the surface is gone.
std::string window_title(int index);

void send(Input input);

// Keyboard focus control by zero-based creation order. focus_window sends
// leave/enter only when focus changes; refocus_window always sends leave and
// then enter for the target so compositors that do so can be simulated.
void focus_window(int index);
void refocus_window(int index);
void blur();
void close_window(int index);

// Drag and drop source simulation. Each drag_enter creates a wl_data_offer
// with the given mime types and payloads, then enters the surface with the
// zero-based creation index. drag_motion/leave/drop act on the active drag.
enum class DragMode : uint8_t { kNormal, kSlow, kNever };

struct DragMime {
  std::string mime;
  std::string data;
};

struct DragOfferRecord {
  bool accepted_called = false;
  bool accepted_null = false;
  std::string accepted_mime;
  uint32_t accept_serial = 0;
  std::vector<std::string> accepted_history;
  bool set_actions_called = false;
  uint32_t dnd_actions = 0;
  uint32_t preferred_action = 0;
  std::vector<uint32_t> actions_history;
  std::vector<uint32_t> preferred_actions_history;
  uint32_t action_sent = 0;
  std::vector<uint32_t> action_history;
  bool receive_called = false;
  size_t receive_count = 0;
  std::string received_mime;
  bool finish_called = false;
  bool destroyed = false;
};

void drag_enter(int surface_index, double x, double y,
                std::vector<DragMime> offers,
                DragMode mode = DragMode::kNormal, uint32_t delay_ms = 0);
void drag_motion(double x, double y);
void drag_leave();
void drag_drop();
size_t drag_offer_count();
DragOfferRecord drag_offer(size_t index);

}  // namespace wayland_test_server
