#pragma once

#include <functional>
#include <string>

namespace kumiko {
namespace detail {

// Posts a validated result to the UI thread, suppressing delivery after
// process shutdown. An empty error means success.
void complete_open_url(std::function<void(std::string)> callback,
                       std::string error);
bool open_url_shutting_down();

// Internal test hook: receives the final ASCII link and callback. When set,
// platform backends call it instead of the native opener and the hook owns
// callback delivery (usually through complete_open_url).
using OpenUrlTestHook = std::function<void(
    const std::string& url, std::function<void(std::string)> callback)>;
void set_open_url_test_hook(OpenUrlTestHook hook);
// Takes the callback only when a hook is installed.
bool dispatch_open_url_test_hook(const std::string& url,
                                 std::function<void(std::string)>* callback);

}  // namespace detail

namespace platform {

void open_url_platform(const std::string& url,
                       std::function<void(std::string)> callback);

}  // namespace platform
}  // namespace kumiko
