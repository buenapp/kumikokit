#pragma once

// Internal bridge between platform backends and Widget/RootView for
// asynchronous drop reads. A backend freezes the current drag target with
// release() at drop time and later delivers data, failure or a discard to
// the same target without disturbing newer drags.

#include <cstdint>

#include "kumikokit/drop.h"

namespace kumiko {

class WindowDelegate;

namespace detail {

struct DropHostHooks {
  void* context = nullptr;
  uint64_t (*release)(void* context, DropKind* kind_out) = nullptr;
  bool (*deliver)(void* context, uint64_t token, const DropEvent& event) =
      nullptr;
  void (*fail)(void* context, uint64_t token) = nullptr;
  void (*discard)(void* context, uint64_t token) = nullptr;
};

bool drop_host_for(WindowDelegate* delegate, DropHostHooks* out);
void register_drop_host(WindowDelegate* delegate, DropHostHooks hooks);
void unregister_drop_host(WindowDelegate* delegate, void* context);

}  // namespace detail
}  // namespace kumiko
