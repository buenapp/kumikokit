// Native open and save file dialogs on macOS (NSOpenPanel and NSSavePanel).

#import <Cocoa/Cocoa.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "kumikokit/app.h"
#include "kumikokit/file_dialog.h"
#include "../file_dialog_common.h"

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

NSArray<UTType*>* advisory_content_types(
    const std::vector<FileDialogFilter>& filters, bool* complex) {
  NSMutableArray<UTType*>* types = [NSMutableArray array];
  *complex = false;
  for (const auto& f : filters) {
    if (f.patterns.empty()) {
      *complex = true;
      break;
    }
    for (const auto& pat : f.patterns) {
      if (pat.size() > 2 && pat.rfind("*.", 0) == 0) {
        const std::string ext = pat.substr(2);
        NSString* es = ns_string(ext);
        if (!es || ext.find_first_of("*?[]") != std::string::npos) {
          *complex = true;
          continue;
        }
        UTType* type = [UTType typeWithFilenameExtension:es];
        if (type && ![types containsObject:type]) {
          [types addObject:type];
        } else if (!type) {
          *complex = true;
        }
      } else {
        *complex = true;
      }
    }
  }
  if (!*complex && types.count > 0) {
    UTType* anyData = [UTType typeWithIdentifier:@"public.data"];
    if (anyData && ![types containsObject:anyData]) [types addObject:anyData];
    return types;
  }
  return nil;
}

void show_dialog(bool save, const std::string& title,
                 const std::string& initial_directory,
                 const std::string& initial_file,
                 const std::vector<FileDialogFilter>& filters,
                 const std::string& default_extension,
                 std::function<void(FileDialogResult)> callback) {
  {
    std::lock_guard<std::mutex> lock(g_fd_mutex);
    if (g_fd_open) {
      kumiko::post_to_ui([callback = std::move(callback)]() mutable {
        if (callback)
          callback({{}, "A file dialog is already open"});
      });
      return;
    }
    g_fd_open = true;
  }

  NSOpenPanel* open_panel = save ? nil : [NSOpenPanel openPanel];
  NSSavePanel* panel = save ? [NSSavePanel savePanel] : open_panel;
  NSString* panel_title =
      ns_string(title.empty() ? (save ? "Save File" : "Open File") : title);
  if (!panel_title)
    panel_title = ns_string(save ? "Save File" : "Open File");
  panel.title = panel_title;

  std::string start_dir = initial_directory;
  const std::string suggested =
      save ? file_dialog_detail::clean_suggested_file_name(initial_file, false)
           : initial_file;
  if (save) {
    panel.canCreateDirectories = YES;
    panel.allowsOtherFileTypes = YES;
    panel.extensionHidden = NO;
    if (!suggested.empty()) {
      NSString* suggested_name = ns_string(suggested);
      if (suggested_name) panel.nameFieldStringValue = suggested_name;
    }
  } else {
    open_panel.canChooseFiles = YES;
    open_panel.canChooseDirectories = NO;
    open_panel.allowsMultipleSelection = NO;
    open_panel.canCreateDirectories = NO;
    if (start_dir.empty() && !initial_file.empty()) {
      const size_t slash = initial_file.find_last_of('/');
      if (slash != std::string::npos)
        start_dir = initial_file.substr(0, slash);
    }
  }
  if (!start_dir.empty()) {
    NSString* dir = ns_string(start_dir);
    if (dir) panel.directoryURL = [NSURL fileURLWithPath:dir isDirectory:YES];
  }

  if (!save) {
    bool complex_pattern = false;
    NSArray<UTType*>* types = advisory_content_types(filters, &complex_pattern);
    if (!complex_pattern && types) panel.allowedContentTypes = types;
  }

  NSWindow* parent = [NSApp keyWindow];
  if (!parent) parent = [NSApp mainWindow];

  const std::string default_ext = save ? default_extension : std::string();
  void (^completion)(NSModalResponse) = ^(NSModalResponse response) {
    FileDialogResult result;
    if (response == NSModalResponseOK) {
      NSURL* url = save
                       ? panel.URL
                       : (open_panel.URLs.count > 0
                              ? open_panel.URLs.firstObject
                              : nil);
      NSString* path = url ? url.path : nil;
      const char* utf8 = path ? [path UTF8String] : nullptr;
      if (utf8) {
        const std::string chosen = utf8;
        if (save && !chosen.empty()) {
          const std::string final_path =
              file_dialog_detail::apply_default_extension(chosen, default_ext,
                                                          false);
          NSString* final_ns = ns_string(final_path);
          const bool exists =
              final_ns &&
              [[NSFileManager defaultManager] fileExistsAtPath:final_ns];
          result.path = final_path;
          result.overwrite_unprompted =
              file_dialog_detail::overwrite_unprompted(chosen, final_path, true,
                                                       exists);
        } else {
          result.path = chosen;
        }
      }
    }
    deliver_async(callback, std::move(result));
  };

  if (parent) {
    [panel beginSheetModalForWindow:parent completionHandler:completion];
  } else {
    [panel beginWithCompletionHandler:completion];
  }
}

}  // namespace

void show_open_file_dialog(const OpenFileDialogOptions& options,
                           std::function<void(FileDialogResult)> callback) {
  show_dialog(false, options.title, options.initial_directory,
              options.initial_file, options.filters, std::string(),
              std::move(callback));
}

void show_save_file_dialog(const SaveFileDialogOptions& options,
                           std::function<void(FileDialogResult)> callback) {
  show_dialog(true, options.title, options.initial_directory,
              options.initial_file, options.filters,
              options.default_extension, std::move(callback));
}

}  // namespace kumiko
