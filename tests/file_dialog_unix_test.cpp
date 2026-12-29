// Non-interactive Unix file dialog tests using fake zenity/kdialog scripts on
// PATH. Covers argv/filter encoding, cancel vs failure results, exact path
// parsing, single-dialog reservation (including cross-thread callers),
// reopening from a callback, and real process exit with a live helper.

#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "kumikokit/app.h"
#include "kumikokit/file_dialog.h"

namespace {

int g_failures = 0;

void check(bool ok, const char* what) {
  if (ok) {
    std::printf("PASS: %s\n", what);
  } else {
    std::printf("FAIL: %s\n", what);
    ++g_failures;
  }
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

bool has_line(const std::vector<std::string>& lines, const std::string& want) {
  for (const auto& l : lines) {
    if (l == want) return true;
  }
  return false;
}

// Parses complete PID lines written by race helpers. A trailing partial line
// from a helper killed mid-write is ignored; malformed complete lines yield -1
// so the caller fails the strict orphan check.
std::vector<long> complete_helper_pids(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  const std::string content((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
  std::vector<long> pids;
  size_t start = 0;
  while (true) {
    const size_t newline = content.find('\n', start);
    if (newline == std::string::npos) break;
    const std::string line = content.substr(start, newline - start);
    start = newline + 1;
    if (line.empty()) continue;
    char* end = nullptr;
    errno = 0;
    const long pid = std::strtol(line.c_str(), &end, 10);
    if (errno != 0 || !end || *end != '\0' || pid <= 0)
      pids.push_back(-1);
    else
      pids.push_back(pid);
  }
  return pids;
}

void write_executable(const std::string& path, const std::string& body) {
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << body;
  }
  chmod(path.c_str(), 0755);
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

template <typename Fn>
bool pump_until(Fn&& done, int timeout_ms = 8000) {
  const auto start = std::chrono::steady_clock::now();
  while (true) {
    kumiko::detail::pump_loop_for_test(std::chrono::steady_clock::now());
    if (done()) return true;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - start)
                             .count();
    if (elapsed >= timeout_ms) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
}

}  // namespace

int main() {
  const char* tmpdir_env = std::getenv("TMPDIR");
  std::filesystem::path base =
      (tmpdir_env && *tmpdir_env)
          ? std::filesystem::path(tmpdir_env)
          : std::filesystem::temp_directory_path();
  std::error_code ec;
  std::filesystem::create_directories(base, ec);
  const std::string tmpl = (base / "kk-file-dialog-XXXXXX").string();
  std::vector<char> tbuf(tmpl.begin(), tmpl.end());
  tbuf.push_back('\0');
  char* made = mkdtemp(tbuf.data());
  if (!made) {
    std::perror("mkdtemp");
    return 1;
  }
  const std::string root = made;
  const std::string bin_dir = root + "/bin";
  std::filesystem::create_directories(bin_dir, ec);
  const std::string empty_dir = root + "/empty-bin";
  std::filesystem::create_directories(empty_dir, ec);

  const char* old_path_env = std::getenv("PATH");
  const std::string old_path = old_path_env ? old_path_env : "";
  const std::string sleep_bin = find_tool_in_path("sleep", old_path);
  if (sleep_bin.empty()) {
    std::fprintf(stderr, "sleep not found in PATH\n");
    return 1;
  }
  auto restore_full_path = [&] {
    setenv("PATH", (bin_dir + ":" + old_path).c_str(), 1);
  };
  restore_full_path();

  const std::string zenity_path = bin_dir + "/zenity";
  const std::string log_path = root + "/argv.log";
  const std::string chosen_path = root + "/my key file.pem";
  const std::string pwn_path = root + "/PWNED";

  // 1. Selected path and literal argv without shell interpretation.
  write_executable(
      zenity_path,
      "#!/bin/sh\nprintf '%s\\n' \"$@\" > '" + log_path + "'\n" +
          "printf '%s\\n' '" + chosen_path + "'\nexit 0\n");

  kumiko::OpenFileDialogOptions opts;
  opts.title = "Key's $(touch " + pwn_path + ") \"q\" & x";
  opts.initial_directory = root;
  opts.initial_file = "start.key";
  opts.filters.push_back({"Private keys", {"*.pem", "*.key"}});

  bool called1 = false;
  kumiko::FileDialogResult res1;
  kumiko::show_open_file_dialog(
      opts, [&](kumiko::FileDialogResult r) {
        called1 = true;
        res1 = std::move(r);
      });
  check(pump_until([&] { return called1; }), "zenity selection callback ran");
  check(res1.path == chosen_path && res1.error.empty(),
        "zenity selected path returned cleanly");
  check(!std::filesystem::exists(pwn_path),
        "shell metacharacters in title were not executed");
  const auto lines = read_lines(log_path);
  check(has_line(lines, "--title=" + opts.title),
        "literal --title argument reached helper via exec");
  check(has_line(lines, "--file-filter=Private keys | *.pem *.key") &&
            has_line(lines, "--file-filter=All files | *"),
        "filter arguments reached helper");

  // 2. Cancel (exit 1) -> empty path and no error.
  write_executable(zenity_path, "#!/bin/sh\nexit 1\n");
  bool called2 = false;
  kumiko::FileDialogResult res2;
  kumiko::show_open_file_dialog(
      {}, [&](kumiko::FileDialogResult r) {
        called2 = true;
        res2 = std::move(r);
      });
  check(pump_until([&] { return called2; }), "cancel callback ran");
  check(res2.path.empty() && res2.error.empty(),
        "cancel yields empty path without error");

  // 3. Concurrent dialogs: exactly one starts helper, others report busy.
  write_executable(
      zenity_path,
      "#!/bin/sh\n" + sleep_bin + " 0.3\nprintf '%s\\n' '" + chosen_path +
          "'\n");
  bool called3a = false, called3b = false;
  kumiko::FileDialogResult res3a, res3b;
  kumiko::show_open_file_dialog(
      {}, [&](kumiko::FileDialogResult r) { called3a = true; res3a = std::move(r); });
  kumiko::show_open_file_dialog(
      {}, [&](kumiko::FileDialogResult r) { called3b = true; res3b = std::move(r); });
  check(pump_until([&] { return called3b; }), "concurrent call rejected promptly");
  check(res3b.error.find("already open") != std::string::npos,
        "concurrent call reports already-open error");
  check(pump_until([&] { return called3a; }), "first dialog still completes");
  check(res3a.path == chosen_path,
        "first dialog result preserved after busy rejection");

  // 3b. Cross-thread simultaneous callers: one reservation wins atomically.
  {
    constexpr int kCallers = 8;
    std::vector<kumiko::FileDialogResult> results(kCallers);
    std::atomic<int> done{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (int i = 0; i < kCallers; ++i) {
      threads.emplace_back([&, i] {
        while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
        kumiko::show_open_file_dialog({}, [&, i](kumiko::FileDialogResult r) {
          results[static_cast<size_t>(i)] = std::move(r);
          done.fetch_add(1, std::memory_order_release);
        });
      });
    }
    go.store(true, std::memory_order_release);
    for (auto& t : threads) t.join();
    check(pump_until([&] { return done.load(std::memory_order_acquire) == kCallers; }),
          "all cross-thread concurrent callbacks delivered");
    int success_count = 0, busy_count = 0;
    for (const auto& r : results) {
      if (!r.path.empty() && r.error.empty()) ++success_count;
      if (r.error.find("already open") != std::string::npos) ++busy_count;
    }
    check(success_count == 1 && busy_count == kCallers - 1,
          "exactly one cross-thread dialog opened and rest reported busy");
  }

  // 3c. Reopening from inside the callback works (state cleared first).
  write_executable(zenity_path,
                   "#!/bin/sh\nprintf '%s\\n' '" + chosen_path + "'\n");
  bool inner_done = false;
  kumiko::FileDialogResult inner_res;
  kumiko::show_open_file_dialog(
      {}, [&](kumiko::FileDialogResult outer) {
        if (!outer.path.empty()) {
          kumiko::show_open_file_dialog(
              {}, [&](kumiko::FileDialogResult r) {
                inner_res = std::move(r);
                inner_done = true;
              });
        }
      });
  check(pump_until([&] { return inner_done; }) &&
            inner_res.path == chosen_path && inner_res.error.empty(),
        "dialog reopens cleanly from inside completion callback");

  // 4. No helper on PATH -> clear error result, then restore PATH.
  setenv("PATH", empty_dir.c_str(), 1);
  bool called5 = false;
  kumiko::FileDialogResult res5;
  kumiko::show_open_file_dialog(
      {}, [&](kumiko::FileDialogResult r) {
        called5 = true;
        res5 = std::move(r);
      });
  check(pump_until([&] { return called5; }), "missing helper callback ran");
  check(res5.path.empty() &&
            res5.error.find("No system file dialog") != std::string::npos,
        "missing helper reports clear error");
  restore_full_path();

  // 5. Helper non-cancel failure exit code (255) and signal death -> error.
  write_executable(zenity_path, "#!/bin/sh\nexit 255\n");
  bool fail_called = false;
  kumiko::FileDialogResult fail_res;
  kumiko::show_open_file_dialog({}, [&](kumiko::FileDialogResult r) {
    fail_called = true;
    fail_res = std::move(r);
  });
  check(pump_until([&] { return fail_called; }) &&
            fail_res.path.empty() &&
            fail_res.error.find("255") != std::string::npos,
        "helper exit code 255 reported as error, not cancel");

  write_executable(zenity_path, "#!/bin/sh\nkill -9 $$\n");
  bool sig_called = false;
  kumiko::FileDialogResult sig_res;
  kumiko::show_open_file_dialog({}, [&](kumiko::FileDialogResult r) {
    sig_called = true;
    sig_res = std::move(r);
  });
  check(pump_until([&] { return sig_called; }) && sig_res.path.empty() &&
            sig_res.error.find("signal") != std::string::npos,
        "helper killed by signal reported as error, not cancel");

  // 6. Legal filename ending in newline keeps that byte (only framing stripped).
  write_executable(zenity_path, "#!/bin/sh\nprintf '/tmp/trail\\n\\n'\n");
  bool nl_called = false;
  kumiko::FileDialogResult nl_res;
  kumiko::show_open_file_dialog({}, [&](kumiko::FileDialogResult r) {
    nl_called = true;
    nl_res = std::move(r);
  });
  check(pump_until([&] { return nl_called; }) &&
            nl_res.path == std::string("/tmp/trail\n") && nl_res.error.empty(),
        "filename trailing newline preserved while framing newline stripped");

  // 6b. Legal filename ending in carriage return keeps '\r' (only LF framing).
  write_executable(zenity_path, "#!/bin/sh\nprintf '/tmp/crpath\\r\\n'\n");
  bool cr_called = false;
  kumiko::FileDialogResult cr_res;
  kumiko::show_open_file_dialog({}, [&](kumiko::FileDialogResult r) {
    cr_called = true;
    cr_res = std::move(r);
  });
  check(pump_until([&] { return cr_called; }) &&
            cr_res.path == std::string("/tmp/crpath\r") && cr_res.error.empty(),
        "filename trailing carriage return preserved (only framing LF removed)");

  // 6c. Closed stdin/stdout layouts: pipe fds can land on 0 and/or 1. Child
  // reports result via _exit code only (its own stdout is closed).
  write_executable(zenity_path, "#!/bin/sh\nprintf '/tmp/fd-layout.sock\\n'\n");
  for (int close_stdin_too = 0; close_stdin_too <= 1; ++close_stdin_too) {
    fflush(nullptr);
    const pid_t fd_child = fork();
    check(fd_child >= 0, "fork for closed-fd child succeeded");
    if (fd_child == 0) {
      if (close_stdin_too) close(0);
      close(1);
      bool got = false;
      bool ok = false;
      kumiko::show_open_file_dialog({}, [&](kumiko::FileDialogResult r) {
        ok = (r.path == "/tmp/fd-layout.sock" && r.error.empty());
        got = true;
      });
      const auto dl = std::chrono::steady_clock::now() +
                      std::chrono::milliseconds(4000);
      while (!got && std::chrono::steady_clock::now() < dl) {
        kumiko::detail::pump_loop_for_test(std::chrono::steady_clock::now());
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      _exit(got && ok ? 0 : 43);
    }
    int st = 0;
    pid_t w = 0;
    do {
      w = waitpid(fd_child, &st, 0);
    } while (w < 0 && errno == EINTR);
    check(w == fd_child && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          close_stdin_too
              ? "dialog works when caller has fds 0 and 1 closed"
              : "dialog works when caller has fd 1 closed");
  }

  // 6d. Direct helper exits after printing selection while a background
  // grandchild keeps stdout write end open: must still complete promptly
  // while that grandchild is verifiably still alive.
  const std::string bg_pid_file = root + "/bg-holder-pid.txt";
  write_executable(
      zenity_path,
      "#!/bin/sh\n" + sleep_bin + " 5 &\nprintf '%s\\n' \"$!\" > '" +
          bg_pid_file + "'\nprintf '%s\\n' '" + chosen_path + "'\nexit 0\n");
  bool bg_called = false;
  kumiko::FileDialogResult bg_res;
  kumiko::show_open_file_dialog({}, [&](kumiko::FileDialogResult r) {
    bg_called = true;
    bg_res = std::move(r);
  });
  const bool bg_completed =
      pump_until([&] { return bg_called; }, 2000) &&
      bg_res.path == chosen_path && bg_res.error.empty();
  long bg_pid = -1;
  if (bg_completed) {
    std::ifstream in(bg_pid_file);
    in >> bg_pid;
  }
  check(bg_completed && bg_pid > 0 && kill(static_cast<pid_t>(bg_pid), 0) == 0,
        "dialog completes while pipe-holding background process is still alive");

  // 7. Oversized output (>64 KiB) fails cleanly without pipe deadlock.
  write_executable(
      zenity_path,
      "#!/bin/sh\ni=0\nwhile [ $i -lt 18000 ]; do printf aaaa; i=$((i+1)); "
      "done\n");
  bool big_called = false;
  kumiko::FileDialogResult big_res;
  kumiko::show_open_file_dialog({}, [&](kumiko::FileDialogResult r) {
    big_called = true;
    big_res = std::move(r);
  });
  check(pump_until([&] { return big_called; }) && big_res.path.empty() &&
            !big_res.error.empty(),
        "oversized helper output reported as error without deadlock");

  // 8. kdialog filter serialization and exit codes (PATH without zenity).
  const std::string kd_dir = root + "/kd-bin";
  std::filesystem::create_directories(kd_dir, ec);
  const std::string kdialog_path = kd_dir + "/kdialog";
  const std::string kd_log = root + "/kd-argv.log";
  setenv("PATH", kd_dir.c_str(), 1);

  write_executable(
      kdialog_path,
      "#!/bin/sh\nprintf '%s\\n' \"$@\" > '" + kd_log + "'\n" +
          "printf '%s\\n' '" + chosen_path + "'\nexit 0\n");
  std::filesystem::remove(kd_log, ec);
  kumiko::OpenFileDialogOptions kd_opts;
  kd_opts.filters.push_back({"Private keys", {"*.pem", "*.key"}});
  kd_opts.filters.push_back({"Certificates", {"*.crt"}});
  bool kd_called = false;
  kumiko::FileDialogResult kd_res;
  kumiko::show_open_file_dialog(kd_opts, [&](kumiko::FileDialogResult r) {
    kd_called = true;
    kd_res = std::move(r);
  });
  check(pump_until([&] { return kd_called; }) &&
            kd_res.path == chosen_path && kd_res.error.empty(),
        "kdialog selection returned cleanly");
  const auto kd_lines = read_lines(kd_log);
  check(has_line(kd_lines,
                 "Private keys (*.pem *.key) | Certificates (*.crt) | "
                 "All files (*)") &&
            has_line(kd_lines, "--"),
        "kdialog filter uses Qt label(patterns) groups and -- separator");

  // 8b. Labels containing '|', ';;' or backslash escapes and patterns with
  // ';;' or '\' cannot break kdialog/Qt delimiter parsing; such patterns are
  // skipped (advisory). Assert exact sanitized filter string on a fresh log.
  kd_opts.filters = {
      {"Keys|certs", {"*.pem", "a|b", "a;;b", "*.x\\ny", "*.key"}},
  };
  kd_opts.title = "kdialog filter delimiter label";
  std::filesystem::remove(kd_log, ec);
  bool kd_san = false;
  kumiko::FileDialogResult kd_san_res;
  kumiko::show_open_file_dialog(kd_opts, [&](kumiko::FileDialogResult r) {
    kd_san = true;
    kd_san_res = std::move(r);
  });
  check(pump_until([&] { return kd_san; }) && kd_san_res.error.empty(),
        "kdialog call with delimiter-rich label completes");
  const auto kd_san_lines = read_lines(kd_log);
  check(has_line(kd_san_lines,
                 "Keys certs (*.pem *.key) | All files (*)"),
        "kdialog exact sanitized label and skipped unsafe patterns match");

  write_executable(kdialog_path, "#!/bin/sh\nexit 1\n");
  bool kd_cancel = false;
  kumiko::FileDialogResult kd_cancel_res;
  kumiko::show_open_file_dialog({}, [&](kumiko::FileDialogResult r) {
    kd_cancel = true;
    kd_cancel_res = std::move(r);
  });
  check(pump_until([&] { return kd_cancel; }) && kd_cancel_res.path.empty() &&
            kd_cancel_res.error.empty(),
        "kdialog cancel (exit 1) yields empty result without error");

  write_executable(kdialog_path, "#!/bin/sh\nexit 2\n");
  bool kd_err = false;
  kumiko::FileDialogResult kd_err_res;
  kumiko::show_open_file_dialog({}, [&](kumiko::FileDialogResult r) {
    kd_err = true;
    kd_err_res = std::move(r);
  });
  check(pump_until([&] { return kd_err; }) && kd_err_res.path.empty() &&
            !kd_err_res.error.empty(),
        "kdialog exit code 2 reported as error");

  // 8c. Zenity label with '|' stays in label portion, pipe pattern skipped.
  restore_full_path();
  write_executable(
      zenity_path,
      "#!/bin/sh\nprintf '%s\\n' \"$@\" > '" + log_path + "'\n" +
          "printf '%s\\n' '" + chosen_path + "'\nexit 0\n");
  kumiko::OpenFileDialogOptions z_opts;
  z_opts.filters.push_back({"Keys | certs", {"*.pem", "a|b"}});
  bool z_san = false;
  kumiko::show_open_file_dialog(z_opts, [&](kumiko::FileDialogResult r) {
    z_san = (r.path == chosen_path && r.error.empty());
  });
  check(pump_until([&] { return z_san; }) &&
            has_line(read_lines(log_path), "--file-filter=Keys / certs | *.pem"),
        "zenity label pipe sanitized without breaking filter pattern field");

  // 8d. Save dialog via zenity: args, filters, suggested and non-Latin names.
  const std::string save_chosen = root + "/dir.with.dot/отчёт файл.out";
  write_executable(
      zenity_path,
      "#!/bin/sh\nprintf '%s\\n' \"$@\" > '" + log_path + "'\n" +
          "printf '%s\\n' '" + save_chosen + "'\nexit 0\n");
  std::filesystem::remove(log_path, ec);
  kumiko::SaveFileDialogOptions save_opts;
  save_opts.title = "Save Report";
  save_opts.initial_directory = root;
  save_opts.initial_file = "отчёт черновик.out";
  save_opts.filters.push_back({"Reports", {"*.out", "*.txt"}});
  save_opts.default_extension = ".out";
  bool save_called = false;
  kumiko::FileDialogResult save_res;
  kumiko::show_save_file_dialog(save_opts, [&](kumiko::FileDialogResult r) {
    save_called = true;
    save_res = std::move(r);
  });
  check(pump_until([&] { return save_called; }) &&
            save_res.path == save_chosen && save_res.error.empty() &&
            !save_res.overwrite_unprompted,
        "zenity save selection returned non-Latin path cleanly");
  const auto save_lines = read_lines(log_path);
  check(has_line(save_lines, "--file-selection") &&
            has_line(save_lines, "--save") &&
            has_line(save_lines, "--confirm-overwrite"),
        "zenity save uses --save and --confirm-overwrite");
  check(has_line(save_lines, "--title=Save Report") &&
            has_line(save_lines,
                     "--filename=" + root + "/" + save_opts.initial_file),
        "zenity save passes title and suggested non-Latin name");
  check(has_line(save_lines, "--file-filter=Reports | *.out *.txt") &&
            has_line(save_lines, "--file-filter=All files | *"),
        "zenity save passes filters and all-files option");

  // 8e. Default extension integration and existing file after extension.
  std::filesystem::create_directories(root + "/dir.with.dot", ec);
  auto run_zenity_save = [&](const kumiko::SaveFileDialogOptions& o,
                             const std::string& output,
                             kumiko::FileDialogResult* out) {
    write_executable(zenity_path,
                     "#!/bin/sh\nprintf '%s\\n' '" + output + "'\nexit 0\n");
    bool called = false;
    kumiko::show_save_file_dialog(o, [&](kumiko::FileDialogResult r) {
      *out = std::move(r);
      called = true;
    });
    return pump_until([&] { return called; });
  };
  const std::string ext_base = root + "/dir.with.dot/notes";
  kumiko::SaveFileDialogOptions ext_opts;
  ext_opts.default_extension = ".txt";
  kumiko::FileDialogResult ext_res_dot;
  check(run_zenity_save(ext_opts, ext_base, &ext_res_dot) &&
            ext_res_dot.path == ext_base + ".txt" &&
            ext_res_dot.error.empty() && !ext_res_dot.overwrite_unprompted,
        "save default extension with leading dot appended");
  ext_opts.default_extension = "txt";
  kumiko::FileDialogResult ext_res_plain;
  check(run_zenity_save(ext_opts, ext_base, &ext_res_plain) &&
            ext_res_plain.path == ext_base + ".txt" &&
            ext_res_plain.error.empty() && !ext_res_plain.overwrite_unprompted,
        "save default extension without dot appended");
  {
    std::ofstream existing(ext_base + ".txt");
    existing << "existing";
  }
  ext_opts.default_extension = ".txt";
  kumiko::FileDialogResult ext_res_existing;
  check(run_zenity_save(ext_opts, ext_base, &ext_res_existing) &&
            ext_res_existing.path == ext_base + ".txt" &&
            ext_res_existing.error.empty() &&
            ext_res_existing.overwrite_unprompted,
        "existing file hit only after adding extension is flagged");
  const std::string archive_path = root + "/archive.tar.gz";
  {
    std::ofstream existing(archive_path);
    existing << "archive";
  }
  kumiko::SaveFileDialogOptions archive_opts;
  archive_opts.default_extension = ".txt";
  kumiko::FileDialogResult archive_res;
  check(run_zenity_save(archive_opts, archive_path, &archive_res) &&
            archive_res.path == archive_path && archive_res.error.empty() &&
            !archive_res.overwrite_unprompted,
        "compound extension stays and prompted overwrite is not flagged");

  // 8f. Save cancel, missing helper and helper failure.
  write_executable(zenity_path, "#!/bin/sh\nexit 1\n");
  bool save_cancel = false;
  kumiko::FileDialogResult save_cancel_res;
  kumiko::show_save_file_dialog(
      {}, [&](kumiko::FileDialogResult r) {
        save_cancel = true;
        save_cancel_res = std::move(r);
      });
  check(pump_until([&] { return save_cancel; }) &&
            save_cancel_res.path.empty() && save_cancel_res.error.empty() &&
            !save_cancel_res.overwrite_unprompted,
        "save cancel yields empty result without error");

  setenv("PATH", empty_dir.c_str(), 1);
  bool save_missing = false;
  kumiko::FileDialogResult save_missing_res;
  kumiko::show_save_file_dialog(
      {}, [&](kumiko::FileDialogResult r) {
        save_missing = true;
        save_missing_res = std::move(r);
      });
  check(pump_until([&] { return save_missing; }) &&
            save_missing_res.path.empty() &&
            save_missing_res.error.find("No system file dialog") !=
                std::string::npos &&
            !save_missing_res.overwrite_unprompted,
        "save missing helper reports clear error");
  restore_full_path();

  write_executable(zenity_path, "#!/bin/sh\nexit 255\n");
  bool save_fail = false;
  kumiko::FileDialogResult save_fail_res;
  kumiko::show_save_file_dialog(
      {}, [&](kumiko::FileDialogResult r) {
        save_fail = true;
        save_fail_res = std::move(r);
      });
  check(pump_until([&] { return save_fail; }) &&
            save_fail_res.path.empty() &&
            save_fail_res.error.find("255") != std::string::npos &&
            !save_fail_res.overwrite_unprompted,
        "save helper failure reported as error");

  // 8g. kdialog save args, suggested name, filters, and missing prompt flag.
  setenv("PATH", kd_dir.c_str(), 1);
  const std::string kd_save_existing = root + "/kd-existing.bin";
  {
    std::ofstream existing(kd_save_existing);
    existing << "old";
  }
  write_executable(
      kdialog_path,
      "#!/bin/sh\nprintf '%s\\n' \"$@\" > '" + kd_log + "'\n" +
          "printf '%s\\n' '" + kd_save_existing + "'\nexit 0\n");
  std::filesystem::remove(kd_log, ec);
  kumiko::SaveFileDialogOptions kd_save_opts;
  kd_save_opts.title = "KDE Save";
  kd_save_opts.initial_directory = root;
  kd_save_opts.initial_file = "suggested name.bin";
  kd_save_opts.filters.push_back({"Binary", {"*.bin"}});
  bool kd_save_done = false;
  kumiko::FileDialogResult kd_save_res;
  kumiko::show_save_file_dialog(
      kd_save_opts, [&](kumiko::FileDialogResult r) {
        kd_save_done = true;
        kd_save_res = std::move(r);
      });
  check(pump_until([&] { return kd_save_done; }) &&
            kd_save_res.path == kd_save_existing &&
            kd_save_res.error.empty() &&
            !kd_save_res.overwrite_unprompted,
        "kdialog save existing path is prompted so not flagged");
  const auto kd_save_lines = read_lines(kd_log);
  check(has_line(kd_save_lines, "--getsavefilename") &&
            has_line(kd_save_lines, "--") &&
            has_line(kd_save_lines, root + "/suggested name.bin") &&
            has_line(kd_save_lines, "Binary (*.bin) | All files (*)") &&
            has_line(kd_save_lines, "--title") &&
            has_line(kd_save_lines, "KDE Save"),
        "kdialog save passes section, --, suggested name and filter");

  write_executable(kdialog_path, "#!/bin/sh\nexit 1\n");
  bool kd_save_cancel = false;
  kumiko::FileDialogResult kd_save_cancel_res;
  kumiko::show_save_file_dialog(
      {}, [&](kumiko::FileDialogResult r) {
        kd_save_cancel = true;
        kd_save_cancel_res = std::move(r);
      });
  check(pump_until([&] { return kd_save_cancel; }) &&
            kd_save_cancel_res.path.empty() &&
            kd_save_cancel_res.error.empty() &&
            !kd_save_cancel_res.overwrite_unprompted,
        "kdialog save cancel yields empty result without error");

  write_executable(kdialog_path, "#!/bin/sh\nexit 2\n");
  bool kd_save_err = false;
  kumiko::FileDialogResult kd_save_err_res;
  kumiko::show_save_file_dialog(
      {}, [&](kumiko::FileDialogResult r) {
        kd_save_err = true;
        kd_save_err_res = std::move(r);
      });
  check(pump_until([&] { return kd_save_err; }) &&
            kd_save_err_res.path.empty() &&
            !kd_save_err_res.error.empty() &&
            !kd_save_err_res.overwrite_unprompted,
        "kdialog save failure reported as error");

  // 8h. Suggested save names cannot become options or another folder.
  auto has_absolute_path_ending =
      [](const std::vector<std::string>& lines, const std::string& suffix) {
        for (const std::string& line : lines) {
          if (line.size() > suffix.size() && line.front() == '/' &&
              line.compare(line.size() - suffix.size(), suffix.size(),
                           suffix) == 0)
            return true;
        }
        return false;
      };
  restore_full_path();
  write_executable(
      zenity_path,
      "#!/bin/sh\nprintf '%s\\n' \"$@\" > '" + log_path + "'\n" +
          "printf '%s\\n' '" + chosen_path + "'\nexit 0\n");
  kumiko::SaveFileDialogOptions unsafe_opts;
  unsafe_opts.initial_directory = root;
  unsafe_opts.initial_file = "-danger|name\n/../outside";
  std::filesystem::remove(log_path, ec);
  bool unsafe_done = false;
  kumiko::show_save_file_dialog(
      unsafe_opts, [&](kumiko::FileDialogResult) { unsafe_done = true; });
  check(pump_until([&] { return unsafe_done; }),
        "zenity unsafe save suggestion completes");
  const auto unsafe_lines = read_lines(log_path);
  check(has_line(unsafe_lines, "--filename=" + root + "/outside") &&
            !has_line(unsafe_lines, "-danger|name\n/../outside"),
        "zenity save suggestion stays a leaf under start folder");

  unsafe_opts.initial_file = "bad|name\nline";
  std::filesystem::remove(log_path, ec);
  unsafe_done = false;
  kumiko::show_save_file_dialog(
      unsafe_opts, [&](kumiko::FileDialogResult) { unsafe_done = true; });
  check(pump_until([&] { return unsafe_done; }),
        "zenity save pipe/newline suggestion completes");
  const auto unsafe_lines2 = read_lines(log_path);
  check(has_line(unsafe_lines2, "--filename=" + root + "/bad_name_line"),
        "zenity save suggestion removes pipe and newline");

  unsafe_opts.initial_directory.clear();
  unsafe_opts.initial_file = "-dash";
  std::filesystem::remove(log_path, ec);
  unsafe_done = false;
  kumiko::show_save_file_dialog(
      unsafe_opts, [&](kumiko::FileDialogResult) { unsafe_done = true; });
  check(pump_until([&] { return unsafe_done; }),
        "zenity save dash suggestion completes");
  const auto unsafe_lines3 = read_lines(log_path);
  check(has_line(unsafe_lines3, "--filename=./-dash") &&
            !has_line(unsafe_lines3, "-dash"),
        "zenity save dash suggestion is not an option");

  unsafe_opts.initial_directory = root;
  unsafe_opts.initial_file = "back\\slash.txt";
  std::filesystem::remove(log_path, ec);
  unsafe_done = false;
  kumiko::show_save_file_dialog(
      unsafe_opts, [&](kumiko::FileDialogResult) { unsafe_done = true; });
  check(pump_until([&] { return unsafe_done; }),
        "zenity save backslash suggestion completes");
  const auto unsafe_lines4 = read_lines(log_path);
  check(has_line(unsafe_lines4,
                 "--filename=" + root + "/back\\slash.txt"),
        "POSIX save suggestion keeps backslash in the file name");

  setenv("PATH", kd_dir.c_str(), 1);
  write_executable(
      kdialog_path,
      "#!/bin/sh\nprintf '%s\\n' \"$@\" > '" + kd_log + "'\n" +
          "printf '%s\\n' '" + chosen_path + "'\nexit 0\n");
  unsafe_opts.initial_directory = root;
  unsafe_opts.initial_file = "-danger|name\n/../outside";
  std::filesystem::remove(kd_log, ec);
  unsafe_done = false;
  kumiko::show_save_file_dialog(
      unsafe_opts, [&](kumiko::FileDialogResult) { unsafe_done = true; });
  check(pump_until([&] { return unsafe_done; }),
        "kdialog unsafe save suggestion completes");
  const auto kd_unsafe_lines = read_lines(kd_log);
  check(has_line(kd_unsafe_lines, "--") &&
            has_line(kd_unsafe_lines, root + "/outside") &&
            !has_line(kd_unsafe_lines, "-danger|name\n/../outside"),
        "kdialog save suggestion stays a leaf after -- separator");

  unsafe_opts.initial_directory.clear();
  unsafe_opts.initial_file = "-dash";
  std::filesystem::remove(kd_log, ec);
  unsafe_done = false;
  kumiko::show_save_file_dialog(
      unsafe_opts, [&](kumiko::FileDialogResult) { unsafe_done = true; });
  check(pump_until([&] { return unsafe_done; }),
        "kdialog save dash suggestion completes");
  const auto kd_unsafe_lines2 = read_lines(kd_log);
  check(has_absolute_path_ending(kd_unsafe_lines2, "/-dash") &&
            !has_line(kd_unsafe_lines2, "-dash"),
        "kdialog save dash suggestion is absolute and not an option");

  unsafe_opts.initial_file = "untitled.txt";
  std::filesystem::remove(kd_log, ec);
  unsafe_done = false;
  kumiko::show_save_file_dialog(
      unsafe_opts, [&](kumiko::FileDialogResult) { unsafe_done = true; });
  check(pump_until([&] { return unsafe_done; }),
        "kdialog save bare suggestion completes");
  const auto kd_abs_lines = read_lines(kd_log);
  check(has_absolute_path_ending(kd_abs_lines, "/untitled.txt"),
        "kdialog save passes an absolute start path for bare hint");

  // 8i. One dialog slot is shared between open and save in both directions.
  restore_full_path();
  write_executable(
      zenity_path,
      "#!/bin/sh\n" + sleep_bin + " 0.3\nprintf '%s\\n' '" + chosen_path +
          "'\n");
  bool busy_save_done = false, busy_open_done = false;
  kumiko::FileDialogResult busy_save_res, busy_open_res;
  kumiko::show_save_file_dialog(
      {}, [&](kumiko::FileDialogResult r) {
        busy_save_done = true;
        busy_save_res = std::move(r);
      });
  kumiko::show_open_file_dialog(
      {}, [&](kumiko::FileDialogResult r) {
        busy_open_done = true;
        busy_open_res = std::move(r);
      });
  check(pump_until([&] { return busy_open_done; }) &&
            busy_open_res.path.empty() &&
            busy_open_res.error.find("already open") != std::string::npos &&
            !busy_open_res.overwrite_unprompted,
        "open dialog rejected while save dialog is open");
  check(pump_until([&] { return busy_save_done; }) &&
            busy_save_res.path == chosen_path && busy_save_res.error.empty(),
        "save dialog completes after rejected open");

  bool busy_open2_done = false, busy_save2_done = false;
  kumiko::FileDialogResult busy_open2_res, busy_save2_res;
  kumiko::show_open_file_dialog(
      {}, [&](kumiko::FileDialogResult r) {
        busy_open2_done = true;
        busy_open2_res = std::move(r);
      });
  kumiko::show_save_file_dialog(
      {}, [&](kumiko::FileDialogResult r) {
        busy_save2_done = true;
        busy_save2_res = std::move(r);
      });
  check(pump_until([&] { return busy_save2_done; }) &&
            busy_save2_res.path.empty() &&
            busy_save2_res.error.find("already open") != std::string::npos &&
            !busy_save2_res.overwrite_unprompted,
        "save dialog rejected while open dialog is open");
  check(pump_until([&] { return busy_open2_done; }) &&
            busy_open2_res.path == chosen_path &&
            busy_open2_res.error.empty(),
        "open dialog completes after rejected save");

  // 9. Sensitivity control + live helper at process exit. Helper holds a
  // FIFO it opened O_RDWR on fd 3 and blocks in shell builtin `read` on that
  // fd: with no writer line sent, it cannot exit on its own (unlike sleep
  // exiting early or /usr/bin/false). Only an external kill ends it.
  const std::string exit_bin = root + "/exit-bin";
  std::filesystem::create_directories(exit_bin, ec);
  const std::string ready_file = root + "/helper-ready.marker";
  const std::string pid_file = root + "/helper-pid.txt";
  const std::string fifo_path = root + "/release.fifo";
  check(mkfifo(fifo_path.c_str(), 0600) == 0, "created helper FIFO");
  const std::string helper_script = exit_bin + "/zenity";
  write_executable(
      helper_script,
      "#!/bin/sh\nexec 3<> '" + fifo_path + "'\n" +
          "printf '%s\\n' \"$$\" > '" + pid_file + "'\n" +
          "printf 'ready\\n' > '" + ready_file + "'\nread -r _line <&3\n");

  // Sensitivity control: run helper directly without Kumiko, confirm it is
  // still alive 300 ms after writing its ready marker, then SIGKILL it.
  {
    fflush(nullptr);
    const pid_t ctrl = fork();
    check(ctrl >= 0, "fork for helper control succeeded");
    if (ctrl == 0) {
      execl(helper_script.c_str(), "zenity", static_cast<char*>(nullptr));
      _exit(127);
    }
    bool ctrl_ready = false;
    const auto cdl = std::chrono::steady_clock::now() +
                     std::chrono::milliseconds(3000);
    while (std::chrono::steady_clock::now() < cdl) {
      if (std::filesystem::exists(ready_file)) {
        ctrl_ready = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    int cst = 0;
    const pid_t cw = ctrl > 0 ? waitpid(ctrl, &cst, WNOHANG) : -1;
    // waitpid WNOHANG returning 0 (not a zombie/exited process) proves alive.
    const bool ctrl_alive = cw == 0;
    if (ctrl_alive) kill(ctrl, SIGKILL);
    while (waitpid(ctrl, &cst, 0) < 0 && errno == EINTR) {
    }
    check(ctrl_ready && ctrl_alive,
          "FIFO-blocked helper stays alive until killed (test sensitivity)");
    std::filesystem::remove(ready_file, ec);
    std::filesystem::remove(pid_file, ec);
  }

  fflush(nullptr);
  const auto exit_start = std::chrono::steady_clock::now();
  const pid_t exit_child = fork();
  check(exit_child >= 0, "fork for exit test succeeded");
  if (exit_child == 0) {
    setenv("PATH", exit_bin.c_str(), 1);
    kumiko::show_open_file_dialog({}, [](kumiko::FileDialogResult) {});
    const auto child_deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(4000);
    while (std::chrono::steady_clock::now() < child_deadline) {
      if (std::filesystem::exists(ready_file)) {
        std::ifstream pin(pid_file);
        long hp = -1;
        pin >> hp;
        // Helper must still be present at the instant exit() begins.
        if (hp > 0 && kill(static_cast<pid_t>(hp), 0) == 0) std::exit(0);
        _exit(43);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    _exit(42);  // helper never started: fail parent check loudly
  }

  int exit_status = 0;
  pid_t wrc = 0;
  while (std::chrono::steady_clock::now() - exit_start <
         std::chrono::seconds(8)) {
    wrc = waitpid(exit_child, &exit_status, WNOHANG);
    if (wrc == exit_child) break;
    if (wrc < 0) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  if (wrc != exit_child && exit_child > 0) {
    kill(exit_child, SIGKILL);
    while (waitpid(exit_child, &exit_status, 0) < 0 && errno == EINTR) {
    }
  }
  const auto exit_elapsed_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - exit_start)
          .count();
  check(wrc == exit_child && WIFEXITED(exit_status) &&
            WEXITSTATUS(exit_status) == 0 && exit_elapsed_ms < 8000,
        "exit with confirmed live helper exits cleanly and promptly");

  // Confirm the 30-second helper was actually terminated and reaped, not
  // left running as an orphan.
  std::ifstream pid_in(pid_file);
  long helper_pid = -1;
  pid_in >> helper_pid;
  bool helper_gone = false;
  if (helper_pid > 0) {
    const auto h_deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
    while (std::chrono::steady_clock::now() < h_deadline) {
      if (kill(static_cast<pid_t>(helper_pid), 0) != 0 && errno == ESRCH) {
        helper_gone = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }
  check(helper_gone, "in-flight helper process killed at shutdown and not orphaned");

  // 9b. App exit while a save dialog helper is still open: same shutdown kill
  // and reap guarantee as the open dialog.
  std::filesystem::remove(ready_file, ec);
  std::filesystem::remove(pid_file, ec);
  fflush(nullptr);
  const auto save_exit_start = std::chrono::steady_clock::now();
  const pid_t save_exit_child = fork();
  check(save_exit_child >= 0, "fork for save exit test succeeded");
  if (save_exit_child == 0) {
    setenv("PATH", exit_bin.c_str(), 1);
    kumiko::show_save_file_dialog({}, [](kumiko::FileDialogResult) {});
    const auto child_deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(4000);
    while (std::chrono::steady_clock::now() < child_deadline) {
      if (std::filesystem::exists(ready_file)) {
        std::ifstream pin(pid_file);
        long hp = -1;
        pin >> hp;
        if (hp > 0 && kill(static_cast<pid_t>(hp), 0) == 0) std::exit(0);
        _exit(43);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    _exit(42);
  }

  int save_exit_status = 0;
  pid_t save_wrc = 0;
  while (std::chrono::steady_clock::now() - save_exit_start <
         std::chrono::seconds(8)) {
    save_wrc = waitpid(save_exit_child, &save_exit_status, WNOHANG);
    if (save_wrc == save_exit_child) break;
    if (save_wrc < 0) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  if (save_wrc != save_exit_child && save_exit_child > 0) {
    kill(save_exit_child, SIGKILL);
    while (waitpid(save_exit_child, &save_exit_status, 0) < 0 && errno == EINTR) {
    }
  }
  const auto save_exit_elapsed_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - save_exit_start)
          .count();
  check(save_wrc == save_exit_child && WIFEXITED(save_exit_status) &&
            WEXITSTATUS(save_exit_status) == 0 &&
            save_exit_elapsed_ms < 8000,
        "exit with live save helper exits cleanly and promptly");

  std::ifstream save_pid_in(pid_file);
  long save_helper_pid = -1;
  save_pid_in >> save_helper_pid;
  bool save_helper_gone = false;
  if (save_helper_pid > 0) {
    const auto h_deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
    while (std::chrono::steady_clock::now() < h_deadline) {
      if (kill(static_cast<pid_t>(save_helper_pid), 0) != 0 &&
          errno == ESRCH) {
        save_helper_gone = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }
  check(save_helper_gone,
        "in-flight save helper killed at shutdown and not orphaned");

  // 10. Race hammer: another thread calls std::exit(0) while main thread of
  // the child is repeatedly launching file dialogs. Must never orphan a live
  // helper past exit, miss an unpublished worker, or terminate abnormally.
  // Even tries wait until the helper has published a live PID before exiting,
  // guaranteeing a real helper at exit even on slow startup. Odd tries exit at
  // varied early delays and do not require a helper to have started.
  const std::string race_bin = root + "/race-bin";
  std::filesystem::create_directories(race_bin, ec);
  bool all_races_ok = true;
  int total_spawned_helpers = 0;
  for (int iter = 0; iter < 8; ++iter) {
    const std::string iter_pids = root + "/race-pids-" +
                                  std::to_string(iter) + ".txt";
    write_executable(
        (race_bin + "/zenity"),
        "#!/bin/sh\nprintf '%s\\n' \"$$\" >> '" + iter_pids + "'\nexec " +
            sleep_bin + " 10\n");
    fflush(nullptr);
    const pid_t rc_child = fork();
    if (rc_child < 0) {
      all_races_ok = false;
      continue;
    }
    if (rc_child == 0) {
      setenv("PATH", race_bin.c_str(), 1);
      const bool wait_for_helper = (iter % 2) == 0;
      using Micros = std::chrono::microseconds;
      const std::array<Micros, 4> early_delays{Micros{0}, Micros{250},
                                               Micros{1000}, Micros{3000}};
      const Micros early_delay = early_delays[static_cast<size_t>(iter / 2)];
      std::thread exit_thread([iter_pids, wait_for_helper, early_delay] {
        if (wait_for_helper) {
          const auto deadline =
              std::chrono::steady_clock::now() + std::chrono::seconds(4);
          while (std::chrono::steady_clock::now() < deadline) {
            const auto pids = complete_helper_pids(iter_pids);
            if (!pids.empty() && pids.back() > 0 &&
                kill(static_cast<pid_t>(pids.back()), 0) == 0)
              std::exit(0);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
          }
          std::exit(45);  // helper never became live: fail parent check
        }
        if (early_delay.count() > 0)
          std::this_thread::sleep_for(early_delay);
        std::exit(0);
      });
      exit_thread.detach();
      for (;;) {
        if (iter % 2 == 0) {
          kumiko::show_open_file_dialog({}, [](kumiko::FileDialogResult) {});
        } else {
          kumiko::show_save_file_dialog({}, [](kumiko::FileDialogResult) {});
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
    int rst = 0;
    pid_t rw = 0;
    const auto rdl = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    while (std::chrono::steady_clock::now() < rdl) {
      rw = waitpid(rc_child, &rst, WNOHANG);
      if (rw == rc_child || rw < 0) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (rw != rc_child) {
      kill(rc_child, SIGKILL);
      while (waitpid(rc_child, &rst, 0) < 0 && errno == EINTR) {
      }
      all_races_ok = false;
    } else if (!WIFEXITED(rst) || WEXITSTATUS(rst) != 0) {
      all_races_ok = false;
    }
    // Child exited and reaped its own workers' helpers before exit; verify
    // none of the helper PIDs recorded by this run survived as orphans.
    for (const long hp : complete_helper_pids(iter_pids)) {
      total_spawned_helpers++;
      if (hp <= 0) {
        all_races_ok = false;
        continue;
      }
      bool gone = false;
      const auto gdl = std::chrono::steady_clock::now() +
                       std::chrono::milliseconds(1000);
      while (std::chrono::steady_clock::now() < gdl) {
        if (kill(static_cast<pid_t>(hp), 0) != 0 && errno == ESRCH) {
          gone = true;
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      if (!gone) all_races_ok = false;
    }
  }
  check(all_races_ok && total_spawned_helpers >= 1,
        "concurrent exit/launch spawns real helpers cleanly with no orphans");

  setenv("PATH", old_path.c_str(), 1);
  std::filesystem::remove_all(root, ec);
  std::printf("RESULT: %s\n", g_failures == 0 ? "OK" : "FAIL");
  return g_failures == 0 ? 0 : 1;
}
