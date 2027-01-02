#pragma once

// Win32 drag-and-drop helpers. Paths are UTF-8, converted from UTF-16 the
// same way the file dialog converts chosen paths.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <ole2.h>

#include <string>
#include <vector>

namespace kumiko::win32_drop {

// Local paths from a CF_HDROP HGLOBAL, in order. Empty on a missing, bad or
// oversized block.
std::vector<std::string> files_from_hdrop(HGLOBAL block);

// UTF-8 text from a CF_UNICODETEXT HGLOBAL, ending at the first NUL or the
// end of the block. False on a missing, oversized or failed conversion.
bool text_from_hglobal(HGLOBAL block, std::string& out);

// Test-only: returns an AddRef'd IDropTarget registered for hwnd, or null.
IDropTarget* target_for_test(HWND hwnd);

}  // namespace kumiko::win32_drop
