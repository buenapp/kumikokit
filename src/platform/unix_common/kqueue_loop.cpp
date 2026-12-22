#include "unix_loop.h"

#include <sys/event.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <optional>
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

int run_unix_loop(const UnixLoopHandlers& handlers) {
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
  changes.reserve(4);
  EV_SET(&changes.emplace_back(), handlers.platform_fd, EVFILT_READ, EV_ADD, 0,
         0, nullptr);
  EV_SET(&changes.emplace_back(), wake.read_fd(), EVFILT_READ,
         EV_ADD | EV_CLEAR, 0, 0, nullptr);

  struct kevent events[8];
  int result = 0;

  // Flush work queued before the loop came up.
  detail::loop_core().run_pending();

  while (true) {
    handlers.drain_platform();
    if (handlers.quit_requested()) break;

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
                         events, 8, nullptr);
    changes.clear();
    if (n < 0) {
      if (errno == EINTR) continue;
      result = 1;
      break;
    }
    bool rejected = false;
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
      }
      // Platform readiness is served by the drain at the top of the loop.
    }
    if (rejected) {
      result = 1;
      break;
    }
  }

  detail::install_loop_hooks({});
  wake.close();
  close(kq);
  return result;
}

}  // namespace kumiko::unix
