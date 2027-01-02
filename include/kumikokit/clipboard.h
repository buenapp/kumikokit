#pragma once

#include <string>
#include <string_view>

namespace kumiko {

// System clipboard. Data flavors are identified by lower-case MIME-ish
// names ("text/plain", "text/uri-list", ...); text flavors are UTF-8.
// M2 implements "text/plain" on every backend.
//
// Backend notes:
//  win32:   OpenClipboard + CF_UNICODETEXT.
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

}  // namespace kumiko
