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

// Marks the cached tree for `hwnd` stale so the next client request takes
// one fresh snapshot. Called when the window paints or changes size.
void a11y_window_stale(HWND hwnd);

// Window focus callbacks, called from the UI thread on WM_SETFOCUS and
// WM_KILLFOCUS. A focus gain raises one focus event for the focused control
// (or the window) after pending UI focus changes settle; no provider or
// snapshot is created when no client is listening.
void a11y_window_focus_gained(HWND hwnd, WindowDelegate& delegate);
void a11y_window_focus_lost(HWND hwnd);

// Disconnects providers that clients still hold for `hwnd`: they outlive
// the window and its delegate. Call while handling WM_DESTROY.
void a11y_window_destroyed(HWND hwnd);

}  // namespace kumiko
