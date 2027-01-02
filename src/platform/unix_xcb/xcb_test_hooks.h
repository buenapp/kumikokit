#pragma once

// Internal test hooks for the XCB backend. Not installed with the public
// headers.

#include <cstdint>

namespace kumiko::detail {

// Number of successful late keymap rebuilds since connect or the last reset.
uint64_t xcb_keymap_rebuild_count_for_test();
void xcb_keymap_reset_rebuild_count_for_test();

// Make the next rebuild fail while constructing the keymap (1) or the state
// object (2). Zero disables the injection.
void xcb_keymap_fail_next_rebuild_for_test(int failure);

}  // namespace kumiko::detail
