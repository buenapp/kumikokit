// Sends WM_QUERYENDSESSION and WM_ENDSESSION directly to real windows and
// reads the registered block reason back. Never ends the real session.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <memory>
#include <string>

#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/embed.h"
#include "kumikokit/ui/widget.h"
#include "kumikokit/window.h"

namespace {

constexpr int kSkipped = 77;

int g_failures = 0;

#define CHECK(cond)                                             \
  do {                                                          \
    if (!(cond)) {                                              \
      ++g_failures;                                             \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                           \
  } while (0)

void pump_posted() {
  for (int i = 0; i < 4; ++i) {
    kumiko::detail::pump_loop_for_test(
        std::chrono::steady_clock::now());
  }
}

std::unique_ptr<kumiko::Widget> make_widget(const char* title) {
  kumiko::WindowDesc desc;
  desc.title = title;
  desc.width = 300;
  desc.height = 200;
  return kumiko::Widget::create(desc);
}

std::unique_ptr<kumiko::Widget> make_dialog(const char* title,
                                             kumiko::Widget& owner) {
  kumiko::WindowDesc desc;
  desc.title = title;
  desc.width = 220;
  desc.height = 120;
  desc.modal = false;
  return kumiko::Widget::create_dialog(desc, owner);
}

HWND hwnd_of(kumiko::Widget& widget) {
  if (!widget.window()) return nullptr;
  return reinterpret_cast<HWND>(widget.window()->native_handle());
}

LRESULT query_end(HWND hwnd, LPARAM flags) {
  return SendMessageW(hwnd, WM_QUERYENDSESSION, 0, flags);
}

LRESULT end_session(HWND hwnd, bool ending, LPARAM flags) {
  return SendMessageW(hwnd, WM_ENDSESSION, ending ? TRUE : FALSE, flags);
}

std::wstring block_reason(HWND hwnd) {
  wchar_t buffer[MAX_STR_BLOCKREASON + 1] = {};
  DWORD count = MAX_STR_BLOCKREASON + 1;
  if (!ShutdownBlockReasonQuery(hwnd, buffer, &count)) return {};
  size_t len = 0;
  while (len < MAX_STR_BLOCKREASON + 1 && buffer[len] != L'\0') ++len;
  return std::wstring(buffer, len);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  using namespace kumiko;
  const LPARAM logoff = static_cast<LPARAM>(ENDSESSION_LOGOFF);

  auto keeper = make_widget("kk session keeper");
  if (!keeper) {
    std::printf("no display, skipped\n");
    return kSkipped;
  }
  CHECK(hwnd_of(*keeper) != nullptr);

  // A window that agrees is asked without closing, then closes in
  // WM_ENDSESSION before the message returns and only once.
  {
    auto widget = make_widget("kk session agree");
    CHECK(widget != nullptr);
    if (widget) {
      int requests = 0;
      int closes = 0;
      widget->set_on_close([&] { ++closes; });
      widget->set_on_close_request([&] {
        ++requests;
        return true;
      });
      HWND hwnd = hwnd_of(*widget);
      CHECK(hwnd != nullptr);
      if (hwnd) {
        CHECK(query_end(hwnd, logoff) != 0);
        CHECK(requests == 1 && closes == 0);
        CHECK(IsWindow(hwnd));
        CHECK(block_reason(hwnd).empty());

        CHECK(end_session(hwnd, true, logoff) == 0);
        CHECK(closes == 1);
        CHECK(IsWindow(hwnd));
        CHECK(block_reason(hwnd).empty());

        CHECK(end_session(hwnd, true, logoff) == 0);
        CHECK(closes == 1);
        CHECK(IsWindow(hwnd));
      }
      widget.reset();
      pump_posted();
      CHECK(closes == 1);
    }
  }

  // Without a close request handler a sign-out agrees and does not call
  // on_close, as before.
  {
    auto widget = make_widget("kk session no handler");
    CHECK(widget != nullptr);
    if (widget) {
      int closes = 0;
      widget->set_on_close([&] { ++closes; });
      HWND hwnd = hwnd_of(*widget);
      CHECK(hwnd != nullptr);
      if (hwnd) {
        CHECK(query_end(hwnd, logoff) != 0);
        CHECK(end_session(hwnd, true, logoff) == 0);
        CHECK(closes == 0);
        CHECK(IsWindow(hwnd));
        pump_posted();
        CHECK(closes == 0);
      }
    }
  }

  // Refusing registers the reason, returns FALSE, and clears the reason on
  // a cancelled session end or a later agreeing question.
  {
    auto widget = make_widget("kk session refuse");
    CHECK(widget != nullptr);
    if (widget) {
      int requests = 0;
      int closes = 0;
      widget->set_on_close([&] { ++closes; });
      widget->set_on_close_request([&] {
        ++requests;
        return false;
      });
      widget->set_session_end_block_reason("Unsaved changes");
      HWND hwnd = hwnd_of(*widget);
      CHECK(hwnd != nullptr);
      if (hwnd) {
        CHECK(query_end(hwnd, logoff) == 0);
        CHECK(requests == 1 && closes == 0);
        CHECK(block_reason(hwnd) == L"Unsaved changes");
        CHECK(IsWindow(hwnd));

        CHECK(end_session(hwnd, false, 0) == 0);
        CHECK(requests == 1 && closes == 0);
        CHECK(block_reason(hwnd).empty());
        CHECK(IsWindow(hwnd));

        widget->set_on_close_request([&] {
          ++requests;
          return true;
        });
        CHECK(query_end(hwnd, logoff) != 0);
        CHECK(requests == 2 && closes == 0);
        CHECK(block_reason(hwnd).empty());
        CHECK(end_session(hwnd, false, 0) == 0);
        CHECK(closes == 0);
      }
    }
  }

  // Invalid UTF-8 and NUL become U+FFFD; the reason is capped below
  // MAX_STR_BLOCKREASON characters; an empty reason removes Windows' text.
  {
    auto widget = make_widget("kk session reason text");
    CHECK(widget != nullptr);
    if (widget) {
      widget->set_on_close_request([] { return false; });
      HWND hwnd = hwnd_of(*widget);
      CHECK(hwnd != nullptr);
      if (hwnd) {
        const std::string invalid = std::string("bad") + "\xFF" + "\xC3";
        widget->set_session_end_block_reason(invalid);
        CHECK(query_end(hwnd, logoff) == 0);
        std::wstring expected = L"bad";
        expected += static_cast<wchar_t>(0xFFFD);
        expected += static_cast<wchar_t>(0xFFFD);
        CHECK(block_reason(hwnd) == expected);

        const std::string with_nul("left\0right", 10);
        widget->set_session_end_block_reason(with_nul);
        CHECK(query_end(hwnd, logoff) == 0);
        expected = L"left";
        expected += static_cast<wchar_t>(0xFFFD);
        expected += L"right";
        CHECK(block_reason(hwnd) == expected);

        widget->set_session_end_block_reason(std::string(300, 'x'));
        CHECK(query_end(hwnd, logoff) == 0);
        CHECK(block_reason(hwnd) ==
              std::wstring(MAX_STR_BLOCKREASON - 1, L'x'));

        widget->set_session_end_block_reason("");
        CHECK(query_end(hwnd, logoff) == 0);
        CHECK(block_reason(hwnd).empty());

        CHECK(end_session(hwnd, false, 0) == 0);
        CHECK(block_reason(hwnd).empty());
      }
    }
  }

  // Agreeing and then a cancelled sign-out leaves the window open and a
  // later normal close works as before.
  {
    auto widget = make_widget("kk session cancelled");
    CHECK(widget != nullptr);
    if (widget) {
      int requests = 0;
      int closes = 0;
      widget->set_on_close([&] { ++closes; });
      widget->set_on_close_request([&] {
        ++requests;
        return true;
      });
      HWND hwnd = hwnd_of(*widget);
      CHECK(hwnd != nullptr);
      if (hwnd) {
        CHECK(query_end(hwnd, logoff) != 0);
        CHECK(requests == 1 && closes == 0);
        CHECK(end_session(hwnd, false, 0) == 0);
        pump_posted();
        CHECK(requests == 1 && closes == 0);
        CHECK(block_reason(hwnd).empty());
        CHECK(IsWindow(hwnd));

        SendMessageW(hwnd, WM_CLOSE, 0, 0);
        CHECK(requests == 2);
        CHECK(!IsWindow(hwnd));
        pump_posted();
        CHECK(closes == 1);
      }
      widget.reset();
      pump_posted();
      CHECK(closes == 1);
    }
  }

  // Two windows where one refuses: the agreeing one stays open, the
  // refusing one has the reason, and cancelling clears it without closing.
  {
    auto a = make_widget("kk session two a");
    auto b = make_widget("kk session two b");
    CHECK(a != nullptr && b != nullptr);
    if (a && b) {
      int calls_a = 0, calls_b = 0;
      int closes_a = 0, closes_b = 0;
      a->set_on_close([&] { ++closes_a; });
      b->set_on_close([&] { ++closes_b; });
      a->set_on_close_request([&] {
        ++calls_a;
        return true;
      });
      b->set_on_close_request([&] {
        ++calls_b;
        return false;
      });
      b->set_session_end_block_reason("B busy");
      HWND ha = hwnd_of(*a);
      HWND hb = hwnd_of(*b);
      CHECK(ha != nullptr && hb != nullptr);
      if (ha && hb) {
        CHECK(query_end(ha, logoff) != 0);
        CHECK(query_end(hb, logoff) == 0);
        CHECK(calls_a == 1 && calls_b == 1);
        CHECK(closes_a == 0 && closes_b == 0);
        CHECK(block_reason(ha).empty());
        CHECK(block_reason(hb) == L"B busy");
        CHECK(end_session(ha, false, 0) == 0);
        CHECK(end_session(hb, false, 0) == 0);
        CHECK(closes_a == 0 && closes_b == 0);
        CHECK(block_reason(ha).empty() && block_reason(hb).empty());
        CHECK(IsWindow(ha) && IsWindow(hb));
      }
    }
  }

  // An owned dialog window is asked like any other top-level window.
  {
    auto owner = make_widget("kk session owner");
    CHECK(owner != nullptr);
    if (owner) {
      auto dialog = make_dialog("kk session dialog", *owner);
      CHECK(dialog != nullptr);
      if (dialog) {
        int requests = 0;
        int closes = 0;
        dialog->set_on_close([&] { ++closes; });
        dialog->set_on_close_request([&] {
          ++requests;
          return false;
        });
        dialog->set_session_end_block_reason("Dialog busy");
        HWND hwnd = hwnd_of(*dialog);
        CHECK(hwnd != nullptr);
        if (hwnd) {
          CHECK(query_end(hwnd, logoff) == 0);
          CHECK(requests == 1 && closes == 0);
          CHECK(block_reason(hwnd) == L"Dialog busy");
          CHECK(end_session(hwnd, false, 0) == 0);
          CHECK(block_reason(hwnd).empty());
          CHECK(requests == 1 && closes == 0);
          CHECK(IsWindow(hwnd));

          dialog->set_on_close_request([&] {
            ++requests;
            return true;
          });
          CHECK(query_end(hwnd, logoff) != 0);
          CHECK(requests == 2 && closes == 0);
          CHECK(block_reason(hwnd).empty());
        }
        dialog.reset();
      }
    }
  }

  // A handler that deletes its own window during the query counts as agreed.
  {
    auto widget = make_widget("kk session delete query");
    CHECK(widget != nullptr);
    if (widget) {
      int requests = 0;
      HWND hwnd = hwnd_of(*widget);
      widget->set_on_close_request([&] {
        ++requests;
        widget.reset();
        return false;
      });
      CHECK(hwnd != nullptr);
      if (hwnd) {
        CHECK(query_end(hwnd, logoff) != 0);
        CHECK(requests == 1 && widget == nullptr);
        CHECK(!IsWindow(hwnd));
      }
    }
  }

  // An on_close handler that deletes its window during WM_ENDSESSION is safe
  // and does not run again when the window is destroyed.
  {
    auto widget = make_widget("kk session delete end");
    CHECK(widget != nullptr);
    if (widget) {
      int requests = 0;
      int closes = 0;
      widget->set_on_close([&] {
        ++closes;
        widget.reset();
      });
      widget->set_on_close_request([&] {
        ++requests;
        return true;
      });
      HWND hwnd = hwnd_of(*widget);
      CHECK(hwnd != nullptr);
      if (hwnd) {
        CHECK(query_end(hwnd, logoff) != 0);
        CHECK(requests == 1 && closes == 0);
        CHECK(end_session(hwnd, true, logoff) == 0);
        CHECK(closes == 1 && widget == nullptr);
        pump_posted();
        CHECK(closes == 1);
      }
    }
  }

  // Embedded child views are never asked.
  {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"KumikoSessionEndEmbedHost";
    RegisterClassExW(&wc);
    HWND host = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
                                0, 0, 300, 200, nullptr, nullptr,
                                wc.hInstance, nullptr);
    CHECK(host != nullptr);
    if (host) {
      struct Delegate final : WindowDelegate {
        void on_paint(Canvas&) override {}
        bool on_session_end_requested() override {
          ++asked;
          return false;
        }
        std::string session_end_block_reason() override {
          ++reasons;
          return "embedded";
        }
        void on_session_ending() override { ++ended; }
        int asked = 0;
        int reasons = 0;
        int ended = 0;
      } delegate;
      auto view = platform::win32::create_embed_view(host, delegate);
      CHECK(view != nullptr);
      if (view) {
        HWND child = static_cast<HWND>(view->native_handle());
        CHECK(child != nullptr);
        if (child) {
          query_end(child, logoff);
          end_session(child, true, logoff);
          CHECK(delegate.asked == 0);
          CHECK(delegate.reasons == 0);
          CHECK(delegate.ended == 0);
        }
        view.reset();
      }
      DestroyWindow(host);
    }
  }

  if (g_failures == 0)
    std::printf("win32 session end: all checks passed\n");
  return g_failures == 0 ? 0 : 1;
}
