#pragma once

// Internal test hook for the Haiku backend. Not installed with the public
// headers.

#include <Message.h>
#include <View.h>

namespace kumiko::detail {

// Feeds a dropped message and its screen point into the same handler as
// BView::MessageReceived (WasDropped cannot be set from outside). The caller
// holds the view's BWindow lock.
bool haiku_drop_message_for_test(BView* view, const BMessage* message,
                                 BPoint screen_point);

// Feeds a mouse-moved call with the dragged message into the same handler as
// the window thread. The caller holds the view's BWindow lock.
void haiku_mouse_moved_for_test(BView* view, BPoint where, uint32 transit,
                                const BMessage* drag_message);

}  // namespace kumiko::detail
