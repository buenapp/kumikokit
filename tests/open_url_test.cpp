// Tests open_url validation, ASCII normalization, callback delivery and, on
// Unix, the xdg-open child process without launching a real browser.

#if defined(KUMIKOKIT_TEST_OPEN_URL_UNIX)
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "kumikokit/app.h"
#include "kumikokit/url.h"

#if !defined(KUMIKOKIT_TEST_OPEN_URL_UNIX)
#include "core/open_url_internal.h"
#endif

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what) {
  if (ok) {
    std::printf("PASS: %s\n", what.c_str());
  } else {
    std::printf("FAIL: %s\n", what.c_str());
    ++g_failures;
  }
}

using Clock = std::chrono::steady_clock;

template <typename Fn>
bool pump_until(Fn&& done, int timeout_ms = 5000) {
  const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
  while (true) {
    kumiko::detail::pump_loop_for_test(Clock::now());
    if (done()) return true;
    if (Clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
}

void settle_ui(int timeout_ms = 30) {
  const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
  while (Clock::now() < deadline) {
    kumiko::detail::pump_loop_for_test(Clock::now());
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

struct Completion {
  std::atomic<int> calls{0};
  std::string error;
  std::thread::id thread;
  std::atomic<bool> after_return{false};
  std::atomic<bool> returned{false};
};

std::function<void(std::string)> callback_for(Completion& c) {
  return [&c](std::string error) {
    c.error = std::move(error);
    c.thread = std::this_thread::get_id();
    c.after_return.store(c.returned.load(std::memory_order_relaxed),
                         std::memory_order_relaxed);
    c.calls.fetch_add(1, std::memory_order_release);
  };
}

bool run_url(const std::string& url, Completion& c, int timeout_ms = 5000) {
  c.returned.store(false, std::memory_order_relaxed);
  kumiko::open_url(url, callback_for(c));
  c.returned.store(true, std::memory_order_release);
  const bool got =
      pump_until([&] {
        return c.calls.load(std::memory_order_acquire) >= 1;
      }, timeout_ms);
  settle_ui();
  return got;
}

void check_completion(Completion& c, bool success, const std::string& what) {
  check(c.calls.load(std::memory_order_acquire) == 1,
        what + ": callback ran exactly once");
  check(c.thread == std::this_thread::get_id(),
        what + ": callback ran on the UI thread");
  check(c.after_return.load(std::memory_order_acquire),
        what + ": callback ran after open_url returned");
  if (success) {
    check(c.error.empty(), what + ": success reports empty error");
  } else {
    check(!c.error.empty(), what + ": failure reports error text");
  }
}

struct ValidCase {
  std::string input;
  std::string expected;
  const char* name;
};

std::vector<ValidCase> valid_cases() {
  return {
      {"http://example.com", "http://example.com", "plain http"},
      {"HTTPS://Example.COM/Path?x=1#Frag",
       "HTTPS://Example.COM/Path?x=1#Frag", "scheme and host case preserved"},
      {"https://example.com/a b", "https://example.com/a%20b", "space"},
      {"https://example.com/\"double\" 'single'",
       "https://example.com/%22double%22%20%27single%27", "quotes"},
      {"https://example.com/$(echo hi)/`echo hi`",
       "https://example.com/$(echo%20hi)/%60echo%20hi%60",
       "shell substitution text"},
      {"https://example.com/-leading", "https://example.com/-leading",
       "leading dash in path"},
      {"https://example.com/|&", "https://example.com/%7C&",
       "pipe and ampersand"},
      {"https://example.com/日本語",
       "https://example.com/%E6%97%A5%E6%9C%AC%E8%AA%9E",
       "non-Latin text"},
      {"https://example.com/café", "https://example.com/caf%C3%A9",
       "accented UTF-8"},
      {"https://example.com/%20already%2f",
       "https://example.com/%20already%2f",
       "existing percent escapes unchanged"},
      {"https://x.test/a%20b[c]", "https://x.test/a%20b%5Bc%5D",
       "path brackets encoded without double-encoding escapes"},
      {"https://x.test/a%20b#c#d", "https://x.test/a%20b#c%23d",
       "second hash encoded"},
      {"https://x.test/a%20b#c[d]#e",
       "https://x.test/a%20b#c%5Bd%5D%23e",
       "fragment brackets and later hashes encoded"},
      {"https://x.test/a%2Fb%2fc", "https://x.test/a%2Fb%2fc",
       "valid percent escapes keep case and bytes"},
      {"https://x.test/a%2", "https://x.test/a%252",
       "incomplete percent escape encoded"},
      {"https://x.test/a%zz", "https://x.test/a%25zz",
       "percent without hex digits encoded"},
      {"https://x.test/a%2g", "https://x.test/a%252g",
       "percent with one hex digit encoded"},
      {"https://x.test/a%%20", "https://x.test/a%25%20",
       "bad percent before valid escape"},
      {"MAILTO:user@example.com?subject=a b&body=\"x\"",
       "MAILTO:user@example.com?subject=a%20b&body=%22x%22",
       "mailto scheme and encoding"},
      {"mailto:user@example.com?subject=[a]#b#c",
       "mailto:user@example.com?subject=%5Ba%5D#b%23c",
       "brackets and later hashes in mailto encoded"},
      {"https://[::1]:8443/a", "https://[::1]:8443/a", "IPv6 host"},
      {"https://[2001:db8::1]:8443/x",
       "https://[2001:db8::1]:8443/x", "IPv6 host with port"},
      {"https://[::ffff:192.0.2.1]/x",
       "https://[::ffff:192.0.2.1]/x", "IPv6 host with IPv4 suffix"},
      {"https://[::1]/a[b]#c#d",
       "https://[::1]/a%5Bb%5D#c%23d",
       "IPv6 host brackets kept while path brackets encoded"},
      {"https://user[1]@[::1]/", "https://user%5B1%5D@[::1]/",
       "userinfo brackets encoded before IPv6 host"},
      {"http://user@example.com/", "http://user@example.com/",
       "userinfo host"},
  };
}

struct RefusedCase {
  std::string input;
  const char* name;
};

bool has_line(const std::vector<std::string>& lines,
              const std::string& want) {
  return std::find(lines.begin(), lines.end(), want) != lines.end();
}

std::vector<RefusedCase> refused_cases() {
  std::string nul = "https://example.com/a";
  nul.push_back('\0');
  nul += "b";
  std::string invalid_ff = "https://example.com/";
  invalid_ff.push_back(static_cast<char>(0xFF));
  std::string truncated = "https://example.com/";
  truncated.append("\xC3", 1);
  std::string overlong = "https://example.com/";
  overlong.append("\xC0\xAF", 2);
  std::string surrogate = "https://example.com/";
  surrogate.append("\xED\xA0\x80", 3);
  std::string c1 = "https://example.com/";
  c1.append("\xC2\x80", 2);
  return {
      {"", "empty link"},
      {"   ", "whitespace-only link"},
      {"file:///tmp/x", "file scheme refused"},
      {"ftp://example.com", "ftp scheme refused"},
      {"javascript:alert(1)", "javascript scheme refused"},
      {"data:text/plain,hi", "data scheme refused"},
      {"-https://example.com", "leading dash link refused"},
      {" https://example.com", "leading space not trimmed"},
      {"http://", "http without host"},
      {"https://", "https without host"},
      {"http:///path", "http empty authority"},
      {"https://?query", "https empty authority before query"},
      {"https://#frag", "https empty authority before fragment"},
      {"https://user@", "https empty host after userinfo"},
      {"https://:443", "https port without host"},
      {"https:// /path", "http space-only host refused"},
      {"https://exa mple.com/", "http space in host refused"},
      {"https://[]", "https empty bracketed host"},
      {"https://[::1", "https unclosed bracketed host"},
      {"https://[::1]x/", "https characters after IPv6 bracket host"},
      {"https://foo[bar]/", "https host brackets without IPv6 refused"},
      {"https://[not-ipv6]/", "https bracketed non-IPv6 refused"},
      {"https://[2001:db8:::1]/", "https invalid IPv6 compression refused"},
      {"https://[1:2:3:4:5:6:7:8:9]/", "https IPv6 too many groups refused"},
      {"https://host]/", "https unopened host bracket refused"},
      {"http:/example.com", "http missing double slash"},
      {"https:example.com", "https missing double slash"},
      {"http//example.com", "missing scheme colon"},
      {invalid_ff, "invalid UTF-8 byte"},
      {truncated, "truncated UTF-8 sequence"},
      {overlong, "overlong UTF-8 sequence"},
      {surrogate, "UTF-8 surrogate"},
      {nul, "embedded NUL"},
      {"https://example.com/a\nb", "newline control"},
      {"https://example.com/a\rb", "carriage return control"},
      {"https://example.com/a\tb", "tab control"},
      {"https://example.com/\x01", "C0 control"},
      {"https://example.com/\x7F", "DEL control"},
      {c1, "C1 control"},
      {"mailto:user@example.com\n", "mailto newline control"},
  };
}

#if defined(KUMIKOKIT_TEST_OPEN_URL_UNIX)

void write_executable(const std::string& path, const std::string& body) {
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << body;
  }
  chmod(path.c_str(), 0755);
}

std::string quote_sh(const std::string& s) {
  std::string out = "'";
  for (char c : s) {
    if (c == '\'') out += "'\\''";
    else out += c;
  }
  out += "'";
  return out;
}

bool path_exists(const std::string& path) {
  std::error_code ec;
  return std::filesystem::exists(path, ec);
}

std::vector<std::string> read_lines(const std::string& path) {
  std::ifstream in(path);
  std::vector<std::string> lines;
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    lines.push_back(line);
  }
  return lines;
}

std::string read_text(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

std::string find_tool_in_path(const char* name, const std::string& path_env) {
  size_t start = 0;
  while (start <= path_env.size()) {
    const size_t end = path_env.find(':', start);
    const std::string dir =
        path_env.substr(start, end == std::string::npos
                                   ? std::string::npos
                                   : end - start);
    const std::string candidate = (dir.empty() ? "." : dir) + "/" + name;
    if (access(candidate.c_str(), X_OK) == 0) return candidate;
    if (end == std::string::npos) break;
    start = end + 1;
  }
  return {};
}

bool wait_gone(pid_t pid, int timeout_ms = 1000) {
  const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
  while (true) {
    if (kill(pid, 0) != 0 && errno == ESRCH) return true;
    if (Clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

int count_open_fds() {
  int count = 0;
  for (int fd = 3; fd < 1024; ++fd)
    if (fcntl(fd, F_GETFD) >= 0) ++count;
  return count;
}

struct UnixPaths {
  std::string root;
  std::string bin_dir;
  std::string empty_dir;
  std::string args_log;
  std::string pid_log;
  std::string fd_log;
  std::string stdin_log;
  std::string old_path;
  std::string sleep_bin;
};

void clear_logs(const UnixPaths& p) {
  std::error_code ec;
  std::filesystem::remove(p.args_log, ec);
  std::filesystem::remove(p.pid_log, ec);
  std::filesystem::remove(p.fd_log, ec);
  std::filesystem::remove(p.stdin_log, ec);
}

std::string opener_preamble(const UnixPaths& p) {
  return "#!/bin/sh\n"
         "printf '%s\\n' \"$$\" >> " +
         quote_sh(p.pid_log) + "\n" +
         "printf '%s\\n' \"$@\" >> " + quote_sh(p.args_log) + "\n";
}

void write_standard_opener(const UnixPaths& p) {
  write_executable(p.bin_dir + "/xdg-open", opener_preamble(p) + "exit 0\n");
}

void write_failing_opener(const UnixPaths& p, int code) {
  write_executable(p.bin_dir + "/xdg-open",
                   opener_preamble(p) + "exit " + std::to_string(code) + "\n");
}

void write_fifo_opener(const UnixPaths& p, const std::string& fifo,
                       int exit_code = 0) {
  write_executable(p.bin_dir + "/xdg-open",
                   opener_preamble(p) + "IFS= read -r _line < " +
                       quote_sh(fifo) + "\nexit " + std::to_string(exit_code) +
                       "\n");
}

void write_quit_opener(const UnixPaths& p) {
  write_executable(p.bin_dir + "/xdg-open",
                   opener_preamble(p) + "exec " + quote_sh(p.sleep_bin) +
                       " 30\n");
}

void write_fd_opener(const UnixPaths& p) {
  write_executable(
      p.bin_dir + "/xdg-open",
      opener_preamble(p) +
          "if ( : <&99 ) 2>/dev/null; then\n"
          "  printf 'leaked\\n' > " +
          quote_sh(p.fd_log) +
          "\nelse\n"
          "  printf 'clean\\n' > " +
          quote_sh(p.fd_log) + "\nfi\nexit 0\n");
}

void write_stdin_opener(const UnixPaths& p) {
  write_executable(
      p.bin_dir + "/xdg-open",
      opener_preamble(p) +
          "if IFS= read -r _line; then\n"
          "  printf 'data:%s\\n' \"$_line\" > " +
          quote_sh(p.stdin_log) +
          "\nelse\n"
          "  printf 'eof\\n' > " +
          quote_sh(p.stdin_log) + "\nfi\nexit 0\n");
}

std::vector<pid_t> read_pids(const std::string& path) {
  std::vector<pid_t> pids;
  for (const std::string& line : read_lines(path)) {
    char* end = nullptr;
    errno = 0;
    const long value = std::strtol(line.c_str(), &end, 10);
    if (errno == 0 && end && *end == '\0' && value > 0)
      pids.push_back(static_cast<pid_t>(value));
    else
      pids.push_back(-1);
  }
  return pids;
}

void run_unix_tests() {
  const char* tmpdir_env = std::getenv("TMPDIR");
  std::filesystem::path base =
      (tmpdir_env && *tmpdir_env) ? std::filesystem::path(tmpdir_env)
                                  : std::filesystem::temp_directory_path();
  std::error_code ec;
  std::filesystem::create_directories(base, ec);
  const std::string tmpl = (base / "kk-open-url-XXXXXX").string();
  std::vector<char> tbuf(tmpl.begin(), tmpl.end());
  tbuf.push_back('\0');
  char* made = mkdtemp(tbuf.data());
  if (!made) {
    std::perror("mkdtemp");
    g_failures++;
    return;
  }
  UnixPaths p;
  p.root = made;
  p.bin_dir = p.root + "/bin";
  p.empty_dir = p.root + "/empty-bin";
  p.args_log = p.root + "/args.log";
  p.pid_log = p.root + "/pid.log";
  p.fd_log = p.root + "/fd.log";
  p.stdin_log = p.root + "/stdin.log";
  std::filesystem::create_directories(p.bin_dir, ec);
  std::filesystem::create_directories(p.empty_dir, ec);

  const char* old_path_env = std::getenv("PATH");
  p.old_path = old_path_env ? old_path_env : "";
  p.sleep_bin = find_tool_in_path("sleep", p.old_path);
  if (p.sleep_bin.empty()) {
    std::fprintf(stderr, "sleep not found in PATH\n");
    g_failures++;
    std::filesystem::remove_all(p.root, ec);
    return;
  }
  const std::string full_path = p.bin_dir + ":" + p.old_path;
  setenv("PATH", full_path.c_str(), 1);

  write_standard_opener(p);

  for (const ValidCase& v : valid_cases()) {
    clear_logs(p);
    Completion c;
    const bool got = run_url(v.input, c);
    check(got, std::string(v.name) + ": callback ran");
    check_completion(c, true, v.name);
    const auto lines = read_lines(p.args_log);
    check(lines.size() == 1 && lines[0] == v.expected,
          std::string(v.name) + ": xdg-open received final link as one arg");
    const auto pids = read_pids(p.pid_log);
    check(pids.size() == 1 && pids[0] > 0 && wait_gone(pids[0]),
          std::string(v.name) + ": helper process reaped");
  }

  // Shell metacharacters are passed literally and never evaluated.
  {
    clear_logs(p);
    const std::string pwn = p.root + "/PWNED";
    const std::string pwn2 = p.root + "/PWNED2";
    const std::string input = "https://example.com/$(" +
                              std::string("touch ") + pwn + ")/`touch " +
                              pwn2 + "`";
    const std::string expected = "https://example.com/$(" +
                                 std::string("touch") + "%20" + pwn +
                                 ")/%60touch%20" + pwn2 + "%60";
    Completion c;
    const bool got = run_url(input, c);
    check(got, "shell injection text: callback ran");
    check_completion(c, true, "shell injection text");
    const auto lines = read_lines(p.args_log);
    check(lines.size() == 1 && lines[0] == expected,
          "shell injection text: xdg-open received literal encoded arg");
    check(!path_exists(pwn) && !path_exists(pwn2),
          "shell metacharacters did not execute");
  }

  for (const RefusedCase& r : refused_cases()) {
    clear_logs(p);
    write_standard_opener(p);
    Completion c;
    const bool got = run_url(r.input, c);
    check(got, std::string(r.name) + ": callback ran");
    check_completion(c, false, r.name);
    check(!path_exists(p.args_log) && !path_exists(p.pid_log),
          std::string(r.name) + ": opener was not invoked");
  }

  // Missing opener reports an async error and never forks.
  {
    clear_logs(p);
    setenv("PATH", p.empty_dir.c_str(), 1);
    Completion c;
    const bool got = run_url("https://example.com/missing", c);
    check(got, "missing opener: callback ran");
    check_completion(c, false, "missing opener");
    check(c.error.find("xdg-open") != std::string::npos,
          "missing opener: error names xdg-open");
    check(!path_exists(p.args_log) && !path_exists(p.pid_log),
          "missing opener: no opener ran");
    setenv("PATH", full_path.c_str(), 1);
  }

  // Failing opener reports exit code after reaping it.
  {
    clear_logs(p);
    write_failing_opener(p, 7);
    Completion c;
    const bool got = run_url("https://example.com/fail", c);
    check(got, "failing opener: callback ran");
    check_completion(c, false, "failing opener");
    check(c.error.find("7") != std::string::npos,
          "failing opener: error reports exit code");
    const auto lines = read_lines(p.args_log);
    check(lines.size() == 1 && lines[0] == "https://example.com/fail",
          "failing opener: received final link");
    const auto pids = read_pids(p.pid_log);
    check(pids.size() == 1 && pids[0] > 0 && wait_gone(pids[0]),
          "failing opener: helper process reaped");
  }

  // A null callback still launches and reaps the opener.
  {
    clear_logs(p);
    write_standard_opener(p);
    kumiko::open_url("https://example.com/no-callback", {});
    const bool started = pump_until([&] {
      return path_exists(p.args_log) && !read_pids(p.pid_log).empty();
    });
    const auto pids = read_pids(p.pid_log);
    check(started && pids.size() == 1 && pids[0] > 0 && wait_gone(pids[0]),
          "null callback: opener ran and was reaped");
    const auto lines = read_lines(p.args_log);
    check(lines.size() == 1 &&
              lines[0] == "https://example.com/no-callback",
          "null callback: opener received final link");
  }

  // Ignoring SIGCHLD makes waitpid return ECHILD, which is success.
  {
    clear_logs(p);
    write_standard_opener(p);
    fflush(nullptr);
    const pid_t child = fork();
    check(child >= 0, "ignored SIGCHLD: fork succeeded");
    if (child == 0) {
      signal(SIGCHLD, SIG_IGN);
      Completion c;
      const bool got = run_url("https://example.com/echild", c);
      const bool ok = got && c.error.empty() &&
                      c.calls.load(std::memory_order_acquire) == 1;
      _exit(ok ? 0 : 44);
    }
    int status = 0;
    pid_t w = 0;
    do {
      w = waitpid(child, &status, 0);
    } while (w < 0 && errno == EINTR);
    check(w == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "ignored SIGCHLD: ECHILD treated as success");
    const auto lines = read_lines(p.args_log);
    check(lines.size() == 1 && lines[0] == "https://example.com/echild",
          "ignored SIGCHLD: opener received final link");
  }

  // Hanging opener must not block the UI loop or produce an early error.
  {
    const std::string fifo = p.root + "/release.fifo";
    check(mkfifo(fifo.c_str(), 0600) == 0, "hanging opener: created FIFO");
    clear_logs(p);
    write_fifo_opener(p, fifo);
    Completion c;
    kumiko::open_url("https://example.com/hang", callback_for(c));
    c.returned.store(true, std::memory_order_release);
    const bool started = pump_until([&] {
      return path_exists(p.args_log) && path_exists(p.pid_log) &&
             !read_pids(p.pid_log).empty();
    });
    check(started, "hanging opener: started");
    check(c.calls.load(std::memory_order_acquire) == 0,
          "hanging opener: no callback while it runs");
    bool ui_ran = false;
    kumiko::post_to_ui([&] { ui_ran = true; });
    check(pump_until([&] { return ui_ran; }, 1000),
          "hanging opener: UI loop remains responsive");
    auto pids = read_pids(p.pid_log);
    check(pids.size() == 1 && pids[0] > 0 && kill(pids[0], 0) == 0,
          "hanging opener: still alive before release");
    int wfd = open(fifo.c_str(), O_RDWR);
    check(wfd >= 0, "hanging opener: opened FIFO");
    if (wfd >= 0) {
      const char go[] = "go\n";
      const ssize_t wrote = write(wfd, go, sizeof(go) - 1);
      check(wrote == static_cast<ssize_t>(sizeof(go) - 1),
            "hanging opener: released FIFO");
      close(wfd);
    }
    const bool got = pump_until([&] {
      return c.calls.load(std::memory_order_acquire) >= 1;
    });
    settle_ui();
    check(got, "hanging opener: callback after exit");
    check_completion(c, true, "hanging opener");
    const auto lines = read_lines(p.args_log);
    check(lines.size() == 1 && lines[0] == "https://example.com/hang",
          "hanging opener: received final link");
    pids = read_pids(p.pid_log);
    check(pids.size() == 1 && pids[0] > 0 && wait_gone(pids[0]),
          "hanging opener: helper process reaped");
  }

  // A long-running opener succeeds at the deadline and ignores later failure.
  {
    const std::string fifo = p.root + "/timeout.fifo";
    check(mkfifo(fifo.c_str(), 0600) == 0,
          "long-running opener: created FIFO");
    clear_logs(p);
    write_fifo_opener(p, fifo, 7);
    Completion c;
    const auto start = Clock::now();
    kumiko::open_url("https://example.com/slow", callback_for(c));
    c.returned.store(true, std::memory_order_release);
    const bool started = pump_until([&] {
      return path_exists(p.args_log) && path_exists(p.pid_log) &&
             !read_pids(p.pid_log).empty();
    });
    check(started, "long-running opener: started");
    const bool got = pump_until([&] {
      return c.calls.load(std::memory_order_acquire) >= 1;
    }, 7000);
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() -
                                                              start)
            .count();
    check(got, "long-running opener: success callback before child exits");
    check(elapsed_ms >= 2500,
          "long-running opener: success waited for timer deadline");
    check_completion(c, true, "long-running opener");
    auto pids = read_pids(p.pid_log);
    check(pids.size() == 1 && pids[0] > 0 && kill(pids[0], 0) == 0,
          "long-running opener: child still running when success posted");
    int wfd = open(fifo.c_str(), O_RDWR);
    check(wfd >= 0, "long-running opener: opened FIFO");
    if (wfd >= 0) {
      const char go[] = "go\n";
      const ssize_t wrote = write(wfd, go, sizeof(go) - 1);
      check(wrote == static_cast<ssize_t>(sizeof(go) - 1),
            "long-running opener: released FIFO");
      close(wfd);
    }
    pids = read_pids(p.pid_log);
    check(pids.size() == 1 && pids[0] > 0 && wait_gone(pids[0], 2000),
          "long-running opener: child reaped after later failure");
    settle_ui(100);
    check(c.calls.load(std::memory_order_acquire) == 1 && c.error.empty(),
          "long-running opener: later failure ignored once");
    const auto lines = read_lines(p.args_log);
    check(lines.size() == 1 && lines[0] == "https://example.com/slow",
          "long-running opener: received final link");
  }

  // Two links launched together both complete on the UI thread.
  {
    clear_logs(p);
    write_standard_opener(p);
    Completion c1;
    Completion c2;
    c1.returned.store(false, std::memory_order_relaxed);
    kumiko::open_url("https://example.com/one", callback_for(c1));
    c1.returned.store(true, std::memory_order_release);
    c2.returned.store(false, std::memory_order_relaxed);
    kumiko::open_url("https://example.com/two", callback_for(c2));
    c2.returned.store(true, std::memory_order_release);
    const bool got = pump_until([&] {
      return c1.calls.load(std::memory_order_acquire) >= 1 &&
             c2.calls.load(std::memory_order_acquire) >= 1;
    });
    settle_ui();
    check(got, "two links: callbacks ran");
    check_completion(c1, true, "two links first");
    check_completion(c2, true, "two links second");
    const auto lines = read_lines(p.args_log);
    check(lines.size() == 2 &&
              has_line(lines, "https://example.com/one") &&
              has_line(lines, "https://example.com/two"),
          "two links: both args recorded");
    const auto pids = read_pids(p.pid_log);
    check(pids.size() == 2 && pids[0] > 0 && pids[1] > 0 &&
              wait_gone(pids[0]) && wait_gone(pids[1]),
          "two links: both helpers reaped");
  }

  // A callback may call open_url again.
  {
    clear_logs(p);
    write_standard_opener(p);
    Completion outer;
    Completion inner;
    auto record_outer = callback_for(outer);
    outer.returned.store(false, std::memory_order_relaxed);
    kumiko::open_url(
        "https://example.com/outer", [&](std::string error) {
          record_outer(std::move(error));
          inner.returned.store(false, std::memory_order_relaxed);
          kumiko::open_url("https://example.com/inner", callback_for(inner));
          inner.returned.store(true, std::memory_order_release);
        });
    outer.returned.store(true, std::memory_order_release);
    const bool got = pump_until([&] {
      return outer.calls.load(std::memory_order_acquire) >= 1 &&
             inner.calls.load(std::memory_order_acquire) >= 1;
    });
    settle_ui();
    check(got, "callback reentry: callbacks ran");
    check_completion(outer, true, "callback reentry outer");
    check_completion(inner, true, "callback reentry inner");
    const auto lines = read_lines(p.args_log);
    check(lines.size() == 2 &&
              has_line(lines, "https://example.com/outer") &&
              has_line(lines, "https://example.com/inner"),
          "callback reentry: both links recorded");
    const auto pids = read_pids(p.pid_log);
    check(pids.size() == 2 && pids[0] > 0 && pids[1] > 0 &&
              wait_gone(pids[0]) && wait_gone(pids[1]),
          "callback reentry: both helpers reaped");
  }

  // Child closes descriptors other than stdio and leaves parent fds intact.
  {
    clear_logs(p);
    write_fd_opener(p);
    int fds[2];
    check(pipe(fds) == 0, "descriptor test: created pipe");
    bool duped = false;
    if (fds[0] >= 0 && fds[1] >= 0) {
      duped = dup2(fds[1], 99) >= 0;
      if (fds[1] != 99) close(fds[1]);
    }
    const int before = count_open_fds();
    Completion c;
    const bool got = run_url("https://example.com/fd", c);
    const int after = count_open_fds();
    check(got, "descriptor test: callback ran");
    check_completion(c, true, "descriptor test");
    check(duped && fcntl(99, F_GETFD) >= 0 && fds[0] >= 0 &&
              fcntl(fds[0], F_GETFD) >= 0,
          "descriptor test: parent descriptors remain open");
    check(after == before, "descriptor test: no parent descriptor leaked");
    const std::string fd_state = read_text(p.fd_log);
    check(fd_state == "clean\n",
          "descriptor test: child did not inherit extra descriptor");
    if (duped) close(99);
    if (fds[0] >= 0) close(fds[0]);
    const auto pids = read_pids(p.pid_log);
    check(pids.size() == 1 && pids[0] > 0 && wait_gone(pids[0]),
          "descriptor test: helper reaped");
  }

  // Child stdin is /dev/null even when the app has data on stdin.
  {
    clear_logs(p);
    write_stdin_opener(p);
    const std::string input_path = p.root + "/stdin-input";
    {
      std::ofstream out(input_path);
      out << "STDIN-LEAK\n";
    }
    fflush(nullptr);
    const pid_t child = fork();
    check(child >= 0, "stdin test: fork succeeded");
    if (child == 0) {
      const int fd = open(input_path.c_str(), O_RDONLY);
      if (fd < 0) _exit(41);
      if (dup2(fd, STDIN_FILENO) < 0) _exit(42);
      if (fd != STDIN_FILENO) close(fd);
      Completion c;
      const bool got = run_url("https://example.com/stdin", c);
      const bool ok = got && c.error.empty() &&
                      c.calls.load(std::memory_order_acquire) == 1;
      _exit(ok ? 0 : 43);
    }
    int status = 0;
    pid_t w = 0;
    do {
      w = waitpid(child, &status, 0);
    } while (w < 0 && errno == EINTR);
    check(w == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "stdin test: child callback succeeded");
    check(read_text(p.stdin_log) == "eof\n",
          "stdin test: child stdin was /dev/null");
    const auto lines = read_lines(p.args_log);
    check(lines.size() == 1 && lines[0] == "https://example.com/stdin",
          "stdin test: received final link");
    const auto pids = read_pids(p.pid_log);
    check(pids.size() == 1 && pids[0] > 0 && wait_gone(pids[0]),
          "stdin test: helper reaped");
  }

  // App exit while an opener runs is prompt, does not report or kill it.
  {
    clear_logs(p);
    write_quit_opener(p);
    const std::string marker = p.root + "/quit-callback";
    fflush(nullptr);
    const auto start = Clock::now();
    const pid_t child = fork();
    check(child >= 0, "quit test: fork succeeded");
    if (child == 0) {
      setenv("PATH", full_path.c_str(), 1);
      kumiko::open_url("https://example.com/quit",
                       [marker](std::string) {
                         std::ofstream out(marker);
                         out << "called\n";
                       });
      const auto deadline = Clock::now() + std::chrono::seconds(4);
      while (Clock::now() < deadline) {
        if (path_exists(p.pid_log)) {
          const auto pids = read_pids(p.pid_log);
          if (!pids.empty() && pids.back() > 0 &&
              kill(pids.back(), 0) == 0) {
            std::exit(0);
          }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      _exit(45);
    }
    int status = 0;
    pid_t w = 0;
    while (Clock::now() - start < std::chrono::seconds(6)) {
      w = waitpid(child, &status, WNOHANG);
      if (w == child || w < 0) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (w != child && child > 0) {
      kill(child, SIGKILL);
      while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
      }
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             Clock::now() - start)
                             .count();
    check(w == child && WIFEXITED(status) && WEXITSTATUS(status) == 0 &&
              elapsed < 5000,
          "quit test: app exited promptly while opener ran");
    check(!path_exists(marker), "quit test: callback was not delivered");
    const auto pids = read_pids(p.pid_log);
    const pid_t opener = pids.empty() ? -1 : pids.back();
    check(opener > 0 && kill(opener, 0) == 0,
          "quit test: opener was not killed on app exit");
    if (opener > 0) {
      kill(opener, SIGKILL);
      wait_gone(opener, 2000);
    }
  }

  setenv("PATH", p.old_path.c_str(), 1);
  std::filesystem::remove_all(p.root, ec);
}

#else

void run_hook_tests() {
  std::vector<std::string> seen;
  std::string hook_error;
  bool hold = false;
  std::vector<std::function<void(std::string)>> held;
  kumiko::detail::set_open_url_test_hook(
      [&](const std::string& url, std::function<void(std::string)> callback) {
        seen.push_back(url);
        if (hold) {
          held.push_back(std::move(callback));
          return;
        }
        kumiko::detail::complete_open_url(std::move(callback), hook_error);
      });

  for (const ValidCase& v : valid_cases()) {
    seen.clear();
    hook_error.clear();
    Completion c;
    const bool got = run_url(v.input, c);
    check(got, std::string(v.name) + ": callback ran");
    check_completion(c, true, v.name);
    check(seen.size() == 1 && seen[0] == v.expected,
          std::string(v.name) + ": platform hook received final link");
  }

  for (const RefusedCase& r : refused_cases()) {
    seen.clear();
    hook_error.clear();
    Completion c;
    const bool got = run_url(r.input, c);
    check(got, std::string(r.name) + ": callback ran");
    check_completion(c, false, r.name);
    check(seen.empty(), std::string(r.name) + ": platform hook not called");
  }

  {
    seen.clear();
    hook_error = "No xdg-open found on PATH";
    Completion c;
    const bool got = run_url("https://example.com/missing", c);
    check(got, "missing opener: callback ran");
    check_completion(c, false, "missing opener");
    check(seen.size() == 1 && seen[0] == "https://example.com/missing",
          "missing opener: platform hook received final link");
  }
  {
    seen.clear();
    hook_error = "xdg-open failed (exit code 7)";
    Completion c;
    const bool got = run_url("https://example.com/fail", c);
    check(got, "failing opener: callback ran");
    check_completion(c, false, "failing opener");
    check(c.error.find("7") != std::string::npos,
          "failing opener: error reports exit code");
    check(seen.size() == 1 && seen[0] == "https://example.com/fail",
          "failing opener: platform hook received final link");
  }

  // Hook holds the callback, then releases it asynchronously.
  {
    seen.clear();
    hook_error.clear();
    hold = true;
    Completion c;
    c.returned.store(false, std::memory_order_relaxed);
    kumiko::open_url("https://example.com/hang", callback_for(c));
    c.returned.store(true, std::memory_order_release);
    settle_ui();
    check(c.calls.load(std::memory_order_acquire) == 0,
          "hanging opener: no callback while pending");
    bool ui_ran = false;
    kumiko::post_to_ui([&] { ui_ran = true; });
    check(pump_until([&] { return ui_ran; }, 1000),
          "hanging opener: UI loop remains responsive");
    check(seen.size() == 1 && seen[0] == "https://example.com/hang",
          "hanging opener: platform hook received final link");
    if (!held.empty()) {
      kumiko::detail::complete_open_url(std::move(held.back()), "");
      held.clear();
    }
    const bool got = pump_until([&] {
      return c.calls.load(std::memory_order_acquire) >= 1;
    });
    settle_ui();
    hold = false;
    check(got, "hanging opener: callback after release");
    check_completion(c, true, "hanging opener");
  }

  // Two links at once.
  {
    seen.clear();
    hook_error.clear();
    Completion c1;
    Completion c2;
    c1.returned.store(false, std::memory_order_relaxed);
    kumiko::open_url("https://example.com/one", callback_for(c1));
    c1.returned.store(true, std::memory_order_release);
    c2.returned.store(false, std::memory_order_relaxed);
    kumiko::open_url("https://example.com/two", callback_for(c2));
    c2.returned.store(true, std::memory_order_release);
    const bool got = pump_until([&] {
      return c1.calls.load(std::memory_order_acquire) >= 1 &&
             c2.calls.load(std::memory_order_acquire) >= 1;
    });
    settle_ui();
    check(got, "two links: callbacks ran");
    check_completion(c1, true, "two links first");
    check_completion(c2, true, "two links second");
    check(seen.size() == 2 && has_line(seen, "https://example.com/one") &&
              has_line(seen, "https://example.com/two"),
          "two links: both links reached platform hook");
  }

  // Callback calls open_url again.
  {
    seen.clear();
    hook_error.clear();
    Completion outer;
    Completion inner;
    auto record_outer = callback_for(outer);
    outer.returned.store(false, std::memory_order_relaxed);
    kumiko::open_url(
        "https://example.com/outer", [&](std::string error) {
          record_outer(std::move(error));
          inner.returned.store(false, std::memory_order_relaxed);
          kumiko::open_url("https://example.com/inner", callback_for(inner));
          inner.returned.store(true, std::memory_order_release);
        });
    outer.returned.store(true, std::memory_order_release);
    const bool got = pump_until([&] {
      return outer.calls.load(std::memory_order_acquire) >= 1 &&
             inner.calls.load(std::memory_order_acquire) >= 1;
    });
    settle_ui();
    check(got, "callback reentry: callbacks ran");
    check_completion(outer, true, "callback reentry outer");
    check_completion(inner, true, "callback reentry inner");
    check(seen.size() == 2 &&
              has_line(seen, "https://example.com/outer") &&
              has_line(seen, "https://example.com/inner"),
          "callback reentry: both links reached platform hook");
  }

  kumiko::detail::set_open_url_test_hook({});
  {
    // No test hook. Empty URL fails inside platform handling without opening
    // a browser; the callback must survive the hook check.
    Completion c;
    const std::array<const void*, 4> padding{&c, &c, &c, &c};
    auto record = callback_for(c);
    c.returned.store(false, std::memory_order_relaxed);
    kumiko::platform::open_url_platform(
        "", [record = std::move(record), padding](std::string error) mutable {
          if (padding[0] != padding[1] || padding[2] != padding[3]) return;
          record(std::move(error));
        });
    c.returned.store(true, std::memory_order_release);
    const bool got = pump_until([&] {
      return c.calls.load(std::memory_order_acquire) >= 1;
    }, 10000);
    settle_ui();
    check(got, "no-hook platform callback: callback ran");
    check_completion(c, false, "no-hook platform callback");
  }
}

#endif

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
#if defined(KUMIKOKIT_TEST_OPEN_URL_UNIX)
  run_unix_tests();
#else
  run_hook_tests();
#endif
  if (g_failures == 0) std::printf("open_url_test: all checks passed\n");
  return g_failures == 0 ? 0 : 1;
}
