#pragma once

// Internal seam between the Wayland backend core (wayland_backend.cpp)
// and the clipboard (wayland_clipboard.cpp): the core owns the connection
// and input serials; the clipboard owns wl_data_device objects.

#include <cstdint>

struct wl_data_device_manager;
struct wl_seat;

namespace kumiko::wayland {

// Called by the backend once the seat and wl_data_device_manager are
// bound; the clipboard keeps the objects and installs its listeners.
void clipboard_init(wl_data_device_manager* mgr, wl_seat* seat);

// Latest serial from an input event that can legitimately own a
// set_selection request (pointer button, keyboard key/enter).
uint32_t input_serial();

// Sends queued requests to the compositor.
void flush();

}  // namespace kumiko::wayland
