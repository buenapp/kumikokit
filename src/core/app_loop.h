#pragma once

// Internal: platform backends bind the process-global LoopCore to their
// native loop primitive through these.

#include "loop_core.h"

namespace kumiko::detail {

core::LoopCore& loop_core();
void install_loop_hooks(const core::LoopCore::Hooks& hooks);

}  // namespace kumiko::detail
