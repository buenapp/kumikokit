#include "unix_loop.h"

#include <sys/event.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "../../core/app_loop.h"
#include "kumikokit/app.h"

namespace kumiko::unix {

namespace {

constexpr uintptr_t kTimerIdent = 1;

WakePipe& wake_pipe() {
  static WakePipe pipe;
  return pipe;
}

}  // namespace

void wake_loop() { wake_pipe().wake(); }

bool wait_readable(int fd, int other_fd,
                   std::chrono::steady_clock::time_point deadline) {
  const int kq = kqueue();
  if (kq < 0) return false;
  struct kevent changes[2];
  int count = 0;
  EV_SET(&changes[count++], fd, EVFILT_READ, EV_ADD, 0, 0, nullptr);
  if (other_fd >= 0)
    EV_SET(&changes[count++], other_fd, EVFILT_READ, EV_ADD, 0, 0, nullptr);

  int n = 0;
  struct kevent event;
  do {
    const auto left = std::max(
        std::chrono::nanoseconds::zero(),
        std::chrono::nanoseconds(deadline - std::chrono::steady_clock::now()));
    const auto seconds = std::chrono::floor<std::chrono::seconds>(left);
    timespec timeout{};
    timeout.tv_sec = static_cast<time_t>(seconds.count());
    timeout.tv_nsec = static_cast<long>((left - seconds).count());
    // An interrupted kevent() has already applied the changelist, and
    // adding a registered filter again is harmless.
    n = kevent(kq, changes, count, &event, 1, &timeout);
  } while (n < 0 && errno == EINTR);
  close(kq);
  return n > 0 && !(event.flags & EV_ERROR);
}

int run_unix_loop(UnixLoopHandlers& handlers) {
  const int kq = kqueue();
  if (kq < 0) return 1;
  WakePipe& wake = wake_pipe();
  if (!wake.open()) {
    close(kq);
    return 1;
  }

  // LoopCore reports that the nearest deadline changed; the delay itself is
  // computed when the timer is staged, so time spent in callbacks between
  // the two does not postpone it.
  bool timer_changed = true;
  bool timer_armed = false;
  detail::install_loop_hooks({
      .arm_timer =
          [&timer_changed](std::optional<std::chrono::milliseconds>) {
            timer_changed = true;
          },
      .wake = [] { wake_loop(); },
  });

  std::vector<struct kevent> changes;
  changes.reserve(16);
  EV_SET(&changes.emplace_back(), handlers.platform_fd, EVFILT_READ, EV_ADD, 0,
         0, nullptr);
  EV_SET(&changes.emplace_back(), wake.read_fd(), EVFILT_READ,
         EV_ADD | EV_CLEAR, 0, 0, nullptr);

  struct ExtraWatch {
    bool read = false;
    bool write = false;
  };
  std::map<int, ExtraWatch> active_extra;
  handlers.forget_extra_fd = [&](int fd) {
    active_extra.erase(fd);
    changes.erase(
        std::remove_if(changes.begin(), changes.end(),
                       [fd](const struct kevent& ev) {
                         return ev.filter != EVFILT_TIMER &&
                                static_cast<int>(ev.ident) == fd;
                       }),
        changes.end());
  };

  struct kevent events[16];
  int result = 0;

  // Flush work queued before the loop came up.
  detail::loop_core().run_pending();

  while (true) {
    handlers.drain_platform();
    if (handlers.quit_requested()) break;

    // Stage dynamic descriptor changes into the same kevent() wait.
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
        const bool want_read = it != next.end() && it->second.read;
        const bool want_write = it != next.end() && it->second.write;
        if (old.read && !want_read)
          EV_SET(&changes.emplace_back(), fd, EVFILT_READ, EV_DELETE, 0, 0,
                 nullptr);
        if (old.write && !want_write)
          EV_SET(&changes.emplace_back(), fd, EVFILT_WRITE, EV_DELETE, 0, 0,
                 nullptr);
      }
      for (const auto& [fd, current] : next) {
        const auto it = active_extra.find(fd);
        const bool old_read = it != active_extra.end() && it->second.read;
        const bool old_write = it != active_extra.end() && it->second.write;
        if (current.read && !old_read)
          EV_SET(&changes.emplace_back(), fd, EVFILT_READ, EV_ADD, 0, 0,
                 nullptr);
        if (current.write && !old_write)
          EV_SET(&changes.emplace_back(), fd, EVFILT_WRITE, EV_ADD, 0, 0,
                 nullptr);
      }
      active_extra = std::move(next);
    }

    if (timer_changed) {
      timer_changed = false;
      const auto delay = detail::loop_core().next_timer_delay(
          std::chrono::steady_clock::now());
      if (delay) {
        // EVFILT_TIMER with data 0 is not a reliable one-shot on all BSDs;
        // clamp to 1 ms when a deadline is due immediately.
        const auto ms = std::max<int64_t>(delay->count(), 1);
        EV_SET(&changes.emplace_back(), kTimerIdent, EVFILT_TIMER,
               EV_ADD | EV_ONESHOT, NOTE_MSECONDS, static_cast<intptr_t>(ms),
               nullptr);
        timer_armed = true;
      } else if (timer_armed) {
        EV_SET(&changes.emplace_back(), kTimerIdent, EVFILT_TIMER, EV_DELETE,
               0, 0, nullptr);
        timer_armed = false;
      }
    }

    const int n = kevent(kq, changes.data(), static_cast<int>(changes.size()),
                         events, 16, nullptr);
    changes.clear();
    if (n < 0) {
      if (errno == EINTR) continue;
      result = 1;
      break;
    }
    bool rejected = false;
    std::map<int, ExtraWatch> ready_extra;
    for (int i = 0; i < n; ++i) {
      const struct kevent& ev = events[i];
      if (ev.flags & EV_ERROR) {
        // Deleting a one-shot that has just fired reports ENOENT; any other
        // rejected change leaves the loop deaf to that source.
        if (ev.data != 0 && ev.data != ENOENT) rejected = true;
      } else if (ev.filter == EVFILT_TIMER) {
        timer_armed = false;
        timer_changed = true;
        detail::loop_core().run_due_timers(std::chrono::steady_clock::now());
      } else if (ev.filter == EVFILT_READ &&
                 static_cast<int>(ev.ident) == wake.read_fd()) {
        wake.drain();
        detail::loop_core().run_pending();
      } else if (ev.filter == EVFILT_READ || ev.filter == EVFILT_WRITE) {
        const int fd = static_cast<int>(ev.ident);
        if (active_extra.find(fd) != active_extra.end()) {
          if (ev.filter == EVFILT_READ)
            ready_extra[fd].read = true;
          else
            ready_extra[fd].write = true;
        }
      }
      // Platform readiness is served by the drain at the top of the loop.
    }
    if (rejected) {
      result = 1;
      break;
    }
    if (handlers.extra_fd_ready) {
      for (const auto& [fd, ready] : ready_extra) {
        if (active_extra.find(fd) == active_extra.end()) continue;
        handlers.extra_fd_ready(fd, ready.read, ready.write);
      }
    }
  }

  handlers.forget_extra_fd = {};
  detail::install_loop_hooks({});
  wake.close();
  close(kq);
  return result;
}

}  // namespace kumiko::unix
