// macOS link opening through NSWorkspace. The completion handler runs on
// another thread and posts the result back to the UI thread.

#import <Cocoa/Cocoa.h>

#include <string>
#include <utility>

#include "../../core/open_url_internal.h"

namespace kumiko::platform {
namespace {

NSString* ns_string(const std::string& s) {
  return [[NSString alloc] initWithBytes:s.data()
                                  length:s.size()
                                encoding:NSUTF8StringEncoding];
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
  @autoreleasepool {
    NSURL* ns_url = [NSURL URLWithString:ns_string(url)];
    if (!ns_url) {
      detail::complete_open_url(std::move(callback), "Could not create URL");
      return;
    }
    if (@available(macOS 10.15, *)) {
      NSWorkspaceOpenConfiguration* configuration =
          [NSWorkspaceOpenConfiguration configuration];
      std::function<void(std::string)> completion = std::move(callback);
      [[NSWorkspace sharedWorkspace]
          openURL:ns_url
          configuration:configuration
          completionHandler:^(NSRunningApplication* app, NSError* error) {
            (void)app;
            @autoreleasepool {
              std::string message;
              if (error) {
                NSString* description = [error localizedDescription];
                const char* utf8 =
                    description ? [description UTF8String] : nullptr;
                if (utf8 && *utf8) {
                  message = utf8;
                } else {
                  message = "Could not open URL (error " +
                            std::to_string(
                                static_cast<long>([error code])) +
                            ")";
                }
              }
              detail::complete_open_url(completion, std::move(message));
            }
          }];
    } else {
      detail::complete_open_url(
          std::move(callback),
          "Opening URLs requires macOS 10.15 or later");
    }
  }
}

}  // namespace kumiko::platform
