#include "core/drop_utils.h"

#include <optional>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "platform/window_title.h"

namespace kumiko::drop_detail {
namespace {

bool equals_ci(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    unsigned char ca = static_cast<unsigned char>(a[i]);
    unsigned char cb = static_cast<unsigned char>(b[i]);
    if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
    if (ca != cb) return false;
  }
  return true;
}

bool is_hex_digit(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

unsigned hex_value(char c) {
  if (c >= '0' && c <= '9') return static_cast<unsigned>(c - '0');
  if (c >= 'a' && c <= 'f') return static_cast<unsigned>(c - 'a' + 10);
  return static_cast<unsigned>(c - 'A' + 10);
}

bool is_local_host(std::string_view host) {
  if (host.empty() || equals_ci(host, "localhost")) return true;
  const std::string local = local_hostname();
  return !local.empty() && equals_ci(host, local);
}

std::optional<std::string> decode_path(std::string_view path) {
  std::string out;
  out.reserve(path.size());
  for (size_t i = 0; i < path.size();) {
    const char c = path[i];
    if (c == '%') {
      if (i + 2 >= path.size() || !is_hex_digit(path[i + 1]) ||
          !is_hex_digit(path[i + 2]))
        return std::nullopt;
      const unsigned value = (hex_value(path[i + 1]) << 4) |
                             hex_value(path[i + 2]);
      if (value == 0) return std::nullopt;
      out.push_back(static_cast<char>(value));
      i += 3;
    } else {
      if (c == '\0') return std::nullopt;
      out.push_back(c);
      ++i;
    }
  }
  return out;
}

std::optional<std::string> parse_file_uri(std::string_view line) {
  if (line.size() < 5 || !equals_ci(line.substr(0, 5), "file:"))
    return std::nullopt;
  std::string_view rest = line.substr(5);
  std::string_view path;
  if (rest.size() >= 2 && rest[0] == '/' && rest[1] == '/') {
    const size_t slash = rest.find('/', 2);
    if (slash == std::string_view::npos) return std::nullopt;
    const std::string_view host = rest.substr(2, slash - 2);
    if (!is_local_host(host)) return std::nullopt;
    path = rest.substr(slash);
  } else if (!rest.empty() && rest[0] == '/') {
    path = rest;
  } else {
    return std::nullopt;
  }
  if (path.empty() || path[0] != '/') return std::nullopt;
  return decode_path(path);
}

}  // namespace

std::vector<std::string> parse_uri_list(std::string_view data) {
  std::vector<std::string> out;
  size_t pos = 0;
  while (pos < data.size()) {
    size_t end = data.find('\n', pos);
    if (end == std::string_view::npos) end = data.size();
    std::string_view line = data.substr(pos, end - pos);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (!line.empty() && line[0] != '#') {
      if (auto path = parse_file_uri(line)) out.push_back(std::move(*path));
    }
    pos = end == data.size() ? data.size() : end + 1;
  }
  return out;
}

std::string sanitize_text(std::string_view data) {
  return platform::sanitize_utf8(data);
}

bool decode_text_drop(std::string_view data, std::string& out) {
  if (data.size() > kMaxDropBytes) return false;
  out = sanitize_text(data);
  return true;
}

std::string local_hostname() {
  static const std::string name = [] {
#ifdef _WIN32
    char buf[256]{};
    DWORD size = static_cast<DWORD>(sizeof(buf));
    if (GetComputerNameA(buf, &size) && size > 0)
      return std::string(buf, size);
    return std::string();
#else
    char buf[256]{};
    if (gethostname(buf, sizeof(buf) - 1) == 0) return std::string(buf);
    return std::string();
#endif
  }();
  return name;
}

}  // namespace kumiko::drop_detail
