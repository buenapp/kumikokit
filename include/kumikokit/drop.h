#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "kumikokit/geometry.h"

namespace kumiko {

// What an active drag offers. The data itself is not readable before drop.
enum class DropKind : uint8_t { None, Files, Text };

// Position is view-local in View and window-local in WindowDelegate.
struct DragInfo {
  Point position;
  bool files = false;
  bool text = false;
};

// A completed drop. Position uses the same coordinates as DragInfo. Files
// are absolute local paths as the bytes the system uses (not transcoded);
// on Windows they are UTF-8, converted the way the file dialog does it.
// Text is UTF-8 with invalid bytes replaced by U+FFFD.
struct DropEvent {
  Point position;
  DropKind kind = DropKind::None;
  std::vector<std::string> files;
  std::string text;
};

}  // namespace kumiko
