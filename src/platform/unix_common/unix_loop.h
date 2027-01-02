#pragma once

// Event loop shared by the XCB and Wayland backends. One kernel wait per
// iteration over the platform connection fd and the wake pipe for
// post_to_ui, with a single timer armed for the nearest LoopCore deadline:
// kqueue on the BSDs, epoll on Linux.

#include <fcntl.h>
#include <unistd.h>

#include <chrono>
#include <functional>
#include <mutex>
#include <vector>

namespace kumiko::unix {

struct UnixLoopFdWatch {
  int fd = -1;
  bool read = false;
  bool write = false;
};

struct UnixLoopHandlers {
  // Registered level-triggered: the client library decides how much of the
  // socket it reads, so an edge could be consumed with data still unread.
  int platform_fd = -1;
  // Dispatches every queued platform event and flushes requests, without
  // blocking. Runs before each kernel wait, because a round trip made by a
  // timer or posted task can move events off the socket into the client
  // library's queue, where the fd no longer reports them.
  std::function<void()> drain_platform;
  // Checked once per iteration; loop exits when it returns true.
  std::function<bool()> quit_requested;
  // Optional dynamic descriptors beyond platform_fd and the wake pipe.
  // Filled before each wait; interest changes are staged into the kernel
  // wait and readiness calls extra_fd_ready. Owners may remove or close a
  // descriptor: call forget_extra_fd(fd) first, so recorded interest and
  // staged changes are dropped before the number can be reused.
  std::function<void(std::vector<UnixLoopFdWatch>& out)> collect_extra_fds;
  std::function<void(int fd, bool readable, bool writable)> extra_fd_ready;
  // Installed by run_unix_loop before the first wait and cleared on exit.
  std::function<void(int fd)> forget_extra_fd;
};

int run_unix_loop(UnixLoopHandlers& handlers);

// Thread-safe wakeup for kumiko::quit() from another thread; no-op when no
// loop is running. (post_to_ui wakes through LoopCore's own hook.)
void wake_loop();

// Blocks until `fd` or `other_fd` (-1 for none) is readable, or `deadline`
// passes. Returns false on timeout or error. Only for APIs that are
// synchronous by contract, such as reading the clipboard.
bool wait_readable(int fd, int other_fd,
                   std::chrono::steady_clock::time_point deadline);

// Self-pipe that wakes the loop from any thread. The write end is
// non-blocking: a full pipe already guarantees a pending wakeup.
class WakePipe {
 public:
  WakePipe() = default;
  WakePipe(const WakePipe&) = delete;
  WakePipe& operator=(const WakePipe&) = delete;
  ~WakePipe() { close(); }

  bool open() {
    int fds[2];
    if (pipe2(fds, O_CLOEXEC | O_NONBLOCK) < 0) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    read_fd_ = fds[0];
    write_fd_ = fds[1];
    return true;
  }

  void close() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (read_fd_ >= 0) ::close(read_fd_);
    if (write_fd_ >= 0) ::close(write_fd_);
    read_fd_ = write_fd_ = -1;
  }

  // Any thread.
  void wake() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (write_fd_ < 0) return;
    const char b = 0;
    const ssize_t ignored = ::write(write_fd_, &b, 1);
    (void)ignored;
  }

  // Loop thread. Reads until the pipe is empty.
  void drain() {
    char buf[256];
    while (::read(read_fd_, buf, sizeof(buf)) > 0) {
    }
  }

  int read_fd() const { return read_fd_; }

 private:
  std::mutex mutex_;
  int read_fd_ = -1;
  int write_fd_ = -1;
};

}  // namespace kumiko::unix
