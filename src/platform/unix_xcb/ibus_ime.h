#pragma once

#include <cstdint>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "kumikokit/events.h"
#include "platform/unix_common/unix_loop.h"

namespace kumiko::platform::ibus {

// One key event offered to the input method. `keyval` is the X keysym,
// `keycode` is the evdev keycode (X keycode - 8), and `state` is the X modifier
// mask plus IBus's release bit. If the input method does not handle it, the
// backend delivers `event` followed by `text` as Char events. Drop a committed
// exact space only when this key was a suppressed Space repeat pressed
// outside a composition and no preedit updated while it was in flight.
struct KeyRequest {
  uintptr_t window = 0;
  uint32_t keyval = 0;
  uint32_t keycode = 0;
  uint32_t state = 0;
  KeyEvent event;
  std::string text;
  bool drop_space_repeat = false;
  bool ime_touched = false;
};

// Event-driven IBus client for the XCB backend.
class Ime {
 public:
  using KeyHandler = std::function<void(uintptr_t window, const KeyEvent& event,
                                        std::string_view text)>;
  // mode is IBUS_ENGINE_PREEDIT_CLEAR (0) or COMMIT (1); preedit without a
  // mode counts as 0.
  using PreeditHandler =
      std::function<void(bool visible, std::string_view text, size_t caret_byte,
                         uint32_t mode)>;
  using CommitHandler = std::function<void(std::string_view text)>;
  using ForwardHandler =
      std::function<void(uint32_t keyval, uint32_t keycode, uint32_t state,
                         bool repeat)>;
  using KeyAllowedHandler = std::function<bool()>;

  Ime();
  ~Ime();
  Ime(const Ime&) = delete;
  Ime& operator=(const Ime&) = delete;

  void set_handlers(KeyHandler key, PreeditHandler preedit,
                    CommitHandler commit);
  void set_forward_handler(ForwardHandler forward);
  void set_key_allowed_handler(KeyAllowedHandler allowed);
  bool has_pending_keys() const;

  // Called before libdbus closes a descriptor it no longer watches, so the
  // Unix loop can forget staged interest in that descriptor number.
  void set_watch_removed_handler(std::function<void(int)> handler);

  // Starts the asynchronous connection setup (no event-loop blocking).
  void start();
  bool available() const;

  void focus_in();
  void focus_out();
  void reset();
  void set_cursor_location(int x, int y, int w, int h);
  void queue_key(KeyRequest request);

  // UnixLoopHandlers glue.
  void collect_fds(std::vector<unix::UnixLoopFdWatch>& out);
  void fd_ready(int fd, bool readable, bool writable);

  // Closes the connection after the event loop exits and joins setup.
  void shutdown();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace kumiko::platform::ibus
