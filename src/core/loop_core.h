#pragma once

// Platform-agnostic scheduler behind kumiko::set_timer / cancel_timer /
// post_to_ui. The core owns the timer heap and the posted-task queue; the
// active platform backend registers Hooks that bind it to the native loop
// primitive (EVFILT_TIMER on kqueue, WM_TIMER, CFRunLoopTimer,
// BMessageRunner). Everything here is headless-testable: deadlines are
// evaluated against a caller-supplied `now`.

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace kumiko::core {

class LoopCore {
 public:
  using Clock = std::chrono::steady_clock;
  using Milliseconds = std::chrono::milliseconds;
  using Fn = std::function<void()>;

  struct Hooks {
    // Re-arm the platform timer primitive to fire in `delay`, or disarm it
    // when nullopt. Invoked on the UI thread when the nearest deadline
    // changes (and once when hooks are installed).
    std::function<void(std::optional<Milliseconds>)> arm_timer;
    // Wake the UI loop so run_pending() executes. Must be thread-safe.
    std::function<void()> wake;
  };

  // UI thread. Installing hooks re-arms the platform timer for work that was
  // scheduled before the backend loop came up.
  void set_hooks(const Hooks& hooks);

  // UI thread (the platform re-arm is bound to the UI thread's loop).
  // `delay` is the first fire; when repeat is set it is also the period.
  // Returns an id for cancel_timer().
  uint64_t set_timer(Milliseconds delay, Fn fn, bool repeat);
  // UI thread. Cancelling an id that already ran or was cancelled is a
  // no-op; a one-shot id is gone while its callback runs, and a repeating
  // timer may cancel itself from its own callback.
  void cancel_timer(uint64_t id);

  // Any thread. fn runs on the UI thread during run_pending(). Either queues
  // fn or throws without queueing it.
  void post(Fn fn);

  // UI thread. Runs and clears the posted queue; returns the count run.
  size_t run_pending();
  // UI thread. Runs one-shot timers due by `now` and reschedules repeating
  // ones (missed beats are skipped, never burst); returns the count run.
  // One-shots leave before their callback, repeating timers count again
  // after it, and a timer never runs inside its own callback. Each collected
  // timer is checked again before it runs.
  size_t run_due_timers(Clock::time_point now);
  // Any thread. Delay from `now` to the nearest deadline, if any. A timer
  // whose callback is running is left out until the callback ends.
  std::optional<Milliseconds> next_timer_delay(Clock::time_point now) const;

 private:
  struct TimerEntry {
    uint64_t id;
    Clock::time_point deadline;
    Milliseconds period{};  // zero = one-shot
    Fn fn;
    bool cancelled = false;
    bool running = false;
  };

  // Recomputes the nearest deadline and notifies hooks_.arm_timer.
  void rearm();
  // Caller must hold mutex_.
  std::optional<Milliseconds> next_delay_locked(Clock::time_point now) const;

  // Hooks are copied out under mutex_ and invoked without it, so a hook may
  // reenter the core (e.g. a timer callback calling set_timer).
  mutable std::mutex mutex_;
  Hooks hooks_;
  std::map<uint64_t, std::shared_ptr<TimerEntry>> timers_;
  uint64_t next_id_ = 1;
  std::vector<Fn> posted_;
};

}  // namespace kumiko::core
