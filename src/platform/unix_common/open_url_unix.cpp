// Unix (X11/Wayland) link opening through xdg-open. PATH is searched before
// fork; the child execs the prebuilt helper and link directly. A detached
// helper thread blocks in waitpid so the UI thread never waits, rejoins
// through a one-shot UI timer after a few seconds, and app exit never joins
// the waiter or kills a long-lived xdg-open.

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "../../core/open_url_internal.h"
#include "kumikokit/app.h"

#if defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__) || \
    defined(__DragonFly__)
#define KK_OPEN_URL_CLOSEFROM 1
#endif
#if defined(__linux__) && defined(SYS_close_range)
#define KK_OPEN_URL_CLOSE_RANGE 1
#endif

namespace kumiko::platform {
namespace {

constexpr auto kSuccessDeadline = std::chrono::seconds(3);
#if !defined(KK_OPEN_URL_CLOSEFROM)
constexpr long kFallbackMaxFd = 65536;
#endif

struct OpenJob {
  std::mutex mutex;
  bool completed = false;
  std::function<void(std::string)> callback;

  bool is_completed() {
    std::lock_guard<std::mutex> lock(mutex);
    return completed;
  }

  void finish(std::string error) {
    std::function<void(std::string)> cb;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (completed) return;
      completed = true;
      cb = std::move(callback);
    }
    detail::complete_open_url(std::move(cb), std::move(error));
  }
};

std::string find_xdg_open() {
  const char* path_env = std::getenv("PATH");
  if (!path_env) return {};
  const std::string path(path_env);
  size_t start = 0;
  while (true) {
    const size_t end = path.find(':', start);
    std::string dir = path.substr(
        start, end == std::string::npos ? std::string::npos : end - start);
    if (dir.empty()) dir = ".";
    const std::string candidate = dir + "/xdg-open";
    if (access(candidate.c_str(), X_OK) == 0) return candidate;
    if (end == std::string::npos) break;
    start = end + 1;
  }
  return {};
}

void run_opener(const std::string& url, const std::shared_ptr<OpenJob>& job) {
  if (detail::open_url_shutting_down()) return;
  const std::string helper = find_xdg_open();
  if (helper.empty()) {
    job->finish("No xdg-open found on PATH");
    return;
  }

  std::string arg0 = "xdg-open";
  std::string arg1 = url;
  char* argv[] = {arg0.data(), arg1.data(), nullptr};

#if !defined(KK_OPEN_URL_CLOSEFROM)
  long max_fd = kFallbackMaxFd;
  struct rlimit limit {};
  if (getrlimit(RLIMIT_NOFILE, &limit) == 0 &&
      limit.rlim_cur != RLIM_INFINITY &&
      limit.rlim_cur < static_cast<rlim_t>(max_fd)) {
    max_fd = static_cast<long>(limit.rlim_cur);
  }
#endif

  const pid_t pid = fork();
  if (pid < 0) {
    job->finish("Could not start xdg-open (error " +
                std::to_string(static_cast<int>(errno)) + ")");
    return;
  }
  if (pid == 0) {
    // Async-signal-safe calls only between fork and exec.
#if defined(KK_OPEN_URL_CLOSEFROM)
    closefrom(3);
#elif defined(KK_OPEN_URL_CLOSE_RANGE)
    if (syscall(SYS_close_range, 3U, ~0U, 0U) != 0) {
      for (long fd = 3; fd < max_fd; ++fd) close(static_cast<int>(fd));
    }
#else
    for (long fd = 3; fd < max_fd; ++fd) close(static_cast<int>(fd));
#endif
    const int devnull = open("/dev/null", O_RDONLY);
    if (devnull < 0) _exit(127);
    if (devnull != STDIN_FILENO) {
      if (dup2(devnull, STDIN_FILENO) < 0) _exit(127);
      close(devnull);
    }
    execv(helper.c_str(), argv);
    _exit(127);
  }

  try {
    kumiko::post_to_ui([job] {
      if (job->is_completed() || detail::open_url_shutting_down()) return;
      kumiko::set_timer(kSuccessDeadline, [job] { job->finish(""); });
    });
  } catch (...) {
    // If the timer cannot be queued, waitpid still delivers the result.
  }

  int status = 0;
  pid_t waited = 0;
  int wait_error = 0;
  do {
    waited = waitpid(pid, &status, 0);
  } while (waited < 0 && errno == EINTR);
  if (waited < 0) wait_error = errno;

  if (waited == pid) {
    if (WIFEXITED(status)) {
      const int code = WEXITSTATUS(status);
      if (code == 0) {
        job->finish("");
      } else if (code == 127) {
        job->finish("Could not execute xdg-open");
      } else {
        job->finish("xdg-open failed (exit code " + std::to_string(code) + ")");
      }
    } else if (WIFSIGNALED(status)) {
      job->finish("xdg-open terminated by signal " +
                  std::to_string(WTERMSIG(status)));
    } else {
      job->finish("xdg-open ended unexpectedly");
    }
  } else if (waited < 0 && wait_error == ECHILD) {
    // SIGCHLD ignored or host already reaped the child: not a link failure.
    job->finish("");
  } else {
    job->finish("Could not wait for xdg-open (error " +
                std::to_string(wait_error) + ")");
  }
}

void opener_thread(std::string url, std::shared_ptr<OpenJob> job) noexcept {
  try {
    run_opener(url, job);
  } catch (...) {
    if (job) job->finish("Could not open URL");
  }
}

}  // namespace

void open_url_platform(const std::string& url,
                       std::function<void(std::string)> callback) {
  if (detail::open_url_shutting_down()) return;
  std::shared_ptr<OpenJob> job;
  try {
    job = std::make_shared<OpenJob>();
    job->callback = std::move(callback);
  } catch (...) {
    detail::complete_open_url(std::move(callback),
                              "Could not start URL opener thread");
    return;
  }
  try {
    std::thread(opener_thread, url, job).detach();
  } catch (...) {
    job->finish("Could not start URL opener thread");
  }
}

}  // namespace kumiko::platform
