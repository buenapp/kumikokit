#include "unix_loop.h"

#include <sys/epoll.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>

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

int run_unix_loop(UnixLoopHandlers& handlers) {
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

  epoll_event events[16];
  int result = 0;

  struct ExtraWatch {
    bool read = false;
    bool write = false;
  };
  std::map<int, ExtraWatch> active_extra;
  handlers.forget_extra_fd = [&](int fd) {
    active_extra.erase(fd);
    if (epoll_ctl(epfd, EPOLL_CTL_DEL, fd, nullptr) != 0 &&
        errno != ENOENT && errno != EBADF) {
      // The descriptor is being forgotten before it closes; a missing
      // registration is fine, other failures surface on the next pass.
    }
  };

  // Flush work queued before the loop came up.
  detail::loop_core().run_pending();

  while (true) {
    handlers.drain_platform();
    if (handlers.quit_requested()) break;

    bool extra_error = false;
    if (handlers.collect_extra_fds) {
      std::vector<UnixLoopFdWatch> desired;
      handlers.collect_extra_fds(desired);
      std::map<int, ExtraWatch> next;
      for (const UnixLoopFdWatch& watch : desired) {
        if (watch.fd < 0 || watch.fd == handlers.platform_fd ||
            watch.fd == wake.read_fd() || (!watch.read && !watch.write))
          continue;
        ExtraWatch& entry = next[watch.fd];
        entry.read = entry.read || watch.read;
        entry.write = entry.write || watch.write;
      }
      for (const auto& [fd, old] : active_extra) {
        const auto it = next.find(fd);
        if (it == next.end()) {
          if (epoll_ctl(epfd, EPOLL_CTL_DEL, fd, nullptr) != 0 &&
              errno != ENOENT && errno != EBADF)
            extra_error = true;
        } else if (it->second.read != old.read ||
                   it->second.write != old.write) {
          epoll_event ev{};
          uint32_t mask = 0;
          if (it->second.read) mask |= EPOLLIN;
          if (it->second.write) mask |= EPOLLOUT;
          ev.events = mask;
          ev.data.fd = fd;
          if (epoll_ctl(epfd, EPOLL_CTL_MOD, fd, &ev) != 0 && errno != ENOENT)
            extra_error = true;
        }
      }
      for (const auto& [fd, current] : next) {
        if (active_extra.find(fd) != active_extra.end()) continue;
        epoll_event ev{};
        uint32_t mask = 0;
        if (current.read) mask |= EPOLLIN;
        if (current.write) mask |= EPOLLOUT;
        ev.events = mask;
        ev.data.fd = fd;
        if (epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev) != 0) extra_error = true;
      }
      active_extra = std::move(next);
    }
    if (extra_error) {
      result = 1;
      break;
    }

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

    const int n = epoll_wait(epfd, events, 16, timeout);
    if (n < 0) {
      if (errno == EINTR) continue;
      result = 1;
      break;
    }
    std::map<int, ExtraWatch> ready_extra;
    for (int i = 0; i < n; ++i) {
      if (events[i].data.fd == wake.read_fd()) {
        wake.drain();
        detail::loop_core().run_pending();
      } else if (active_extra.find(events[i].data.fd) != active_extra.end()) {
        uint32_t evs = events[i].events;
        if (evs & (EPOLLIN | EPOLLHUP | EPOLLERR))
          ready_extra[events[i].data.fd].read = true;
        if (evs & EPOLLOUT) ready_extra[events[i].data.fd].write = true;
      }
      // Platform readiness is served by the drain at the top of the loop.
    }
    if (handlers.extra_fd_ready) {
      for (const auto& [fd, ready] : ready_extra) {
        if (active_extra.find(fd) == active_extra.end()) continue;
        handlers.extra_fd_ready(fd, ready.read, ready.write);
      }
    }
    // The deadline is absolute, so a busy event stream cannot starve the
    // timer the way a per-wait timeout would.
    if (deadline && Clock::now() >= *deadline) {
      timer_changed = true;
      detail::loop_core().run_due_timers(Clock::now());
    }
  }

  handlers.forget_extra_fd = {};
  detail::install_loop_hooks({});
  wake.close();
  close(epfd);
  return result;
}

}  // namespace kumiko::unix
