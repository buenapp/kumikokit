#pragma once

// Shared text/uri-list and UTF-8 helpers for drag and drop readers.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace kumiko::drop_detail {

// Shared cap for every dropped payload or text read.
inline constexpr size_t kMaxDropBytes = 64u * 1024u * 1024u;

// Local file paths from a text/uri-list body, in order. Only absolute local
// file URIs with an empty, localhost or local host survive; comments, other
// schemes or hosts, relative paths, bad percent escapes and NUL are left out.
std::vector<std::string> parse_uri_list(std::string_view data);

// UTF-8 text with invalid bytes replaced by U+FFFD.
std::string sanitize_text(std::string_view data);

// Decodes dropped UTF-8 text under the shared cap. Returns false and leaves
// out unchanged when data is too large.
bool decode_text_drop(std::string_view data, std::string& out);

// Host name used to recognize local file URIs.
std::string local_hostname();

}  // namespace kumiko::drop_detail
