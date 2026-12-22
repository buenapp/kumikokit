#include "kumikokit/notify.h"

#include <sys/wait.h>
#include <unistd.h>

namespace kumiko {

// freedesktop notifications via the notify-send helper (libnotify):
// no D-Bus dependency in the toolkit, and no-op when the helper or a
// notification daemon is absent. Double-fork so the app never reaps
// (or keeps) a zombie; the waitpid below returns immediately.
void notify(const std::string& title, const std::string& body) {
  static int have_helper = -1;
  if (have_helper < 0)
    have_helper = (access("/usr/local/bin/notify-send", X_OK) == 0 ||
                   access("/usr/bin/notify-send", X_OK) == 0)
                      ? 1
                      : 0;
  if (!have_helper) return;

  const pid_t pid = fork();
  if (pid < 0) return;
  if (pid == 0) {
    if (fork() > 0) _exit(0);  // parent of the exec'er: die at once
    execlp("notify-send", "notify-send", "--app-name=Kumiko", "--",
           title.c_str(), body.c_str(), static_cast<char*>(nullptr));
    _exit(1);
  }
  waitpid(pid, nullptr, 0);
}

}  // namespace kumiko
