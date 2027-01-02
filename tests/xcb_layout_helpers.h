#pragma once

// Helpers for X11 keyboard layout tests: run setxkbmap, keep the X server
// alive while changing its keymap, restore the original layout, and send
// key events through a second X connection.

#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <xcb/xcb.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace xcb_layout_test {

enum class CommandResult { Ok, Missing, Error };

inline std::string trim_copy(const std::string& text) {
  size_t begin = 0;
  while (begin < text.size() &&
         (text[begin] == ' ' || text[begin] == '\t' ||
          text[begin] == '\r' || text[begin] == '\n'))
    ++begin;
  size_t end = text.size();
  while (end > begin &&
         (text[end - 1] == ' ' || text[end - 1] == '\t' ||
          text[end - 1] == '\r' || text[end - 1] == '\n'))
    --end;
  return text.substr(begin, end - begin);
}

inline CommandResult run_xkb_command(const char* program,
                                     const std::vector<std::string>& args,
                                     std::string* output = nullptr,
                                     std::string* error = nullptr) {
  int fds[2];
  if (pipe(fds) != 0) {
    if (error) *error = "pipe failed";
    return CommandResult::Error;
  }
  const pid_t pid = fork();
  if (pid < 0) {
    close(fds[0]);
    close(fds[1]);
    if (error) *error = "fork failed";
    return CommandResult::Error;
  }
  if (pid == 0) {
    close(fds[0]);
    dup2(fds[1], STDOUT_FILENO);
    dup2(fds[1], STDERR_FILENO);
    close(fds[1]);
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(program));
    for (const std::string& arg : args)
      argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);
    execvp(program, argv.data());
    const int saved = errno;
    _exit(saved == ENOENT ? 127 : 126);
  }
  close(fds[1]);
  std::string text;
  char buf[512];
  while (true) {
    const ssize_t n = read(fds[0], buf, sizeof(buf));
    if (n > 0) {
      text.append(buf, static_cast<size_t>(n));
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    break;
  }
  close(fds[0]);
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  if (output) *output = text;
  if (!WIFEXITED(status)) {
    if (error) *error = "command terminated abnormally";
    return CommandResult::Error;
  }
  const int code = WEXITSTATUS(status);
  if (code == 127) {
    if (error) *error = std::string(program) + " not found";
    return CommandResult::Missing;
  }
  if (code != 0) {
    if (error) {
      *error = text.empty()
                   ? std::string(program) + " failed"
                   : trim_copy(text);
    }
    return CommandResult::Error;
  }
  return CommandResult::Ok;
}

struct LayoutGuard {
  struct State {
    std::string rules;
    std::string model;
    std::string layout;
    std::string variant;
    std::string options;
  };

  xcb_connection_t* keepalive = nullptr;
  State original;
  bool active = false;

  CommandResult begin(std::string* why = nullptr) {
    if (!std::getenv("DISPLAY") || !*std::getenv("DISPLAY")) {
      if (why) *why = "no display";
      return CommandResult::Error;
    }
    keepalive = xcb_connect(nullptr, nullptr);
    if (!keepalive || xcb_connection_has_error(keepalive)) {
      if (why) *why = "no X connection";
      if (keepalive) xcb_disconnect(keepalive);
      keepalive = nullptr;
      return CommandResult::Error;
    }
    std::string output;
    const CommandResult result =
        run_xkb_command("setxkbmap", {"-query"}, &output, why);
    if (result != CommandResult::Ok) {
      xcb_disconnect(keepalive);
      keepalive = nullptr;
      return result;
    }
    size_t start = 0;
    while (start < output.size()) {
      size_t end = output.find('\n', start);
      if (end == std::string::npos) end = output.size();
      const std::string line = output.substr(start, end - start);
      start = end + 1;
      const size_t colon = line.find(':');
      if (colon == std::string::npos) continue;
      const std::string key = trim_copy(line.substr(0, colon));
      const std::string value = trim_copy(line.substr(colon + 1));
      if (key == "rules")
        original.rules = value;
      else if (key == "model")
        original.model = value;
      else if (key == "layout")
        original.layout = value;
      else if (key == "variant")
        original.variant = value;
      else if (key == "options")
        original.options = value;
    }
    if (original.layout.empty()) {
      if (why) *why = "setxkbmap -query returned no layout";
      return CommandResult::Error;
    }
    active = true;
    return CommandResult::Ok;
  }

  CommandResult set(const std::vector<std::string>& args,
                    std::string* why = nullptr) {
    std::string error;
    const CommandResult result =
        run_xkb_command("setxkbmap", args, nullptr, &error);
    if (result != CommandResult::Ok && why) {
      *why = error;
    }
    return result;
  }

  bool restore() {
    if (!active) return true;
    active = false;
    std::vector<std::string> args;
    if (!original.rules.empty()) {
      args.push_back("-rules");
      args.push_back(original.rules);
    }
    if (!original.model.empty()) {
      args.push_back("-model");
      args.push_back(original.model);
    }
    args.push_back("-layout");
    args.push_back(original.layout);
    if (!original.variant.empty()) {
      args.push_back("-variant");
      args.push_back(original.variant);
    }
    args.push_back("-option");
    args.push_back("");
    if (!original.options.empty()) {
      size_t start = 0;
      while (start <= original.options.size()) {
        size_t end = original.options.find(',', start);
        if (end == std::string::npos) end = original.options.size();
        const std::string option =
            trim_copy(original.options.substr(start, end - start));
        if (!option.empty()) {
          args.push_back("-option");
          args.push_back(option);
        }
        if (end == original.options.size()) break;
        start = end + 1;
      }
    }
    std::string error;
    const CommandResult result =
        run_xkb_command("setxkbmap", args, nullptr, &error);
    if (result != CommandResult::Ok) {
      std::printf("FAIL: could not restore keyboard layout: %s\n",
                  error.c_str());
      std::fflush(stdout);
      return false;
    }
    return true;
  }

  ~LayoutGuard() {
    if (active) restore();
    if (keepalive) {
      xcb_disconnect(keepalive);
      keepalive = nullptr;
    }
  }
};

inline xcb_keycode_t find_keycode(xcb_connection_t* conn, uint32_t sym) {
  const xcb_setup_t* setup = xcb_get_setup(conn);
  const int count = setup->max_keycode - setup->min_keycode + 1;
  xcb_get_keyboard_mapping_cookie_t ck = xcb_get_keyboard_mapping(
      conn, setup->min_keycode, static_cast<uint8_t>(count));
  xcb_get_keyboard_mapping_reply_t* reply =
      xcb_get_keyboard_mapping_reply(conn, ck, nullptr);
  if (!reply) return 0;
  const xcb_keysym_t* keys = xcb_get_keyboard_mapping_keysyms(reply);
  xcb_keycode_t found = 0;
  for (int i = 0; i < count && !found; ++i) {
    for (int c = 0; c < reply->keysyms_per_keycode; ++c) {
      if (keys[i * reply->keysyms_per_keycode + c] == sym) {
        found = static_cast<xcb_keycode_t>(setup->min_keycode + i);
        break;
      }
    }
  }
  free(reply);
  return found;
}

inline void send_key(xcb_connection_t* conn, xcb_window_t target,
                     xcb_window_t root, xcb_keycode_t keycode, bool press,
                     uint16_t state = 0) {
  if (!keycode) return;
  xcb_key_press_event_t event{};
  event.response_type = press ? XCB_KEY_PRESS : XCB_KEY_RELEASE;
  event.detail = keycode;
  event.event = target;
  event.root = root;
  event.time = XCB_CURRENT_TIME;
  event.state = state;
  event.same_screen = 1;
  xcb_send_event(conn, 0, target,
                 press ? XCB_EVENT_MASK_KEY_PRESS : XCB_EVENT_MASK_KEY_RELEASE,
                 reinterpret_cast<const char*>(&event));
  xcb_flush(conn);
}

}  // namespace xcb_layout_test
