// Haiku link opening through be_roster->Launch with the scheme's URL MIME
// type. Launch runs on a worker thread because it can block.

#include <Application.h>
#include <Roster.h>

#include <string>
#include <thread>
#include <utility>

#include "../../core/open_url_internal.h"

namespace kumiko::platform {
namespace {

std::string url_mime_type(const std::string& url) {
  const size_t colon = url.find(':');
  const std::string scheme =
      colon == std::string::npos ? std::string() : url.substr(0, colon);
  std::string lower;
  lower.reserve(scheme.size());
  for (char raw : scheme) {
    const unsigned char c = static_cast<unsigned char>(raw);
    if (c >= 'A' && c <= 'Z')
      lower.push_back(static_cast<char>(c - 'A' + 'a'));
    else
      lower.push_back(static_cast<char>(c));
  }
  return "application/x-vnd.Be.URL." + lower;
}

void open_url_thread(std::string url, std::string mime_type,
                     std::function<void(std::string)> callback) noexcept {
  std::string error;
  try {
    if (!be_roster) {
      error = "Haiku roster is not available";
    } else {
      const char* const args[] = {url.c_str(), nullptr};
      const status_t status =
          be_roster->Launch(mime_type.c_str(), 1, args, nullptr);
      if (status != B_OK && status != B_ALREADY_RUNNING) {
        error = "Could not open URL (error " +
                std::to_string(static_cast<long>(status)) + ")";
      }
    }
  } catch (...) {
    error.clear();
    try {
      error = "Could not open URL";
    } catch (...) {
    }
  }
  detail::complete_open_url(std::move(callback), std::move(error));
}

}  // namespace

void open_url_platform(const std::string& url,
                       std::function<void(std::string)> callback) {
  if (detail::open_url_shutting_down()) return;
  if (detail::dispatch_open_url_test_hook(url, &callback)) return;
  if (url.empty()) {
    detail::complete_open_url(std::move(callback), "URL is empty");
    return;
  }
  if (!be_roster) {
    detail::complete_open_url(std::move(callback),
                              "Haiku roster is not available");
    return;
  }
  const std::string mime_type = url_mime_type(url);
  try {
    std::thread(open_url_thread, url, mime_type, callback).detach();
  } catch (...) {
    detail::complete_open_url(std::move(callback),
                              "Could not start URL opener thread");
  }
}

}  // namespace kumiko::platform
