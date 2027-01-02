// Haiku drag-and-drop data helpers: refs to paths on disk and text/plain.

#include "haiku_drop.h"

#include <Entry.h>
#include <Path.h>

#include <cstddef>
#include <string_view>
#include <utility>
#include <vector>

#include "../../core/drop_utils.h"

namespace kumiko::haiku_drop {

bool message_has_files(const BMessage& message) {
  return message.HasData("refs", B_REF_TYPE);
}

bool message_has_text(const BMessage& message) {
  return message.HasData("text/plain", B_MIME_TYPE);
}

std::vector<std::string> files_from_message(const BMessage& message) {
  std::vector<std::string> files;
  entry_ref ref;
  for (int32 i = 0; message.FindRef("refs", i, &ref) == B_OK; ++i) {
    BEntry entry(&ref, false);
    if (entry.InitCheck() != B_OK || !entry.Exists()) continue;
    BPath path;
    if (entry.GetPath(&path) != B_OK || !path.Path() || !*path.Path())
      continue;
    files.emplace_back(path.Path());
  }
  return files;
}

bool text_from_message(const BMessage& message, std::string& out) {
  const void* data = nullptr;
  ssize_t length = 0;
  if (message.FindData("text/plain", B_MIME_TYPE, &data, &length) != B_OK ||
      length < 0 || (length > 0 && !data))
    return false;
  if (static_cast<size_t>(length) > drop_detail::kMaxDropBytes) return false;
  return drop_detail::decode_text_drop(
      std::string_view(static_cast<const char*>(data),
                       static_cast<size_t>(length)),
      out);
}

}  // namespace kumiko::haiku_drop
