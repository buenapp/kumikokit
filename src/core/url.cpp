// Shared URL validation and normalization for kumiko::open_url. Platform
// backends only ever receive the validated, plain ASCII link.

#include "kumikokit/url.h"

#include <atomic>
#include <cstdlib>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "core/open_url_internal.h"
#include "kumikokit/app.h"
#include "platform/window_title.h"

namespace kumiko {
namespace {

struct UrlState {
  std::mutex mutex;
  std::atomic<bool> shutting_down{false};
  detail::OpenUrlTestHook hook;
};

UrlState& url_state() {
  // Process-lifetime state: detached opener threads may finish during exit.
  static UrlState* state = new UrlState();
  return *state;
}

void shutdown_open_url() {
  url_state().shutting_down.store(true, std::memory_order_relaxed);
}

struct ExitRegistrar {
  ExitRegistrar() { std::atexit(shutdown_open_url); }
};
const ExitRegistrar g_exit_registrar;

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

bool valid_utf8_without_controls(std::string_view s, std::string* error) {
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x20 || c == 0x7F) {
      *error = "URL contains a control character";
      return false;
    }
    const size_t len = platform::utf8_sequence_length(s, i);
    if (len == 0) {
      *error = "URL is not valid UTF-8";
      return false;
    }
    if (len == 2 && c == 0xC2) {
      const unsigned char second = static_cast<unsigned char>(s[i + 1]);
      if (second >= 0x80 && second <= 0x9F) {
        *error = "URL contains a control character";
        return false;
      }
    }
    i += len;
  }
  return true;
}

bool is_hex_digit(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

bool is_valid_ipv4(std::string_view s) {
  int parts = 0;
  size_t start = 0;
  while (true) {
    const size_t dot = s.find('.', start);
    const std::string_view piece =
        s.substr(start, dot == std::string_view::npos
                            ? std::string_view::npos
                            : dot - start);
    if (piece.empty() || piece.size() > 3) return false;
    int value = 0;
    for (char c : piece) {
      if (c < '0' || c > '9') return false;
      value = value * 10 + (c - '0');
    }
    if (value > 255) return false;
    ++parts;
    if (dot == std::string_view::npos) break;
    start = dot + 1;
    if (start == s.size()) return false;
  }
  return parts == 4;
}

bool count_ipv6_groups(std::string_view part, bool allow_ipv4, int* groups) {
  if (part.empty()) return true;
  size_t start = 0;
  while (true) {
    const size_t colon = part.find(':', start);
    const std::string_view piece =
        part.substr(start, colon == std::string_view::npos
                               ? std::string_view::npos
                               : colon - start);
    if (piece.empty()) return false;
    if (piece.find('.') != std::string_view::npos) {
      if (!allow_ipv4 || colon != std::string_view::npos ||
          !is_valid_ipv4(piece))
        return false;
      *groups += 2;
    } else {
      if (piece.size() > 4) return false;
      for (char c : piece)
        if (!is_hex_digit(c)) return false;
      ++*groups;
    }
    if (colon == std::string_view::npos) break;
    start = colon + 1;
    if (start == part.size()) return false;
  }
  return true;
}

bool is_valid_ipv6(std::string_view s) {
  if (s.empty() || s.find('%') != std::string_view::npos) return false;
  const size_t double_colon = s.find("::");
  if (double_colon != std::string_view::npos &&
      s.find("::", double_colon + 2) != std::string_view::npos)
    return false;
  int groups = 0;
  if (double_colon == std::string_view::npos) {
    if (!count_ipv6_groups(s, true, &groups)) return false;
    return groups == 8;
  }
  if (!count_ipv6_groups(s.substr(0, double_colon), false, &groups))
    return false;
  if (!count_ipv6_groups(s.substr(double_colon + 2), true, &groups))
    return false;
  return groups < 8;
}

bool parse_http_host(std::string_view url, size_t colon, size_t* ipv6_open,
                     size_t* ipv6_close, std::string* error) {
  *ipv6_open = std::string_view::npos;
  *ipv6_close = std::string_view::npos;
  if (url.size() < colon + 3 || url[colon + 1] != '/' ||
      url[colon + 2] != '/') {
    *error = "URL scheme requires a host";
    return false;
  }
  const size_t authority_start = colon + 3;
  const std::string_view rest = url.substr(authority_start);
  const size_t authority_end = rest.find_first_of("/?#");
  const std::string_view authority = rest.substr(0, authority_end);
  if (authority.empty() || authority.find(' ') != std::string_view::npos) {
    *error = "URL scheme requires a host";
    return false;
  }
  const size_t at = authority.rfind('@');
  const size_t host_start = at == std::string_view::npos ? 0 : at + 1;
  const std::string_view host_and_port = authority.substr(host_start);
  if (host_and_port.empty()) {
    *error = "URL scheme requires a host";
    return false;
  }
  const auto has_bracket = [](std::string_view s) {
    return s.find('[') != std::string_view::npos ||
           s.find(']') != std::string_view::npos;
  };
  if (host_and_port.front() == '[') {
    const size_t close = host_and_port.find(']');
    if (close == std::string_view::npos || close == 1 ||
        !is_valid_ipv6(host_and_port.substr(1, close - 1)) ||
        has_bracket(host_and_port.substr(close + 1)) ||
        (close + 1 != host_and_port.size() &&
         host_and_port[close + 1] != ':')) {
      *error = "URL host is not valid";
      return false;
    }
    *ipv6_open = authority_start + host_start;
    *ipv6_close = *ipv6_open + close;
    return true;
  }
  if (has_bracket(host_and_port)) {
    *error = "URL host is not valid";
    return false;
  }
  if (host_and_port.front() == ':') {
    *error = "URL scheme requires a host";
    return false;
  }
  return true;
}

bool uri_byte_allowed(unsigned char c) {
  if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
      (c >= '0' && c <= '9'))
    return true;
  switch (c) {
    case '-':
    case '.':
    case '_':
    case '~':
    case ':':
    case '/':
    case '?':
    case '@':
    case '!':
    case '$':
    case '&':
    case '(':
    case ')':
    case '*':
    case '+':
    case ',':
    case ';':
    case '=':
      return true;
    default:
      return false;
  }
}

std::string encode_url(std::string_view url, size_t ipv6_open,
                       size_t ipv6_close) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  const auto append_percent = [&](std::string& out, unsigned char c) {
    out.push_back('%');
    out.push_back(kHex[c >> 4]);
    out.push_back(kHex[c & 0x0F]);
  };
  std::string out;
  out.reserve(url.size());
  bool seen_fragment = false;
  size_t i = 0;
  while (i < url.size()) {
    const char raw = url[i];
    const unsigned char c = static_cast<unsigned char>(raw);
    if (c == '%') {
      if (i + 2 < url.size() && is_hex_digit(url[i + 1]) &&
          is_hex_digit(url[i + 2])) {
        out.append(url.data() + i, 3);
        i += 3;
      } else {
        out += "%25";
        ++i;
      }
      continue;
    }
    if (c == '#') {
      if (seen_fragment) {
        out += "%23";
      } else {
        out.push_back('#');
        seen_fragment = true;
      }
      ++i;
      continue;
    }
    if (c == '[' || c == ']') {
      if (i == ipv6_open || i == ipv6_close)
        out.push_back(raw);
      else
        out += c == '[' ? "%5B" : "%5D";
      ++i;
      continue;
    }
    if (uri_byte_allowed(c)) {
      out.push_back(raw);
    } else {
      append_percent(out, c);
    }
    ++i;
  }
  return out;
}

}  // namespace

namespace detail {

bool open_url_shutting_down() {
  return url_state().shutting_down.load(std::memory_order_relaxed);
}

void complete_open_url(std::function<void(std::string)> callback,
                       std::string error) {
  if (!callback || open_url_shutting_down()) return;
  try {
    kumiko::post_to_ui([callback = std::move(callback),
                        error = std::move(error)]() mutable {
      if (open_url_shutting_down()) return;
      callback(std::move(error));
    });
  } catch (...) {
    // Best-effort delivery under allocation failure.
  }
}

void set_open_url_test_hook(OpenUrlTestHook hook) {
  UrlState& state = url_state();
  std::lock_guard<std::mutex> lock(state.mutex);
  state.hook = std::move(hook);
}

bool dispatch_open_url_test_hook(const std::string& url,
                                 std::function<void(std::string)>* callback) {
  OpenUrlTestHook hook;
  {
    UrlState& state = url_state();
    std::lock_guard<std::mutex> lock(state.mutex);
    if (!state.hook) return false;
    hook = state.hook;
  }
  hook(url, std::move(*callback));
  return true;
}

}  // namespace detail

void open_url(std::string url,
              std::function<void(std::string error)> callback) {
  std::string error;
  std::string clean;
  if (url.empty()) {
    error = "URL is empty";
  } else if (!valid_utf8_without_controls(url, &error)) {
    // error set by validation
  } else {
    const size_t colon = url.find(':');
    const std::string_view scheme =
        colon == std::string::npos ? std::string_view()
                                   : std::string_view(url).substr(0, colon);
    const bool http = colon != std::string::npos && equals_ci(scheme, "http");
    const bool https =
        colon != std::string::npos && equals_ci(scheme, "https");
    const bool mailto =
        colon != std::string::npos && equals_ci(scheme, "mailto");
    size_t ipv6_open = std::string_view::npos;
    size_t ipv6_close = std::string_view::npos;
    if (!http && !https && !mailto) {
      error = "Unsupported URL scheme (only http, https and mailto allowed)";
    } else if ((http || https) &&
               !parse_http_host(url, colon, &ipv6_open, &ipv6_close,
                                &error)) {
      // error set by host validation
    } else {
      clean = encode_url(url, ipv6_open, ipv6_close);
    }
  }
  if (!error.empty()) {
    detail::complete_open_url(std::move(callback), std::move(error));
    return;
  }
  platform::open_url_platform(clean, std::move(callback));
}

}  // namespace kumiko
