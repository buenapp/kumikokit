#pragma once

// A minimal in-process Wayland compositor with a keyboard and an input
// method. It never shows a window on screen; tests drive input and keyboard
// focus explicitly. No display is needed.

#include <string>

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
// Call it before the first window is created.
bool start();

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

}  // namespace wayland_test_server
