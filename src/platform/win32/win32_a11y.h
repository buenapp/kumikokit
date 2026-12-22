#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace kumiko {

class WindowDelegate;

// Handles WM_GETOBJECT for the UIA bridge (win32_a11y.cpp). Returns 0
// when the request isn't for the UIA root, or when the UI thread is in COM's
// multithreaded apartment, which is unsupported. The caller should then fall
// through to DefWindowProc.
LRESULT a11y_wm_getobject(HWND hwnd, WindowDelegate& delegate, WPARAM wp,
                          LPARAM lp);

// Disconnects providers that clients still hold for `hwnd`: they outlive
// the window and its delegate. Call while handling WM_DESTROY.
void a11y_window_destroyed(HWND hwnd);

}  // namespace kumiko
