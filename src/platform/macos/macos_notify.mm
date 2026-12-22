#include "kumikokit/notify.h"

#include <sys/wait.h>
#include <unistd.h>

namespace kumiko {

// Notification Center via osascript: UNUserNotificationCenter refuses
// unbundled binaries, and this toolkit ships plain executables. The
// script helper delivers from any process; same double-fork pattern as
// the freedesktop backend.
void notify(const std::string& title, const std::string& body) {
  static int have_osascript = -1;
  if (have_osascript < 0)
    have_osascript = access("/usr/bin/osascript", X_OK) == 0 ? 1 : 0;
  if (!have_osascript) return;

  auto esc = [](const std::string& s) {
    std::string out;
    for (char ch : s) {
      if (ch == '\\' || ch == '"') out += '\\';
      out += ch;
    }
    return out;
  };
  const std::string script = "display notification \"" + esc(body) +
                             "\" with title \"" + esc(title) + "\"";

  const pid_t pid = fork();
  if (pid < 0) return;
  if (pid == 0) {
    if (fork() > 0) _exit(0);
    execl("/usr/bin/osascript", "osascript", "-e", script.c_str(),
          static_cast<char*>(nullptr));
    _exit(1);
  }
  waitpid(pid, nullptr, 0);
}

}  // namespace kumiko
