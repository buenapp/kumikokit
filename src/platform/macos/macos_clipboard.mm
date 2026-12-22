// Kumiko Kit macOS clipboard — NSPasteboard, NSPasteboardTypeString.

#import <Cocoa/Cocoa.h>

#include "kumikokit/clipboard.h"

namespace kumiko {
namespace {

class MacClipboard final : public Clipboard {
 public:
  void set_text(std::string_view utf8) override {
    NSPasteboard* pb = [NSPasteboard generalPasteboard];
    [pb clearContents];
    NSString* str = [[NSString alloc] initWithBytes:utf8.data()
                                             length:utf8.size()
                                           encoding:NSUTF8StringEncoding];
    if (str) [pb setString:str forType:NSPasteboardTypeString];
  }

  std::string get_text() override {
    NSString* str =
        [[NSPasteboard generalPasteboard] stringForType:NSPasteboardTypeString];
    return str ? std::string([str UTF8String]) : std::string();
  }

  bool has_text() override {
    return [[NSPasteboard generalPasteboard]
               availableTypeFromArray:@[ NSPasteboardTypeString ]] != nil;
  }
};

}  // namespace

Clipboard& Clipboard::instance() {
  static MacClipboard instance;
  return instance;
}

}  // namespace kumiko
