// Native open-file dialog on Haiku (BFilePanel with B_REFS_RECEIVED target).

#include <Application.h>
#include <Autolock.h>
#include <Entry.h>
#include <FilePanel.h>
#include <Handler.h>
#include <Message.h>
#include <Messenger.h>
#include <Path.h>
#include <Window.h>

#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "kumikokit/app.h"
#include "kumikokit/file_dialog.h"

namespace kumiko {
namespace {

const char* const kTokenField = "kk_dialog_token";

class FileDialogTarget;
std::mutex g_fd_mutex;
FileDialogTarget* g_fd_target = nullptr; // set once at handler creation

class FileDialogTarget final : public BHandler {
 public:
  // All fields below are guarded by g_fd_mutex.
  BFilePanel* current_panel = nullptr;          // open panel while busy
  std::vector<BFilePanel*> pending_panels;      // panels owned by queued tasks
  std::function<void(FileDialogResult)> callback;
  uint64_t current_token = 0;
  bool busy = false;

  void MessageReceived(BMessage* message) override {
    if (message->what != B_REFS_RECEIVED && message->what != B_CANCEL) return;

    uint64_t token = 0;
    if (message->FindUInt64(kTokenField, &token) != B_OK) return;

    FileDialogResult result;
    if (message->what == B_REFS_RECEIVED) {
      entry_ref ref;
      if (message->FindRef("refs", &ref) == B_OK) {
        BEntry entry(&ref);
        BPath path;
        if (entry.GetPath(&path) == B_OK && path.Path()) result.path = path.Path();
      }
    }

    BFilePanel* p = nullptr;
    std::function<void(FileDialogResult)> cb;
    {
      std::lock_guard<std::mutex> lock(g_fd_mutex);
      // Match message to the exact dialog request: a trailing B_CANCEL from
      // dialog 1 (or one selected for dispatch while callback 1 opens dialog 2)
      // carries dialog 1's token and can never cancel dialog 2.
      if (!busy || token != current_token) return;
      busy = false;
      p = current_panel;
      current_panel = nullptr;
      // Keep wrapper tracked in pending_panels so shutdown can still find and
      // delete it if native window teardown happens before the lambda runs.
      if (p) pending_panels.push_back(p);
      cb = std::move(callback);
    }

    // `this` (BHandler) is never deleted: Kumiko's DispatchMessage runs
    // run_pending() before forwarding to its already-selected BHandler*.
    kumiko::post_to_ui([p, result = std::move(result), cb = std::move(cb)]() mutable {
      bool owned = false;
      {
        std::lock_guard<std::mutex> lock(g_fd_mutex);
        FileDialogTarget* target = g_fd_target;
        if (target) {
          for (auto it = target->pending_panels.begin();
               it != target->pending_panels.end(); ++it) {
            if (*it == p) {
              target->pending_panels.erase(it);
              owned = true;
              break;
            }
          }
        }
      }
      // Only the task that still owns the wrapper deletes it or delivers cb;
      // if shutdown already disposed of the wrapper, this is a complete no-op.
      if (!owned) return;
      if (p) delete p;
      if (cb) cb(result);
    });
  }
};

uint64_t g_next_token = 1;

FileDialogTarget* get_target() {
  static std::once_flag once;
  static FileDialogTarget* target = nullptr;
  std::call_once(once, [] {
    auto* t = new FileDialogTarget();
    if (be_app) {
      BAutolock lock(be_app);
      be_app->AddHandler(t);
    }
    g_fd_target = t;
    target = t;
  });
  return target;
}

void post_result_now(std::function<void(FileDialogResult)> cb,
                     FileDialogResult result) {
  kumiko::post_to_ui([cb = std::move(cb), result = std::move(result)]() mutable {
    if (cb) cb(result);
  });
}

}  // namespace

void show_open_file_dialog(const OpenFileDialogOptions& options,
                           std::function<void(FileDialogResult)> callback) {
  if (!be_app) {
    post_result_now(std::move(callback),
                    {{}, "File dialog requires a running BApplication"});
    return;
  }

  FileDialogTarget* target = get_target();
  uint64_t token = 0;
  std::string error;
  {
    std::lock_guard<std::mutex> lock(g_fd_mutex);
    if (target->busy) {
      error = "A file dialog is already open";
    } else {
      token = ++g_next_token;
      target->busy = true;
      target->current_token = token;
      target->callback = std::move(callback);
    }
  }
  if (!error.empty()) {
    post_result_now(std::move(callback), {{}, error});
    return;
  }

  try {
    BAutolock lock(be_app);
    entry_ref dir_ref;
    const entry_ref* start_ref = nullptr;
    if (!options.initial_directory.empty()) {
      BEntry dir_entry(options.initial_directory.c_str(), true);
      if (dir_entry.GetRef(&dir_ref) == B_OK) start_ref = &dir_ref;
    }

    // TFilePanel copies its fMessage for BOTH B_REFS_RECEIVED and B_CANCEL,
    // so a custom token field is present on both terminal messages.
    BMessage custom_msg(B_REFS_RECEIVED);
    custom_msg.AddUInt64(kTokenField, token);
    BMessenger messenger(target, be_app);

    // Guard solely owns wrapper through title setup and Show(); only after
    // all throwing calls finish do we transfer ownership to target.
    std::unique_ptr<BFilePanel> guard(new BFilePanel(
        B_OPEN_PANEL, &messenger, start_ref,
        /*nodeFlavors=*/0, /*allowMultipleSelection=*/false,
        /*message=*/&custom_msg, /*refFilter=*/nullptr, /*modal=*/false,
        /*hideWhenDone=*/true));
    if (guard->Window()) {
      guard->Window()->SetTitle(options.title.empty()
                                    ? "Open File"
                                    : options.title.c_str());
    }
    guard->Show();
    BFilePanel* raw_panel = guard.release();
    {
      std::lock_guard<std::mutex> lock(g_fd_mutex);
      target->current_panel = raw_panel;
    }
  } catch (...) {
    std::function<void(FileDialogResult)> cb;
    {
      std::lock_guard<std::mutex> lock(g_fd_mutex);
      target->current_panel = nullptr;
      target->busy = false;
      cb = std::move(target->callback);
    }
    // Local unique_ptr guard already deleted any constructed wrapper on unwind.
    if (cb) post_result_now(std::move(cb), {{}, "Could not create Haiku file panel"});
  }
}

namespace detail {

// Runs on the be_app looper thread before native window sweep (or right after
// BApplication::Run() returns). Claims and deletes both any open panel and any
// panel still owned by a queued completion lambda, and drops callbacks so no
// later lambda or user code touches wrappers whose windows are gone. The
// immortal BHandler itself stays attached.
void shutdown_open_file_dialog() {
  std::vector<BFilePanel*> panels;
  {
    std::lock_guard<std::mutex> lock(g_fd_mutex);
    FileDialogTarget* target = g_fd_target;
    if (!target) return;
    if (target->current_panel) {
      panels.push_back(target->current_panel);
      target->current_panel = nullptr;
    }
    for (BFilePanel* p : target->pending_panels) panels.push_back(p);
    target->pending_panels.clear();
    target->busy = false;
    target->callback = nullptr;
  }
  for (BFilePanel* p : panels) {
    if (p) delete p;
  }
}

}  // namespace detail

}  // namespace kumiko
