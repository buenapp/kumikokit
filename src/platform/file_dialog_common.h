#pragma once

#include <string>

namespace kumiko::file_dialog_detail {

// Appends default_extension (leading dot optional) when the last path component
// has no dot. Empty paths/extensions and names such as .profile or
// archive.tar.gz stay unchanged. Backslash separates path components only when
// windows_paths is true; elsewhere it is a legal file name character.
inline std::string apply_default_extension(
    const std::string& path, const std::string& default_extension,
    bool windows_paths = false) {
  if (path.empty() || default_extension.empty()) return path;
  const size_t slash = path.find_last_of(windows_paths ? "/\\" : "/");
  const size_t name_start = slash == std::string::npos ? 0 : slash + 1;
  if (name_start >= path.size()) return path;
  if (path.find('.', name_start) != std::string::npos) return path;
  std::string out = path;
  if (default_extension.front() != '.') out += '.';
  out += default_extension;
  return out;
}

// Reduces a suggested file name to a clean leaf name. Slash always separates
// folders; backslash and Windows forbidden characters are handled only when
// windows_paths is true. Control characters, newlines and '|' are replaced on
// every platform. Dot-only suggestions are dropped.
inline std::string clean_suggested_file_name(const std::string& hint,
                                             bool windows_paths) {
  const size_t slash = hint.find_last_of(windows_paths ? "/\\" : "/");
  const std::string leaf =
      slash == std::string::npos ? hint : hint.substr(slash + 1);
  std::string out;
  out.reserve(leaf.size());
  for (char c : leaf) {
    const unsigned char byte = static_cast<unsigned char>(c);
    bool bad = byte < 0x20 || byte == 0x7F || c == '|';
    if (windows_paths &&
        (c == '<' || c == '>' || c == ':' || c == '"' || c == '\\' ||
         c == '?' || c == '*'))
      bad = true;
    out += bad ? '_' : c;
  }
  if (out == "." || out == "..") return {};
  return out;
}

// True only for drive-absolute (X:\ or X:/) and UNC/device (\\ or //) Windows
// paths. Drive-relative, root-relative and bare names are rejected.
inline bool windows_path_is_absolute(const std::string& path) {
  if (path.size() >= 3 &&
      ((path[0] >= 'A' && path[0] <= 'Z') ||
       (path[0] >= 'a' && path[0] <= 'z')) &&
      path[1] == ':' && (path[2] == '\\' || path[2] == '/'))
    return true;
  if (path.size() >= 2 &&
      ((path[0] == '\\' && path[1] == '\\') ||
       (path[0] == '/' && path[1] == '/')))
    return true;
  return false;
}

// True only when the final path exists and the user was not asked about that
// path: adding the default extension changed the chosen path after the dialog
// closed, or the helper does not confirm overwrites.
inline bool overwrite_unprompted(const std::string& chosen_path,
                                 const std::string& final_path,
                                 bool dialog_confirms_overwrite,
                                 bool final_exists) {
  if (chosen_path.empty() || final_path.empty() || !final_exists) return false;
  if (final_path != chosen_path) return true;
  return !dialog_confirms_overwrite;
}

}  // namespace kumiko::file_dialog_detail
