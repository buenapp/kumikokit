#pragma once

// A minimal in-process Wayland compositor with a keyboard and an input
// method. It never shows or configures a window; it only sends the input
// that a test asks for to the newest one. No display is needed.
namespace wayland_test_server {

enum class Input : char {
  kKey,          // presses a key that types "ab"
  kCommit,       // the input method confirms "ab"
  kPreedit,      // the input method shows unconfirmed "ab"
  kEndPreedit,   // the input method leaves
  kCommitAndPreedit,  // confirms "ab" and shows "cd" in one step
  kCloseButton,  // asks the window to close
};

// Starts the server thread and points this process's Wayland client at it.
// Call it before the first window is created.
bool start();

// How many windows have been shown so far. Input sent once this has risen
// reaches the new window.
int windows_shown();

void send(Input input);

}  // namespace wayland_test_server
