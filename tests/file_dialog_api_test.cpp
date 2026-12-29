// Verifies the public file-dialog types, defaults, path/overwrite helpers and
// symbol linkage without presenting any interactive dialog.

#include <cstdio>
#include <string>

#include "kumikokit/file_dialog.h"
#include "platform/file_dialog_common.h"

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

  kumiko::SaveFileDialogOptions save_opts;
  check(save_opts.title == "Save File", "save default title is Save File");
  check(save_opts.initial_directory.empty() &&
            save_opts.initial_file.empty() && save_opts.filters.empty() &&
            save_opts.default_extension.empty(),
        "save default initial directory/file, filters and extension empty");
  save_opts.filters.push_back({"Documents", {"*.txt", "*.md"}});
  save_opts.default_extension = "txt";
  check(save_opts.filters[0].patterns.size() == 2 &&
            save_opts.default_extension == "txt",
        "save filter patterns and default extension stored");

  kumiko::FileDialogResult r;
  check(r.path.empty() && r.error.empty() && !r.overwrite_unprompted,
        "default result is empty and not an unprompted overwrite");
  kumiko::FileDialogResult legacy{{}, "text"};
  check(legacy.path.empty() && legacy.error == "text" &&
            !legacy.overwrite_unprompted,
        "aggregate initialization keeps overwrite_unprompted false");

  using kumiko::file_dialog_detail::apply_default_extension;
  using kumiko::file_dialog_detail::clean_suggested_file_name;
  using kumiko::file_dialog_detail::overwrite_unprompted;
  using kumiko::file_dialog_detail::windows_path_is_absolute;
  check(apply_default_extension("notes", ".txt") == "notes.txt",
        "extension with dot appended");
  check(apply_default_extension("notes", "txt") == "notes.txt",
        "extension without dot appended");
  check(apply_default_extension("notes.txt", ".md") == "notes.txt",
        "name that already has an extension stays");
  check(apply_default_extension(".profile", ".txt") == ".profile",
        "leading-dot name stays");
  check(apply_default_extension("archive.tar.gz", ".txt") == "archive.tar.gz",
        "compound extension stays");
  check(apply_default_extension("folder.with.dot/notes", ".txt") ==
            "folder.with.dot/notes.txt",
        "folder name with dot is not the file extension");
  check(apply_default_extension("/tmp/folder.with.dot/.profile", ".txt") ==
            "/tmp/folder.with.dot/.profile",
        "leading-dot file in dotted folder stays");
  check(apply_default_extension("C:\\folder.with.dot\\notes", "txt", true) ==
            "C:\\folder.with.dot\\notes.txt",
        "Windows separated path uses last component");
  check(apply_default_extension("/tmp/file.v1\\name", ".txt") ==
            "/tmp/file.v1\\name",
        "POSIX backslash stays part of the file name");
  check(apply_default_extension("notes", "") == "notes",
        "missing default extension leaves path");
  check(apply_default_extension("", ".txt").empty(),
        "empty path stays empty");

  check(clean_suggested_file_name("notes.txt", false) == "notes.txt",
        "clean suggestion keeps plain name");
  check(clean_suggested_file_name("/tmp/folder/notes.txt", false) ==
            "notes.txt",
        "clean suggestion keeps last POSIX component");
  check(clean_suggested_file_name("C:\\folder\\notes.txt", true) ==
            "notes.txt",
        "clean suggestion keeps last Windows component");
  check(clean_suggested_file_name("back\\slash.txt", false) ==
            "back\\slash.txt",
        "POSIX clean suggestion keeps backslash");
  check(clean_suggested_file_name("dir\\back\\slash.txt", true) ==
            "slash.txt",
        "Windows clean suggestion splits on backslash");
  check(clean_suggested_file_name("a:b", true) == "a_b" &&
            clean_suggested_file_name("what?", true) == "what_",
        "Windows invalid characters are replaced");
  check(clean_suggested_file_name("bad|name\nline", false) ==
            "bad_name_line",
        "pipe and newline are replaced");
  check(clean_suggested_file_name(".profile", false) == ".profile",
        "clean suggestion keeps leading-dot name");
  check(clean_suggested_file_name("..", false).empty() &&
            clean_suggested_file_name(".", true).empty(),
        "clean suggestion drops dot folders");
  check(clean_suggested_file_name("отчёт.txt", false) == "отчёт.txt",
        "clean suggestion keeps non-Latin bytes");

  check(windows_path_is_absolute("C:\\dir\\file.txt") &&
            windows_path_is_absolute("C:/dir/file.txt") &&
            windows_path_is_absolute("\\\\server\\share\\file.txt"),
        "Windows absolute paths recognized");
  check(!windows_path_is_absolute("there.txt") &&
            !windows_path_is_absolute("C:there.txt") &&
            !windows_path_is_absolute("\\there.txt"),
        "Windows relative paths rejected");

  check(!overwrite_unprompted("/d/a.txt", "/d/a.txt", true, true),
        "existing file with overwrite prompt is not unprompted");
  check(overwrite_unprompted("/d/a.txt", "/d/a.txt", false, true),
        "existing file with helper that does not ask is unprompted");
  check(overwrite_unprompted("/d/a", "/d/a.txt", true, true),
        "existing file hit after adding extension is unprompted");
  check(!overwrite_unprompted("/d/a", "/d/a.txt", true, false),
        "extension result that does not exist is clean");
  check(!overwrite_unprompted("/d/a", "/d/a.txt", false, false),
        "missing final file is clean");
  check(!overwrite_unprompted("", "", false, true),
        "empty path is never an overwrite");

  if (argc == 999) {
    kumiko::show_open_file_dialog(opts, [](auto) {});
    kumiko::show_save_file_dialog(save_opts, [](auto) {});
  }
  check(true, "show_open_file_dialog and show_save_file_dialog symbols linked");
  std::printf("RESULT: %s\n", g_failures == 0 ? "OK" : "FAIL");
  return g_failures == 0 ? 0 : 1;
}
