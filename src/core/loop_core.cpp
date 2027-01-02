#include "loop_core.h"

#include <algorithm>

namespace kumiko::core {

void LoopCore::set_hooks(const Hooks& hooks) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    hooks_ = hooks;
  }
  rearm();
}

uint64_t LoopCore::set_timer(Milliseconds delay, Fn fn, bool repeat) {
  uint64_t id;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto entry = std::make_shared<TimerEntry>();
    entry->id = next_id_++;
    entry->deadline = Clock::now() + delay;
    // A zero period means one-shot, so the shortest repeat is 1 ms.
    entry->period =
        repeat ? std::max(delay, Milliseconds(1)) : Milliseconds::zero();
    entry->fn = std::move(fn);
    id = entry->id;
    timers_[id] = std::move(entry);
  }
  rearm();
  return id;
}

void LoopCore::cancel_timer(uint64_t id) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = timers_.find(id);
    if (it == timers_.end()) return;
    it->second->cancelled = true;
    timers_.erase(it);
  }
  rearm();
}

void LoopCore::post(Fn fn) {
  Fn wake;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    // Copy hook before pushing so any allocation throw happens before the
    // task is queued: post() throws only when the task was NOT queued.
    wake = hooks_.wake;
    posted_.push_back(std::move(fn));
  }
  try {
    if (wake) wake();
  } catch (...) {
    // The task is already queued; never let a wake error misreport that.
  }
}

size_t LoopCore::run_pending() {
  std::vector<Fn> fns;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    fns.swap(posted_);
  }
  for (Fn& fn : fns) fn();
  return fns.size();
}

size_t LoopCore::run_due_timers(Clock::time_point now) {
  struct Due {
    std::shared_ptr<TimerEntry> entry;
    Clock::time_point deadline;
  };
  std::vector<Due> due;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& [id, entry] : timers_)
      if (!entry->cancelled && !entry->running && entry->deadline <= now)
        due.push_back({entry, entry->deadline});
  }
  // Fire in deadline order, not registration order.
  std::sort(due.begin(), due.end(), [](const Due& a, const Due& b) {
    return a.deadline < b.deadline;
  });

  size_t ran = 0;
  for (const Due& item : due) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto it = timers_.find(item.entry->id);
      if (it == timers_.end() || it->second != item.entry ||
          item.entry->cancelled || item.entry->running ||
          item.entry->deadline != item.deadline ||
          item.entry->deadline > now)
        continue;
      if (item.entry->period > Milliseconds::zero()) {
        // Keep the rhythm; skip beats that fell behind instead of bursting.
        const auto beats =
            (now - item.entry->deadline) / item.entry->period + 1;
        item.entry->deadline += beats * item.entry->period;
      } else {
        timers_.erase(it);
      }
      item.entry->running = true;
    }
    const auto clear_running = [&] {
      std::lock_guard<std::mutex> lock(mutex_);
      item.entry->running = false;
    };
    try {
      item.entry->fn();
    } catch (...) {
      clear_running();
      throw;
    }
    clear_running();
    ++ran;
  }
  rearm();
  return ran;
}

std::optional<LoopCore::Milliseconds> LoopCore::next_timer_delay(
    Clock::time_point now) const {
  std::lock_guard<std::mutex> lock(mutex_);
  return next_delay_locked(now);
}

std::optional<LoopCore::Milliseconds> LoopCore::next_delay_locked(
    Clock::time_point now) const {
  std::optional<Clock::time_point> nearest;
  for (auto& [id, entry] : timers_) {
    if (entry->cancelled || entry->running) continue;
    if (!nearest || entry->deadline < *nearest) nearest = entry->deadline;
  }
  if (!nearest) return std::nullopt;
  if (*nearest <= now) return Milliseconds::zero();
  // Round up: truncating sub-millisecond remainders to 0 would arm a
  // platform timer with a zero delay and can lose the deadline.
  return std::chrono::ceil<Milliseconds>(*nearest - now);
}

void LoopCore::rearm() {
  decltype(Hooks::arm_timer) arm;
  std::optional<Milliseconds> next;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    arm = hooks_.arm_timer;
    next = next_delay_locked(Clock::now());
  }
  // Invoked without the lock: the kqueue hook reenters next_timer_delay().
  if (arm) arm(next);
}

}  // namespace kumiko::core
