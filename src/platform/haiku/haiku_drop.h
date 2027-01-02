#pragma once

// Haiku drag-and-drop helpers: entry_ref lists in a BMessage and text/plain
// MIME data, callable without a window.

#include <Message.h>
#include <TypeConstants.h>

#include <string>
#include <vector>

namespace kumiko::haiku_drop {

// True when the message has a refs field or text/plain MIME data.
bool message_has_files(const BMessage& message);
bool message_has_text(const BMessage& message);

// Paths from the refs field, in order. Refs that no longer resolve are left
// out and links are not followed.
std::vector<std::string> files_from_message(const BMessage& message);

// UTF-8 text from text/plain MIME data under the shared drop cap, with
// invalid bytes replaced by U+FFFD. False on a missing or oversized read.
bool text_from_message(const BMessage& message, std::string& out);

}  // namespace kumiko::haiku_drop
