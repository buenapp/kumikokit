// Native open-file dialog on macOS (NSOpenPanel).

#import <Cocoa/Cocoa.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <mutex>
#include <string>
#include <utility>

#include "kumikokit/app.h"
#include "kumikokit/file_dialog.h"

namespace kumiko {
namespace {

std::mutex g_fd_mutex;
bool g_fd_open = false;

NSString* ns_string(const std::string& s) {
  return [[NSString alloc] initWithBytes:s.data()
                                  length:s.size()
                                encoding:NSUTF8StringEncoding];
}

void deliver_async(std::function<void(FileDialogResult)> cb,
                   FileDialogResult result) {
  std::lock_guard<std::mutex> lock(g_fd_mutex);
  g_fd_open = false;
  kumiko::post_to_ui([cb = std::move(cb), result = std::move(result)]() mutable {
    if (cb) cb(result);
  });
}

}  // namespace

void show_open_file_dialog(const OpenFileDialogOptions& options,
                           std::function<void(FileDialogResult)> callback) {
  {
    std::lock_guard<std::mutex> lock(g_fd_mutex);
    if (g_fd_open) {
      kumiko::post_to_ui(
          [callback = std::move(callback)]() mutable {
            if (callback)
              callback({{}, "A file dialog is already open"});
          });
      return;
    }
    g_fd_open = true;
  }

  NSOpenPanel* panel = [NSOpenPanel openPanel];
  panel.title = ns_string(options.title.empty() ? "Open File" : options.title);
  panel.canChooseFiles = YES;
  panel.canChooseDirectories = NO;
  panel.allowsMultipleSelection = NO;
  panel.canCreateDirectories = NO;

  std::string start_dir = options.initial_directory;
  if (start_dir.empty() && !options.initial_file.empty()) {
    const size_t slash = options.initial_file.find_last_of('/');
    if (slash != std::string::npos) start_dir = options.initial_file.substr(0, slash);
  }
  if (!start_dir.empty()) {
    NSString* dir = ns_string(start_dir);
    if (dir) panel.directoryURL = [NSURL fileURLWithPath:dir isDirectory:YES];
  }

  // Only restrict content types when every pattern maps cleanly to an
  // extension UTType; otherwise leave all files selectable. Always include
  // UTType.data so extensionless keys remain selectable.
  NSMutableArray<UTType*>* types = [NSMutableArray array];
  bool complex_pattern = false;
  for (const auto& f : options.filters) {
    if (f.patterns.empty()) {
      // Header contract: an empty pattern group means "all files".
      complex_pattern = true;
      break;
    }
    for (const auto& pat : f.patterns) {
      if (pat.size() > 2 && pat.rfind("*.", 0) == 0) {
        const std::string ext = pat.substr(2);
        NSString* es = ns_string(ext);
        if (!es || ext.find_first_of("*?[]") != std::string::npos) {
          complex_pattern = true;
          continue;
        }
        UTType* type = [UTType typeWithFilenameExtension:es];
        if (type && ![types containsObject:type]) {
          [types addObject:type];
        } else if (!type) {
          complex_pattern = true;
        }
      } else {
        complex_pattern = true;
      }
    }
  }
  if (!complex_pattern && types.count > 0) {
    UTType* anyData = [UTType typeWithIdentifier:@"public.data"];
    if (anyData && ![types containsObject:anyData]) [types addObject:anyData];
    panel.allowedContentTypes = types;
  }

  NSWindow* parent = [NSApp keyWindow];
  if (!parent) parent = [NSApp mainWindow];

  void (^completion)(NSModalResponse) = ^(NSModalResponse response) {
    FileDialogResult result;
    if (response == NSModalResponseOK && panel.URLs.count > 0) {
      NSString* path = [panel.URLs.firstObject path];
      const char* utf8 = path ? [path UTF8String] : nullptr;
      if (utf8) result.path = utf8;
    }
    deliver_async(callback, std::move(result));
  };

  if (parent) {
    [panel beginSheetModalForWindow:parent completionHandler:completion];
  } else {
    [panel beginWithCompletionHandler:completion];
  }
}

}  // namespace kumiko
