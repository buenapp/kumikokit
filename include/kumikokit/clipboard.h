#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "kumikokit/geometry.h"

namespace kumiko {

// System clipboard. Data flavors are identified by lower-case MIME-ish
// names ("text/plain", "text/uri-list", ...); text flavors are UTF-8.
// M2 implements "text/plain" on every backend.
//
// Backend notes:
//  win32:   OpenClipboard (current task) + CF_UNICODETEXT. OLE IDataObject
//           replaces this when rich flavors / drag&drop land.
//  xcb:     CLIPBOARD selection, UTF8_STRING (+ STRING for legacy clients).
//           Payloads over the request limit use INCR in both directions.
//  wayland: wl_data_device, text/plain;charset=utf-8.
//  cocoa:   NSPasteboard, NSPasteboardTypeString.
//  beapi:   BClipboard("system"), "text/plain" B_MIME_TYPE.
class Clipboard {
 public:
  // Process-wide clipboard bound to the platform backend.
  static Clipboard& instance();

  virtual ~Clipboard() = default;

  virtual void set_text(std::string_view utf8) = 0;
  virtual std::string get_text() = 0;  // empty when no text flavor present
  virtual bool has_text() = 0;
};

// --- Drag & drop: API SHAPE ONLY -----------------------------------------
// No implementations yet; this pins the vocabulary so widgets and backends
// can be written against it later without churn. Same flavor model as the
// clipboard: a drag offers a set of flavors with a lazy data provider, the
// target negotiates an operation per event.
//
// Planned mappings: win32 IDropSource/IDropTarget (OLE), xcb XDND,
// wayland wl_data_device drag, cocoa NSDraggingSource/Destination,
// beapi BMessage-based drag.

enum class DragOp : uint32_t {
  kNone = 0,
  kCopy = 1 << 0,
  kMove = 1 << 1,
  kLink = 1 << 2,
};

constexpr DragOp operator|(DragOp a, DragOp b) {
  return static_cast<DragOp>(static_cast<uint32_t>(a) |
                             static_cast<uint32_t>(b));
}

struct DragData {
  std::vector<std::string> flavors;  // offered, best first
  // Returns the payload for one flavor (empty when unavailable).
  std::function<std::string(std::string_view flavor)> get_data;
};

// Views get these via the root view once backends exist; positions are
// view-local, like every other event.
class DragDelegate {
 public:
  virtual ~DragDelegate() = default;
  virtual DragOp on_drag_enter(const DragData& data, Point pos,
                               DragOp allowed) = 0;
  virtual DragOp on_drag_over(const DragData& data, Point pos,
                              DragOp allowed) = 0;
  virtual void on_drag_leave() = 0;
  virtual bool on_drop(const DragData& data, Point pos, DragOp op) = 0;
};

}  // namespace kumiko
