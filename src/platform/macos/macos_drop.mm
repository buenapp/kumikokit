// macOS drag-and-drop data helpers: NSURL file lists and NSPasteboard text.

#import "macos_drop.h"

#include <string>
#include <string_view>
#include <vector>

#include "../../core/drop_utils.h"

namespace kumiko::macos_drop {

std::vector<std::string> files_from_urls(NSArray<NSURL*>* urls) {
  std::vector<std::string> files;
  if (!urls) return files;
  for (id item in urls) {
    if (![item isKindOfClass:[NSURL class]]) continue;
    NSURL* url = (NSURL*)item;
    if (!url.isFileURL) continue;
    NSURL* resolved = url.isFileReferenceURL ? url.filePathURL : url;
    if (!resolved || !resolved.isFileURL) continue;
    const char* path = resolved.fileSystemRepresentation;
    if (!path || !*path) continue;
    files.emplace_back(path);
  }
  return files;
}

bool text_from_pasteboard(NSPasteboard* pasteboard, std::string& out) {
  if (!pasteboard) return false;
  NSString* string = [pasteboard stringForType:NSPasteboardTypeString];
  if (!string) return false;
  if (string.length == 0) {
    out.clear();
    return true;
  }
  const NSUInteger bytes =
      [string lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
  if (bytes == 0 || bytes > drop_detail::kMaxDropBytes) return false;
  NSData* data = [string dataUsingEncoding:NSUTF8StringEncoding];
  if (!data || data.length > drop_detail::kMaxDropBytes ||
      (data.length > 0 && !data.bytes))
    return false;
  return drop_detail::decode_text_drop(
      std::string_view(static_cast<const char*>(data.bytes), data.length),
      out);
}

}  // namespace kumiko::macos_drop
