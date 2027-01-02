#pragma once

// Internal seam between the Wayland backend core (wayland_backend.cpp)
// and the clipboard/drop implementation (wayland_clipboard.cpp): the core
// owns the connection, surfaces and windows; the clipboard owns the shared
// wl_data_device, selection offers and drag offers.

#include <cstdint>
#include <functional>
#include <vector>

#include "../unix_common/unix_loop.h"
#include "kumikokit/drop.h"

struct wl_data_device_manager;
struct wl_seat;
struct wl_surface;

namespace kumiko::wayland {

// Called by the backend once the seat and wl_data_device_manager are
// bound; the clipboard keeps the objects and installs its listeners.
void clipboard_init(wl_data_device_manager* mgr, wl_seat* seat);

// Latest serial from an input event that can legitimately own a
// set_selection request (pointer button, keyboard key/enter).
uint32_t input_serial();

// Sends queued requests to the compositor.
void flush();

// Target-side drag helpers used by wayland_clipboard.cpp. Surface
// coordinates are surface-local logical pixels; the backend converts them
// to window content coordinates (excluding client-side decorations).
DropKind drag_update(wl_surface* surface, double x, double y, bool files,
                     bool text);
void drag_leave(wl_surface* surface);
uint64_t drag_release(wl_surface* surface, double x, double y,
                      DropKind accepted_kind, DropKind* released_kind);
bool drag_deliver(uint64_t token, const DropEvent& event);
void drag_fail(uint64_t token);
void drag_discard(uint64_t token);

// Read-pipe descriptors watched by the backend event loop.
void drop_collect_fds(std::vector<unix::UnixLoopFdWatch>& out);
void drop_fd_ready(int fd, bool readable);
void drop_set_forget_fd(std::function<void(int)> forget);

// Called by the backend before a surface is destroyed. Cleans any active
// drag or pending drop read targeting that surface without running target
// callbacks for a window that is going away.
void drop_surface_destroyed(wl_surface* surface);

// Implemented by wayland_clipboard.cpp; called by drop_surface_destroyed.
void clipboard_surface_destroying(wl_surface* surface);

}  // namespace kumiko::wayland
