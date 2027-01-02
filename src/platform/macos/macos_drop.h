#pragma once

// macOS drag-and-drop helpers: file URL lists and NSPasteboard text,
// callable without a window.

#import <Cocoa/Cocoa.h>

#include <string>
#include <vector>

namespace kumiko::macos_drop {

// File paths as file-system bytes from file URLs, in order. Non-file URLs and
// file URLs that do not resolve are left out; file reference URLs resolve to
// their path URL first.
std::vector<std::string> files_from_urls(NSArray<NSURL*>* urls);

// UTF-8 text from NSPasteboardTypeString under the shared drop cap, with
// invalid bytes replaced by U+FFFD. False on a missing or oversized read.
bool text_from_pasteboard(NSPasteboard* pasteboard, std::string& out);

}  // namespace kumiko::macos_drop
