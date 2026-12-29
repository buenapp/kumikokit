// Native file-open dialog on Unix via desktop file chooser helpers
// (zenity or kdialog). The worker thread creates the pipe, forks and execs the
// helper (no shell), drains stdout and reaps the helper on that same thread,
// and delivers results to the UI via post_to_ui.

#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "kumikokit/app.h"
#include "kumikokit/file_dialog.h"
#include "../file_dialog_common.h"

namespace kumiko {
namespace {

constexpr size_t kMaxOutputBytes = 64 * 1024;
constexpr int kDrainChunksPerPass = 64;

enum class DialogKind { kOpen, kSave };

struct JobData {
  std::function<void(FileDialogResult)> callback;
};

struct DialogOptions {
  DialogKind kind = DialogKind::kOpen;
  std::string title;
  std::string initial_directory;
  std::string initial_file;
  std::vector<FileDialogFilter> filters;
  std::string default_extension;
};

struct DialogState {
  std::mutex mu;
  std::thread worker;  // joined on UI completion or process shutdown
  bool active = false; // true while slot owned until UI completion releases it
  std::atomic<bool> shutting_down{false};
};

// Process-lifetime singletons (intentionally never destroyed at static exit):
// worker threads can reference them safely during process exit.
DialogState& state() {
  static DialogState* s = new DialogState();
  return *s;
}

void shutdown_dialogs();

// Register at static initialization (before main) rather than lazily on
// first dialog: a late std::atexit call from a thread while exit() is already
// running can succeed yet never run its handler.
struct ExitRegistrar {
  ExitRegistrar() { std::atexit(shutdown_dialogs); }
};
const ExitRegistrar g_exit_registrar;

// Runs from std::atexit. Only sets the shutdown flag and joins s.worker: the
// worker is the sole creator/killer/reaper of its helper process. Because
// s.worker is stored before the worker may fork, atexit never misses a live
// helper and never waits on user interaction.
void shutdown_dialogs() {
  DialogState& s = state();
  std::thread to_join;
  {
    std::lock_guard<std::mutex> lock(s.mu);
    s.shutting_down.store(true, std::memory_order_relaxed);
    if (s.worker.joinable()) to_join = std::move(s.worker);
  }
  if (to_join.joinable()) to_join.join();
}

int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::string join_strings(const std::vector<std::string>& items,
                         const char* sep) {
  std::string out;
  for (size_t i = 0; i < items.size(); ++i) {
    if (i > 0) out += sep;
    out += items[i];
  }
  return out;
}

std::string clean_zenity_label(const std::string& label) {
  std::string out;
  for (char c : label) {
    if (c == '|') out += '/';
    else if (c == '\n' || c == '\r' || c == '\0') out += ' ';
    else out += c;
  }
  if (out.empty()) out = "Files";
  return out;
}

bool pattern_safe_for_zenity(const std::string& pat) {
  if (pat.empty()) return false;
  for (char c : pat)
    if (c == '|' || c == '\n' || c == '\r' || c == '\0') return false;
  return true;
}

// Labels for kdialog/Qt must not introduce separators: kdialog maps '|' to
// newline, Qt splits on newline OR ";;", and kdialog parseString decodes '\'
// escapes such as literal "\n". Replace all of these in display labels.
std::string clean_kdialog_label(const std::string& label) {
  std::string out;
  for (char c : label) {
    if (c == '|' || c == ';' || c == '\\') out += ' ';
    else if (c != '\n' && c != '\r' && c != '\0') out += c;
  }
  if (out.empty()) out = "Files";
  return out;
}

// Advisory kdialog glob patterns must not break '|' or ";;" separators, Qt
// label(patterns) grouping or kdialog backslash unescaping. Skip such patterns
// (filters are advisory and "All files (*)" is always offered).
bool pattern_safe_for_kdialog(const std::string& pat) {
  if (pat.empty()) return false;
  for (char c : pat)
    if (c == '|' || c == '(' || c == ')' || c == ';' || c == '\\' ||
        c == '\n' || c == '\r' || c == '\0')
      return false;
  return true;
}

std::string find_helper(const char* name) {
  const char* path_env = std::getenv("PATH");
  if (!path_env) return {};
  std::string paths(path_env);
  size_t start = 0;
  while (start <= paths.size()) {
    const size_t end = paths.find(':', start);
    std::string dir = paths.substr(
        start, end == std::string::npos ? std::string::npos : end - start);
    if (dir.empty()) dir = ".";
    const std::string candidate = dir + "/" + name;
    if (access(candidate.c_str(), X_OK) == 0) return candidate;
    if (end == std::string::npos) break;
    start = end + 1;
  }
  return {};
}

enum class HelperKind { kZenity, kKDialog };

std::string avoid_leading_option(const std::string& path) {
  if (!path.empty() && path.front() == '-') return "./" + path;
  return path;
}

std::string current_directory() {
  char buf[PATH_MAX];
  if (getcwd(buf, sizeof(buf))) return buf;
  return "/";
}

std::string absolute_save_start(std::string path) {
  if (!path.empty() && path.front() == '/') return path;
  if (path.empty()) {
    const char* home = std::getenv("HOME");
    if (home && home[0] == '/') return home;
    return current_directory();
  }
  const std::string cwd = current_directory();
  if (cwd == "/") return "/" + path;
  return cwd + "/" + path;
}

std::vector<std::string> build_argv_strings(HelperKind kind,
                                            const DialogOptions& opts) {
  const bool save = opts.kind == DialogKind::kSave;
  std::vector<std::string> args;
  const std::string title =
      opts.title.empty()
          ? (save ? std::string("Save File") : std::string("Open File"))
          : opts.title;
  const std::string hint =
      save ? file_dialog_detail::clean_suggested_file_name(opts.initial_file,
                                                           false)
           : opts.initial_file;
  if (kind == HelperKind::kZenity) {
    if (save) {
      args = {"zenity", "--file-selection", "--save", "--confirm-overwrite",
              "--title=" + title};
      if (!hint.empty() && !opts.initial_directory.empty()) {
        std::string dir = opts.initial_directory;
        if (dir.back() != '/') dir += '/';
        args.push_back("--filename=" + dir + hint);
      } else if (!opts.initial_directory.empty()) {
        std::string dir = opts.initial_directory;
        if (dir.back() != '/') dir += '/';
        args.push_back("--filename=" + dir);
      } else if (!hint.empty()) {
        args.push_back("--filename=" + avoid_leading_option(hint));
      }
    } else {
      args = {"zenity", "--file-selection", "--title=" + title};
      if (!opts.initial_file.empty() && !opts.initial_directory.empty()) {
        args.push_back("--filename=" + opts.initial_directory + "/" +
                       opts.initial_file);
      } else if (!opts.initial_directory.empty()) {
        args.push_back("--filename=" + opts.initial_directory + "/");
      } else if (!opts.initial_file.empty()) {
        args.push_back("--filename=" + opts.initial_file);
      }
    }
    for (const auto& f : opts.filters) {
      std::vector<std::string> pats;
      for (const auto& p : f.patterns)
        if (pattern_safe_for_zenity(p)) pats.push_back(p);
      std::string filter = clean_zenity_label(f.label) + " | ";
      filter += pats.empty() ? "*" : join_strings(pats, " ");
      args.push_back("--file-filter=" + filter);
    }
    args.push_back("--file-filter=All files | *");
  } else {
    // kdialog replaces '|' with '\n' and calls Qt setNameFilter, which splits
    // on '\n' (when ";;" is absent) and parses "Label (pattern1 pattern2)".
    // "--" ends option parsing so directory hints never parse as flags.
    if (save) {
      args = {"kdialog", "--title", title, "--getsavefilename", "--"};
      std::string start_dir = opts.initial_directory;
      if (!hint.empty()) {
        if (start_dir.empty()) {
          start_dir = hint;
        } else {
          if (start_dir.back() != '/') start_dir += '/';
          start_dir += hint;
        }
      }
      args.push_back(absolute_save_start(std::move(start_dir)));
    } else {
      args = {"kdialog", "--title", title, "--getopenfilename", "--"};
      std::string start_dir = opts.initial_directory;
      if (!opts.initial_file.empty() &&
          (start_dir.empty() ||
           opts.initial_file.find('/') != std::string::npos)) {
        start_dir = opts.initial_file;
      } else if (!opts.initial_file.empty()) {
        start_dir += "/" + opts.initial_file;
      }
      if (start_dir.empty()) {
        const char* home = std::getenv("HOME");
        start_dir = (home && *home) ? home : ".";
      }
      args.push_back(start_dir);
    }
    std::vector<std::string> groups;
    for (const auto& f : opts.filters) {
      std::vector<std::string> pats;
      for (const auto& p : f.patterns)
        if (pattern_safe_for_kdialog(p)) pats.push_back(p);
      const std::string label = clean_kdialog_label(f.label);
      groups.push_back(label + " (" +
                       (pats.empty() ? std::string("*")
                                     : join_strings(pats, " ")) +
                       ")");
    }
    groups.push_back("All files (*)");
    args.push_back(join_strings(groups, " | "));
  }
  return args;
}

void post_result(std::function<void(FileDialogResult)> callback,
                 const std::string& error) {
  try {
    FileDialogResult result;
    result.error = error;
    kumiko::post_to_ui([callback = std::move(callback),
                        result = std::move(result)]() mutable {
      if (callback) callback(result);
    });
  } catch (...) {
    // Best-effort notification under allocation failure.
  }
}

// Queues the single UI completion that releases the slot, collects the
// finished worker thread and invokes user code. With LoopCore::post's strong
// guarantee, a throw means nothing was queued: clear active so the next call
// is not rejected as busy and collect the joinable worker on next launch (or
// join it right here once this worker function returns).
void post_completion(DialogState& s, std::shared_ptr<JobData> data,
                     FileDialogResult result) noexcept {
  try {
    std::lock_guard<std::mutex> lock(s.mu);
    if (s.shutting_down.load(std::memory_order_relaxed)) return;
    kumiko::post_to_ui([s_ptr = &s, data, result = std::move(result)]() mutable {
      std::thread to_join;
      {
        std::lock_guard<std::mutex> lock(s_ptr->mu);
        if (s_ptr->shutting_down.load(std::memory_order_relaxed)) return;
        s_ptr->active = false;
        if (s_ptr->worker.joinable()) to_join = std::move(s_ptr->worker);
      }
      // Worker already finished its loop and only returns from its thread
      // function after queueing this lambda, so join never waits on UI input.
      if (to_join.joinable()) to_join.join();
      auto cb = std::move(data->callback);
      if (cb) cb(result);
    });
  } catch (...) {
    std::lock_guard<std::mutex> lock(s.mu);
    if (!s.shutting_down.load(std::memory_order_relaxed)) s.active = false;
  }
}

// Context visible to worker_main's outer exception handler. Only the worker
// thread ever reads or writes these fields.
struct ChildContext {
  pid_t pid = -1;    // -1 once child reaped by us or wait ownership ended
  int read_fd = -1;  // -1 once pipe read fd closed
};

void run_helper_process(DialogState& s, const DialogOptions& options,
                        ChildContext& ctx, FileDialogResult& out) {
  std::string helper = find_helper("zenity");
  HelperKind kind = HelperKind::kZenity;
  if (helper.empty()) {
    helper = find_helper("kdialog");
    kind = HelperKind::kKDialog;
  }
  if (helper.empty()) {
    out.error = "No system file dialog helper found (install zenity or kdialog)";
    return;
  }

  // All string/vector allocations for exec complete before fork so child
  // uses only prebuilt buffers and async-signal-safe calls.
  std::vector<std::string> arg_strings = build_argv_strings(kind, options);
  std::vector<char*> argv;
  argv.reserve(arg_strings.size() + 1);
  for (auto& str : arg_strings) argv.push_back(str.data());
  argv.push_back(nullptr);

  int pipe_fds[2];
#if defined(__FreeBSD__) || defined(__FreeBSD_kernel__) ||                   \
    defined(__linux__) || defined(__OpenBSD__) || defined(__NetBSD__) ||      \
    defined(__DragonFly__)
  if (pipe2(pipe_fds, O_CLOEXEC) != 0) {
    out.error = "Could not create dialog pipe";
    return;
  }
#else
  if (pipe(pipe_fds) != 0 ||
      fcntl(pipe_fds[0], F_SETFD, FD_CLOEXEC) != 0 ||
      fcntl(pipe_fds[1], F_SETFD, FD_CLOEXEC) != 0) {
    close(pipe_fds[0]);
    close(pipe_fds[1]);
    out.error = "Could not create dialog pipe";
    return;
  }
#endif
  ctx.read_fd = pipe_fds[0];

  const pid_t pid = fork();
  if (pid < 0) {
    close(ctx.read_fd);
    ctx.read_fd = -1;
    out.error = "Could not fork file dialog process";
    return;
  }
  if (pid == 0) {
    // Child: async-signal-safe calls only before exec. Handle pipe fds on 0
    // or 1 and ensure fd 1 never retains FD_CLOEXEC into exec.
    if (pipe_fds[1] != STDOUT_FILENO) {
      close(pipe_fds[0]);
      if (dup2(pipe_fds[1], STDOUT_FILENO) < 0) _exit(127);
      close(pipe_fds[1]);
    } else {
      close(pipe_fds[0]);
      if (fcntl(STDOUT_FILENO, F_SETFD, 0) < 0) _exit(127);
    }
    const int devnull = open("/dev/null", O_RDONLY);
    if (devnull >= 0) {
      if (devnull != STDIN_FILENO) {
        dup2(devnull, STDIN_FILENO);
        close(devnull);
      }
    }
    execv(helper.c_str(), argv.data());
    _exit(127);
  }

  close(pipe_fds[1]);
  ctx.pid = pid;

  const int cur_flags = fcntl(ctx.read_fd, F_GETFL, 0);
  bool read_failed =
      (cur_flags < 0 || fcntl(ctx.read_fd, F_SETFL, cur_flags | O_NONBLOCK) != 0);

  std::string output;
  char buf[4096];
  bool overflow = false;
  bool eof = false;
  bool reaped = false;
  bool kill_sent = false;
  int wait_err = 0;
  int status = 0;
  int64_t shutdown_deadline = -1;

  while (true) {
    const bool stopping = s.shutting_down.load(std::memory_order_relaxed);
    if (stopping && shutdown_deadline < 0) shutdown_deadline = now_ms() + 1000;

    // Non-blocking reap of OUR child (EINTR retried). Clear ctx.pid before
    // any later code on reaping or terminal wait error (e.g. ECHILD when host
    // reaped) so neither loop nor outer catch ever signals that PID again.
    if (!reaped && wait_err == 0) {
      int st = 0;
      pid_t w;
      do {
        w = waitpid(pid, &st, WNOHANG);
      } while (w < 0 && errno == EINTR);
      if (w == pid) {
        reaped = true;
        status = st;
        ctx.pid = -1;
      } else if (w < 0) {
        wait_err = errno;
        ctx.pid = -1;
      }
    }

    // Only signal while we still own an unreaped child and have had no
    // terminal wait error. With default SIGCHLD handling an unreaped exited
    // child is a zombie, so its PID cannot be reused for another process.
    if (!reaped && !kill_sent && wait_err == 0 && (stopping || read_failed)) {
      kill(pid, SIGKILL);
      kill_sent = true;
    }

    // Bounded non-blocking drain pass; discard bytes past cap so helpers
    // never block on a full pipe. Once child is reaped we finish after this
    // final drain pass even if a descendant still holds the pipe open.
    if (!eof && !read_failed) {
      for (int pass = 0; pass < kDrainChunksPerPass; ++pass) {
        if (s.shutting_down.load(std::memory_order_relaxed)) break;
        const ssize_t n = read(ctx.read_fd, buf, sizeof(buf));
        if (n > 0) {
          const size_t room = output.size() < kMaxOutputBytes
                                  ? kMaxOutputBytes - output.size()
                                  : 0;
          const size_t got = static_cast<size_t>(n);
          if (got > room) overflow = true;
          output.append(buf, got < room ? got : room);
          continue;
        }
        if (n == 0) {
          eof = true;
          break;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        read_failed = true;
        break;
      }
    }

    if (stopping) {
      if (reaped || wait_err != 0 || now_ms() >= shutdown_deadline) break;
    } else if (wait_err != 0 || reaped) {
      break;
    }

    if (!eof && !read_failed) {
      struct pollfd pfd {
        ctx.read_fd, POLLIN, 0
      };
      int pr;
      do {
        pr = poll(&pfd, 1, stopping ? 20 : 50);
      } while (pr < 0 && errno == EINTR);
      if (pr < 0 || (pr > 0 && (pfd.revents & POLLNVAL) != 0)) {
        // Stop polling a broken/closed descriptor (prevents POLLNVAL spin).
        read_failed = true;
      }
    } else {
      std::this_thread::sleep_for(
          std::chrono::milliseconds(stopping ? 5 : 10));
    }
  }

  if (ctx.read_fd >= 0) {
    close(ctx.read_fd);
    ctx.read_fd = -1;
  }
  if (s.shutting_down.load(std::memory_order_relaxed)) return;

  if (wait_err != 0) {
    out.error = "Could not wait for file dialog helper (error " +
                std::to_string(wait_err) + ")";
  } else if (reaped && WIFEXITED(status)) {
    const int code = WEXITSTATUS(status);
    if (code == 0) {
      if (read_failed) {
        out.error = "Error reading file dialog helper output";
      } else if (overflow) {
        out.error = "File dialog path output exceeded the 64 KiB limit";
      } else {
        // Strip only the helper's single framing LF; preserve legal filename
        // bytes such as a trailing CR or extra trailing LF.
        if (!output.empty() && output.back() == '\n') output.pop_back();
        if (output.empty())
          out.error = "File dialog helper returned an empty path";
        else
          out.path = std::move(output);
      }
    } else if (code == 1) {
      // Both zenity and kdialog exit with 1 on user cancellation.
    } else if (code == 127) {
      out.error = "System file dialog helper could not be executed";
    } else {
      out.error =
          "File dialog helper failed (exit code " + std::to_string(code) + ")";
    }
  } else if (WIFSIGNALED(status)) {
    out.error = "File dialog helper terminated by signal " +
                std::to_string(WTERMSIG(status));
  } else {
    out.error = "File dialog helper stopped unexpectedly";
  }
}

void worker_main(DialogState& s, std::shared_ptr<JobData> data,
                 std::shared_ptr<const DialogOptions> options) {
  // Startup gate: launcher holds s.mu until s.worker assignment completes,
  // so worker never forks a helper before s.worker is published for join.
  {
    std::lock_guard<std::mutex> lock(s.mu);
    if (s.shutting_down.load(std::memory_order_relaxed)) return;
  }

  ChildContext ctx;
  try {
    FileDialogResult result;
    run_helper_process(s, *options, ctx, result);
    if (s.shutting_down.load(std::memory_order_relaxed)) return;
    if (options->kind == DialogKind::kSave && !result.path.empty()) {
      const std::string chosen = result.path;
      const std::string final_path = file_dialog_detail::apply_default_extension(
          chosen, options->default_extension);
      bool exists = false;
      if (!final_path.empty()) {
        struct stat st {};
        exists = ::stat(final_path.c_str(), &st) == 0;
      }
      result.path = final_path;
      result.overwrite_unprompted = file_dialog_detail::overwrite_unprompted(
          chosen, final_path, true, exists);
    }
    post_completion(s, data, std::move(result));
  } catch (...) {
    // Outer noexcept boundary: never let bad_alloc escape a std::thread entry.
    if (ctx.read_fd >= 0) close(ctx.read_fd);
    if (ctx.pid > 0) {
      kill(ctx.pid, SIGKILL);
      int st = 0;
      while (waitpid(ctx.pid, &st, 0) < 0 && errno == EINTR) {
      }
      ctx.pid = -1;
    }
    try {
      FileDialogResult err;
      err.error = "File dialog helper failed unexpectedly";
      post_completion(s, data, std::move(err));
    } catch (...) {
    }
  }
}

void launch_dialog(DialogOptions request,
                   std::function<void(FileDialogResult)> callback) {
  DialogState& s = state();

  std::shared_ptr<JobData> data;
  std::shared_ptr<const DialogOptions> opts_copy;
  try {
    data = std::make_shared<JobData>();
    data->callback = std::move(callback);
    opts_copy = std::make_shared<DialogOptions>(std::move(request));
  } catch (...) {
    return;
  }

  // Reserve slot; join and collect any leftover uncollected worker thread
  // (possible only if a prior completion post failed to queue) so we never
  // assign a new std::thread over a joinable one.
  for (;;) {
    std::thread stale;
    std::string err;
    {
      std::lock_guard<std::mutex> lock(s.mu);
      if (s.shutting_down.load(std::memory_order_relaxed)) {
        err = "Application is shutting down";
      } else if (s.active) {
        err = "A file dialog is already open";
      } else if (s.worker.joinable()) {
        stale = std::move(s.worker);
      } else {
        s.active = true;
        break;
      }
    }
    if (!stale.joinable()) {
      post_result(std::move(data->callback), err);
      return;
    }
    stale.join();
  }

  try {
    // Hold s.mu across thread creation so worker's startup gate cannot pass
    // before s.worker is assigned.
    std::lock_guard<std::mutex> lock(s.mu);
    s.worker = std::thread(worker_main, std::ref(s), data, opts_copy);
  } catch (...) {
    {
      std::lock_guard<std::mutex> lock(s.mu);
      s.active = false;
    }
    post_result(std::move(data->callback),
                "Could not start file dialog worker thread");
  }
}

}  // namespace

void show_open_file_dialog(const OpenFileDialogOptions& options,
                           std::function<void(FileDialogResult)> callback) {
  try {
    DialogOptions request;
    request.kind = DialogKind::kOpen;
    request.title = options.title;
    request.initial_directory = options.initial_directory;
    request.initial_file = options.initial_file;
    request.filters = options.filters;
    launch_dialog(std::move(request), std::move(callback));
  } catch (...) {
  }
}

void show_save_file_dialog(const SaveFileDialogOptions& options,
                           std::function<void(FileDialogResult)> callback) {
  try {
    DialogOptions request;
    request.kind = DialogKind::kSave;
    request.title = options.title;
    request.initial_directory = options.initial_directory;
    request.initial_file = options.initial_file;
    request.filters = options.filters;
    request.default_extension = options.default_extension;
    launch_dialog(std::move(request), std::move(callback));
  } catch (...) {
  }
}

}  // namespace kumiko
