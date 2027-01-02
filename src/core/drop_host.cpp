#include "core/drop_host.h"

#include <map>

#include "kumikokit/window.h"

namespace kumiko::detail {
namespace {

std::map<WindowDelegate*, DropHostHooks>& hosts() {
  static std::map<WindowDelegate*, DropHostHooks> map;
  return map;
}

}  // namespace

bool drop_host_for(WindowDelegate* delegate, DropHostHooks* out) {
  if (!delegate || !out) return false;
  const auto it = hosts().find(delegate);
  if (it == hosts().end()) return false;
  *out = it->second;
  return true;
}

void register_drop_host(WindowDelegate* delegate, DropHostHooks hooks) {
  if (!delegate) return;
  hosts()[delegate] = hooks;
}

void unregister_drop_host(WindowDelegate* delegate, void* context) {
  if (!delegate) return;
  const auto it = hosts().find(delegate);
  if (it != hosts().end() && (!context || it->second.context == context))
    hosts().erase(it);
}

}  // namespace kumiko::detail
