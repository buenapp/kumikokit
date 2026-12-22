#pragma once

namespace kumiko {

// Pointer shapes a view can request while hovered or dragging.
enum class CursorShape {
  Default,
  ResizeHorizontal,  // vertical divider between side-by-side panes
  ResizeVertical,    // horizontal divider between stacked panes
};

}  // namespace kumiko
