// Process-global LoopCore backing the public kumiko::set_timer /
// cancel_timer / post_to_ui. The active platform backend binds its native
// loop primitive via install_loop_hooks() when its event loop comes up.

#include "loop_core.h"

#include "kumikokit/app.h"

namespace kumiko {

namespace detail {

core::LoopCore& loop_core() {
  // Process-lifetime singleton: background threads (e.g. file-dialog helper
  // workers) can call post_to_ui() during process exit after static
  // destructors would otherwise have run. Never destroying it keeps the
  // queue mutex and hooks_ memory valid; the OS reclaims it at process end.
  static core::LoopCore* core = new core::LoopCore();
  return *core;
}

// Called by platform backends once their loop infrastructure exists.
void install_loop_hooks(const core::LoopCore::Hooks& hooks) {
  loop_core().set_hooks(hooks);
}

size_t pump_loop_for_test(std::chrono::steady_clock::time_point now) {
  core::LoopCore& core = loop_core();
  return core.run_pending() + core.run_due_timers(now);
}

}  // namespace detail

TimerId set_timer(std::chrono::milliseconds delay, std::function<void()> cb,
                  bool repeat) {
  return detail::loop_core().set_timer(delay, std::move(cb), repeat);
}

void cancel_timer(TimerId id) { detail::loop_core().cancel_timer(id); }

void post_to_ui(std::function<void()> fn) {
  detail::loop_core().post(std::move(fn));
}

}  // namespace kumiko
