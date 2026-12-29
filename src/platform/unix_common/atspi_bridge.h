#pragma once

#include <cstdint>
#include <string>

#include "kumikokit/a11y.h"

namespace kumiko {
class WindowDelegate;
}

namespace kumiko::platform::atspi {

#ifdef KUMIKOKIT_HAVE_ATSPI
// Returns true until the accessibility bus connection has failed. Backends
// use this to avoid building snapshots on every paint when no a11y bus is
// available. The first publish starts the background D-Bus thread.
bool enabled();
void publish_window(uintptr_t key, WindowDelegate* delegate, std::string title,
                    int origin_x, int origin_y, float scale, a11y::Node tree);
void set_window_title(uintptr_t key, std::string title);
void remove_window(uintptr_t key);
// Window focus callbacks, called from the UI thread. The key is the same
// window key passed to publish_window; 0 is never a window.
void set_active_window(uintptr_t key);
void clear_active_window(uintptr_t key);
#else
inline bool enabled() { return false; }
inline void publish_window(uintptr_t, WindowDelegate*, std::string, int, int,
                           float, a11y::Node) {}
inline void set_window_title(uintptr_t, std::string) {}
inline void remove_window(uintptr_t) {}
inline void set_active_window(uintptr_t) {}
inline void clear_active_window(uintptr_t) {}
#endif

}  // namespace kumiko::platform::atspi
