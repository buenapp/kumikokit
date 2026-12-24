// Verifies the public file-dialog types, defaults and symbol linkage
// without presenting any interactive dialog.

#include <cstdio>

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
}  // namespace

int main(int argc, char**) {
  kumiko::OpenFileDialogOptions opts;
  check(opts.title == "Open File", "default title is Open File");
  check(opts.initial_directory.empty() && opts.initial_file.empty() &&
            opts.filters.empty(),
        "default initial directory/file and filters are empty");
  opts.filters.push_back({"Keys", {"*.pem", "*.key"}});
  check(opts.filters[0].patterns.size() == 2, "filter patterns stored");
  kumiko::FileDialogResult r;
  check(r.path.empty() && r.error.empty(), "default result is empty");

  if (argc == 999) kumiko::show_open_file_dialog(opts, [](auto) {});
  check(true, "show_open_file_dialog symbol linked");
  std::printf("RESULT: %s\n", g_failures == 0 ? "OK" : "FAIL");
  return g_failures == 0 ? 0 : 1;
}
