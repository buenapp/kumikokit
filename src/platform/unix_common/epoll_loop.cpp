#include "unix_loop.h"

#include <sys/epoll.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdint>
#include <optional>

#include "../../core/app_loop.h"
#include "kumikokit/app.h"

namespace kumiko::unix {

namespace {

using Clock = std::chrono::steady_clock;

WakePipe& wake_pipe() {
  static WakePipe pipe;
  return pipe;
}

bool watch_readable(int epfd, int fd, uint32_t extra) {
  epoll_event ev{};
  ev.events = EPOLLIN | extra;
  ev.data.fd = fd;
  return epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev) == 0;
}

}  // namespace

void wake_loop() { wake_pipe().wake(); }

bool wait_readable(int fd, int other_fd, Clock::time_point deadline) {
  const int epfd = epoll_create1(EPOLL_CLOEXEC);
  if (epfd < 0) return false;
  int n = -1;
  if (watch_readable(epfd, fd, 0) &&
      (other_fd < 0 || watch_readable(epfd, other_fd, 0))) {
    epoll_event event;
    do {
      const auto left = std::chrono::ceil<std::chrono::milliseconds>(
          deadline - Clock::now());
      n = epoll_wait(epfd, &event, 1,
                     static_cast<int>(
                         std::clamp<int64_t>(left.count(), 0, INT_MAX)));
    } while (n < 0 && errno == EINTR);
  }
  close(epfd);
  return n > 0;
}

int run_unix_loop(const UnixLoopHandlers& handlers) {
  const int epfd = epoll_create1(EPOLL_CLOEXEC);
  if (epfd < 0) return 1;
  WakePipe& wake = wake_pipe();
  if (!wake.open() || !watch_readable(epfd, handlers.platform_fd, 0) ||
      !watch_readable(epfd, wake.read_fd(), EPOLLET)) {
    wake.close();
    close(epfd);
    return 1;
  }

  // LoopCore reports that the nearest deadline changed; the deadline itself
  // is computed just before the wait, so time spent in callbacks between
  // the two does not postpone it.
  bool timer_changed = true;
  std::optional<Clock::time_point> deadline;
  detail::install_loop_hooks({
      .arm_timer =
          [&timer_changed](std::optional<std::chrono::milliseconds>) {
            timer_changed = true;
          },
      .wake = [] { wake_loop(); },
  });

  epoll_event events[8];
  int result = 0;

  // Flush work queued before the loop came up.
  detail::loop_core().run_pending();

  while (true) {
    handlers.drain_platform();
    if (handlers.quit_requested()) break;

    const auto now = Clock::now();
    if (timer_changed) {
      timer_changed = false;
      deadline.reset();
      if (const auto delay = detail::loop_core().next_timer_delay(now)) {
        // A deadline that is already due still waits one millisecond so
        // the loop cannot spin.
        deadline = now + std::max(*delay, std::chrono::milliseconds(1));
      }
    }

    int timeout = -1;
    if (deadline) {
      // Round up so the wait cannot return early and spin through the
      // final millisecond.
      const auto remaining =
          std::chrono::ceil<std::chrono::milliseconds>(*deadline - now);
      timeout = static_cast<int>(
          std::clamp<int64_t>(remaining.count(), 0, INT_MAX));
    }

    const int n = epoll_wait(epfd, events, 8, timeout);
    if (n < 0) {
      if (errno == EINTR) continue;
      result = 1;
      break;
    }
    for (int i = 0; i < n; ++i) {
      if (events[i].data.fd == wake.read_fd()) {
        wake.drain();
        detail::loop_core().run_pending();
      }
      // Platform readiness is served by the drain at the top of the loop.
    }
    // The deadline is absolute, so a busy event stream cannot starve the
    // timer the way a per-wait timeout would.
    if (deadline && Clock::now() >= *deadline) {
      timer_changed = true;
      detail::loop_core().run_due_timers(Clock::now());
    }
  }

  detail::install_loop_hooks({});
  wake.close();
  close(epfd);
  return result;
}

}  // namespace kumiko::unix
