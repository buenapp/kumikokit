// Native Windows drag-and-drop coverage: the CF_HDROP and CF_UNICODETEXT
// helpers without a window, then a real window IDropTarget driven by a fake
// IDataObject for files, text, both, refusal, copy-only sources, scaling,
// failed and oversized reads, window closure during callbacks, and a target
// held after its window is gone. The no_apartment argument runs the
// multithreaded apartment check in its own process.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <objbase.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>

#undef near

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/drop_utils.h"
#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/drop.h"
#include "kumikokit/embed.h"
#include "kumikokit/ui/view.h"
#include "kumikokit/ui/widget.h"
#include "kumikokit/window.h"
#include "platform/win32/win32_drop.h"

namespace {

using namespace kumiko;

constexpr int kSkipped = 77;
std::atomic<int> g_failures{0};

#define CHECK(cond)                                               \
  do {                                                            \
    if (!(cond)) {                                                \
      g_failures.fetch_add(1);                                    \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                             \
  } while (0)

std::string utf8_of(const std::wstring& wide) {
  if (wide.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                    static_cast<int>(wide.size()), nullptr, 0,
                                    nullptr, nullptr);
  if (n <= 0) return {};
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                      static_cast<int>(wide.size()), out.data(), n, nullptr,
                      nullptr);
  return out;
}

HGLOBAL make_hdrop(const std::vector<std::wstring>& names) {
  std::vector<wchar_t> chars;
  for (const std::wstring& name : names) {
    chars.insert(chars.end(), name.begin(), name.end());
    chars.push_back(L'\0');
  }
  chars.push_back(L'\0');
  const size_t bytes =
      sizeof(DROPFILES) + chars.size() * sizeof(wchar_t);
  HGLOBAL block = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
  if (!block) return nullptr;
  DROPFILES header{};
  header.pFiles = sizeof(DROPFILES);
  header.fWide = TRUE;
  void* data = GlobalLock(block);
  if (!data) {
    GlobalFree(block);
    return nullptr;
  }
  std::memcpy(data, &header, sizeof(header));
  std::memcpy(static_cast<char*>(data) + sizeof(header), chars.data(),
              chars.size() * sizeof(wchar_t));
  GlobalUnlock(block);
  return block;
}

HGLOBAL make_wide_text(const std::wstring& text, bool terminate,
                       size_t extra_chars = 0) {
  size_t count = text.size();
  if (terminate) ++count;
  count += extra_chars;
  if (count == 0) count = 1;
  HGLOBAL block =
      GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, count * sizeof(wchar_t));
  if (!block) return nullptr;
  wchar_t* data = static_cast<wchar_t*>(GlobalLock(block));
  if (!data) {
    GlobalFree(block);
    return nullptr;
  }
  if (!text.empty()) std::memcpy(data, text.data(), text.size() * sizeof(wchar_t));
  if (terminate) data[text.size()] = L'\0';
  for (size_t i = 0; i < extra_chars; ++i)
    data[text.size() + (terminate ? 1 : 0) + i] = L'X';
  GlobalUnlock(block);
  return block;
}

class FakeDataObject final : public IDataObject {
 public:
  LONG refs = 1;
  bool offer_files = false;
  bool offer_text = false;
  bool fail_get = false;
  bool oversized = false;
  bool terminate_text = true;
  std::vector<std::wstring> files;
  std::wstring text;
  int query_count = 0;
  int get_count = 0;
  DWORD last_get_format = 0;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid,
                                           void** out) override {
    if (!out) return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDataObject)) {
      *out = static_cast<IDataObject*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override {
    return static_cast<ULONG>(InterlockedIncrement(&refs));
  }

  ULONG STDMETHODCALLTYPE Release() override {
    const LONG left = InterlockedDecrement(&refs);
    if (left == 0) delete this;
    return static_cast<ULONG>(left);
  }

  HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format,
                                    STGMEDIUM* medium) override {
    if (!format || !medium) return E_INVALIDARG;
    std::memset(medium, 0, sizeof(*medium));
    if (format->cfFormat != CF_HDROP &&
        format->cfFormat != CF_UNICODETEXT)
      return DV_E_FORMATETC;
    ++get_count;
    last_get_format = format->cfFormat;
    if (fail_get) return E_FAIL;
    HGLOBAL block = nullptr;
    if (format->cfFormat == CF_HDROP && offer_files &&
        (format->tymed & TYMED_HGLOBAL)) {
      if (oversized)
        block = GlobalAlloc(GMEM_MOVEABLE,
                            drop_detail::kMaxDropBytes + 2);
      else
        block = make_hdrop(files);
    } else if (format->cfFormat == CF_UNICODETEXT && offer_text &&
               (format->tymed & TYMED_HGLOBAL)) {
      if (oversized)
        block = GlobalAlloc(GMEM_MOVEABLE,
                            drop_detail::kMaxDropBytes + 2);
      else
        block = make_wide_text(text, terminate_text);
    } else {
      return DV_E_FORMATETC;
    }
    if (!block) return E_OUTOFMEMORY;
    medium->tymed = TYMED_HGLOBAL;
    medium->hGlobal = block;
    medium->pUnkForRelease = nullptr;
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*,
                                        STGMEDIUM*) override {
    return E_NOTIMPL;
  }

  HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override {
    ++query_count;
    if (!format) return E_INVALIDARG;
    if (format->cfFormat == CF_HDROP && offer_files &&
        (format->tymed & TYMED_HGLOBAL))
      return S_OK;
    if (format->cfFormat == CF_UNICODETEXT && offer_text &&
        (format->tymed & TYMED_HGLOBAL))
      return S_OK;
    return DV_E_FORMATETC;
  }

  HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*,
                                                  FORMATETC*) override {
    return E_NOTIMPL;
  }

  HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*,
                                    BOOL) override {
    return E_NOTIMPL;
  }

  HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD,
                                          IEnumFORMATETC**) override {
    return E_NOTIMPL;
  }

  HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*,
                                    DWORD*) override {
    return OLE_E_ADVISENOTSUPPORTED;
  }

  HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override {
    return OLE_E_ADVISENOTSUPPORTED;
  }

  HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override {
    return OLE_E_ADVISENOTSUPPORTED;
  }
};

struct Event {
  std::string action;
  Point position;
  bool files = false;
  bool text = false;
  DropKind kind = DropKind::None;
  std::vector<std::string> dropped_files;
  std::string dropped_text;
};

class DropView final : public View {
 public:
  explicit DropView(std::vector<Event>* log) : log_(log) {}

  DropKind accept = DropKind::None;
  std::function<void()> on_enter_action;
  std::function<void()> on_drop_action;

  DropKind accepts_drop(const DragInfo&) const override { return accept; }

  void on_drag_enter(const DragInfo& info) override {
    record("enter", info);
    if (on_enter_action) on_enter_action();
  }

  void on_drag_move(const DragInfo& info) override { record("move", info); }

  void on_drag_leave() override {
    Event event;
    event.action = "leave";
    if (log_) log_->push_back(std::move(event));
  }

  void on_drop(const DropEvent& drop) override {
    if (log_) {
      Event event;
      event.action = "drop";
      event.position = drop.position;
      event.kind = drop.kind;
      event.dropped_files = drop.files;
      event.dropped_text = drop.text;
      log_->push_back(std::move(event));
    }
    if (on_drop_action) on_drop_action();
  }

 private:
  void record(const char* action, const DragInfo& info) {
    if (!log_) return;
    Event event;
    event.action = action;
    event.position = info.position;
    event.files = info.files;
    event.text = info.text;
    log_->push_back(std::move(event));
  }

  std::vector<Event>* log_ = nullptr;
};

class RawDelegate final : public WindowDelegate {
 public:
  void on_paint(Canvas&) override {}
  DropKind on_drag(const DragInfo& info) override {
    last_drag = info;
    ++drag_calls;
    if (info.position.x > 250.0f) return DropKind::None;
    return DropKind::Files;
  }
  void on_drag_leave() override { ++leaves; }
  void on_drop(const DropEvent& event) override {
    dropped = event;
    ++drops;
  }

  DragInfo last_drag;
  DropEvent dropped;
  int drag_calls = 0;
  int leaves = 0;
  int drops = 0;
};

std::string sequence(const std::vector<Event>& log) {
  std::string out;
  for (const Event& event : log) {
    if (!out.empty()) out += ",";
    out += event.action;
  }
  return out;
}

bool near(float a, float b, float tolerance = 0.75f) {
  return std::fabs(a - b) <= tolerance;
}

bool event_at(const Event& event, const char* action, float x, float y) {
  return event.action == action && near(event.position.x, x) &&
         near(event.position.y, y);
}

std::unique_ptr<Widget> make_widget(const char* title, DropKind accept,
                                    std::vector<Event>* log,
                                    DropView** out_view) {
  WindowDesc desc;
  desc.title = title;
  desc.width = 360;
  desc.height = 240;
  auto widget = Widget::create(desc);
  if (!widget) return nullptr;
  auto view = std::make_unique<DropView>(log);
  view->accept = accept;
  view->set_bounds({10, 20, 240, 180});
  DropView* raw = widget->root().add_child(std::move(view));
  if (out_view) *out_view = raw;
  widget->show();
  return widget;
}

POINT screen_point_for(HWND hwnd, float scale, Point logical) {
  POINT point{static_cast<LONG>(std::lround(logical.x * scale)),
              static_cast<LONG>(std::lround(logical.y * scale))};
  ClientToScreen(hwnd, &point);
  return point;
}

POINT screen_point(Widget& widget, HWND hwnd, Point logical) {
  const float scale =
      widget.window() ? widget.window()->scale_factor() : 1.0f;
  return screen_point_for(hwnd, scale, logical);
}

POINT physical_screen_point(HWND hwnd, LONG x, LONG y) {
  POINT point{x, y};
  ClientToScreen(hwnd, &point);
  return point;
}

DWORD drag_enter(IDropTarget* target, IDataObject* data, POINT screen,
                 DWORD allowed) {
  DWORD effect = allowed;
  POINTL point{screen.x, screen.y};
  const HRESULT hr = target->DragEnter(data, MK_LBUTTON, point, &effect);
  CHECK(SUCCEEDED(hr));
  return effect;
}

DWORD drag_over(IDropTarget* target, POINT screen, DWORD allowed) {
  DWORD effect = allowed;
  POINTL point{screen.x, screen.y};
  const HRESULT hr = target->DragOver(MK_LBUTTON, point, &effect);
  CHECK(SUCCEEDED(hr));
  return effect;
}

DWORD drop_at(IDropTarget* target, IDataObject* data, POINT screen,
              DWORD allowed) {
  DWORD effect = allowed;
  POINTL point{screen.x, screen.y};
  const HRESULT hr = target->Drop(data, MK_LBUTTON, point, &effect);
  CHECK(SUCCEEDED(hr));
  return effect;
}

void drag_leave(IDropTarget* target) {
  const HRESULT hr = target->DragLeave();
  CHECK(SUCCEEDED(hr));
}

void test_helpers() {
  const std::wstring cyrillic_japanese =
      L"C:\\Drops\\\u0414\u0430\u043D\u043D\u044B\u0435 \u65E5\u672C"
      L"\u8A9E 100%.txt";
  const std::string expected_cyrillic_japanese =
      std::string("C:\\Drops\\") +
      "\xD0\x94\xD0\xB0\xD0\xBD\xD0\xBD\xD1\x8B\xD0\xB5 "
      "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E 100%.txt";
  const std::string expected_utf8 = utf8_of(cyrillic_japanese);
  CHECK(expected_utf8 == expected_cyrillic_japanese);
  HGLOBAL block = make_hdrop(
      {L"C:\\Drops\\two words.txt", L"C:\\Drops\\100%.txt",
       cyrillic_japanese});
  CHECK(block != nullptr);
  if (block) {
    const std::vector<std::string> files =
        win32_drop::files_from_hdrop(block);
    CHECK(files.size() == 3);
    if (files.size() == 3) {
      CHECK(files[0] == "C:\\Drops\\two words.txt");
      CHECK(files[1] == "C:\\Drops\\100%.txt");
      CHECK(files[2] == expected_cyrillic_japanese);
    }
    GlobalFree(block);
  }
  CHECK(win32_drop::files_from_hdrop(nullptr).empty());

  const std::wstring wide_text =
      L"h\u00E9llo \u041F\u0440\u0438\u0432\u0435\u0442 \u65E5\u672C"
      L"\u8A9E";
  const std::string expected_text = utf8_of(wide_text);
  std::string text;
  HGLOBAL htext = make_wide_text(wide_text, true, 4);
  CHECK(htext != nullptr);
  if (htext) {
    CHECK(win32_drop::text_from_hglobal(htext, text));
    CHECK(text == expected_text);
    GlobalFree(htext);
  }
  text.clear();
  htext = make_wide_text(wide_text, false);
  CHECK(htext != nullptr);
  if (htext) {
    CHECK(win32_drop::text_from_hglobal(htext, text));
    CHECK(text == expected_text);
    GlobalFree(htext);
  }
  HGLOBAL huge =
      GlobalAlloc(GMEM_MOVEABLE, drop_detail::kMaxDropBytes + 2);
  CHECK(huge != nullptr);
  if (huge) {
    CHECK(!win32_drop::text_from_hglobal(huge, text));
    GlobalFree(huge);
  }
}

void test_normal_drops() {
  const std::wstring cyrillic_japanese =
      L"C:\\Drops\\\u0414\u0430\u043D\u043D\u044B\u0435 \u65E5\u672C"
      L"\u8A9E 100%.txt";
  const std::string expected_cyrillic_japanese =
      std::string("C:\\Drops\\") +
      "\xD0\x94\xD0\xB0\xD0\xBD\xD0\xBD\xD1\x8B\xD0\xB5 "
      "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E 100%.txt";
  const std::wstring wide_text =
      L"h\u00E9llo \u041F\u0440\u0438\u0432\u0435\u0442 \u65E5\u672C"
      L"\u8A9E";
  const std::string expected_text = utf8_of(wide_text);

  std::vector<Event> log;
  DropView* view = nullptr;
  auto widget = make_widget("kk drop main", DropKind::Files, &log, &view);
  if (!widget) {
    std::printf("no display, skipped\n");
    std::exit(kSkipped);
  }
  HWND hwnd = reinterpret_cast<HWND>(widget->window()->native_handle());
  CHECK(hwnd != nullptr);
  IDropTarget* target = win32_drop::target_for_test(hwnd);
  CHECK(target != nullptr);
  if (!target || !view) return;

  // Files with spaces, percent signs and non-Latin names. DragEnter only
  // asks which formats exist and does not read the data object.
  {
    log.clear();
    auto* data = new FakeDataObject();
    data->offer_files = true;
    data->files = {L"C:\\Drops\\two words.txt", L"C:\\Drops\\100%.txt",
                   cyrillic_japanese};
    const POINT enter_point = screen_point(*widget, hwnd, {60, 70});
    CHECK(drag_enter(target, data, enter_point,
                     DROPEFFECT_COPY | DROPEFFECT_MOVE) ==
          DROPEFFECT_COPY);
    CHECK(data->get_count == 0);
    CHECK(data->query_count > 0);
    CHECK(log.size() == 1);
    if (log.size() == 1) {
      CHECK(event_at(log[0], "enter", 50, 50));
      CHECK(log[0].files && !log[0].text);
    }
    const POINT move_point = screen_point(*widget, hwnd, {80, 90});
    CHECK(drag_over(target, move_point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(log.size() == 2);
    if (log.size() == 2) CHECK(event_at(log[1], "move", 70, 70));
    CHECK(drop_at(target, data, move_point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(data->get_count == 1);
    CHECK(data->last_get_format == CF_HDROP);
    CHECK(log.size() == 3);
    if (log.size() == 3) {
      CHECK(log[2].action == "drop" && log[2].kind == DropKind::Files);
      CHECK(event_at(log[2], "drop", 70, 70));
      CHECK(log[2].dropped_files ==
            std::vector<std::string>({"C:\\Drops\\two words.txt",
                                      "C:\\Drops\\100%.txt",
                                      expected_cyrillic_japanese}));
    }
    data->Release();
  }

  // Text with non-Latin characters, stopped at the first NUL.
  {
    log.clear();
    view->accept = DropKind::Text;
    auto* data = new FakeDataObject();
    data->offer_text = true;
    data->text = wide_text;
    data->terminate_text = true;
    const POINT point = screen_point(*widget, hwnd, {60, 70});
    CHECK(drag_enter(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(log.size() == 1 && log[0].text && !log[0].files);
    CHECK(drop_at(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(data->get_count == 1 && data->last_get_format == CF_UNICODETEXT);
    CHECK(log.size() == 2);
    if (log.size() == 2) {
      CHECK(log[1].action == "drop" && log[1].kind == DropKind::Text);
      CHECK(log[1].dropped_text == expected_text);
    }
    data->Release();
  }

  // Both offered: the view decides which kind wins.
  {
    log.clear();
    view->accept = DropKind::Text;
    auto* data = new FakeDataObject();
    data->offer_files = true;
    data->offer_text = true;
    data->files = {L"C:\\Drops\\both.txt"};
    data->text = wide_text;
    const POINT point = screen_point(*widget, hwnd, {60, 70});
    CHECK(drag_enter(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(log.size() == 1 && log[0].files && log[0].text);
    CHECK(drop_at(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(log.size() == 2 && log[1].kind == DropKind::Text);
    CHECK(log.size() == 2 && log[1].dropped_text == expected_text);
    data->Release();
  }
  {
    log.clear();
    view->accept = DropKind::Files;
    auto* data = new FakeDataObject();
    data->offer_files = true;
    data->offer_text = true;
    data->files = {L"C:\\Drops\\both.txt"};
    data->text = wide_text;
    const POINT point = screen_point(*widget, hwnd, {60, 70});
    CHECK(drag_enter(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(log.size() == 1 && log[0].files && log[0].text);
    CHECK(drop_at(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(log.size() == 2 && log[1].kind == DropKind::Files);
    CHECK(log.size() == 2 &&
          log[1].dropped_files ==
              std::vector<std::string>({"C:\\Drops\\both.txt"}));
    data->Release();
  }

  // Drop asks the view again at the point it receives.
  {
    log.clear();
    view->accept = DropKind::Files;
    auto* data = new FakeDataObject();
    data->offer_files = true;
    data->files = {L"C:\\Drops\\moved.txt"};
    const POINT enter_point = screen_point(*widget, hwnd, {60, 70});
    const POINT drop_point = screen_point(*widget, hwnd, {120, 100});
    CHECK(drag_enter(target, data, enter_point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(sequence(log) == "enter");
    CHECK(drop_at(target, data, drop_point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(sequence(log) == "enter,move,drop");
    if (log.size() == 3) {
      CHECK(event_at(log[1], "move", 110, 80));
      CHECK(event_at(log[2], "drop", 110, 80));
      CHECK(log[2].dropped_files ==
            std::vector<std::string>({"C:\\Drops\\moved.txt"}));
    }
    CHECK(data->get_count == 1);
    data->Release();
  }
  {
    log.clear();
    view->accept = DropKind::Files;
    auto* data = new FakeDataObject();
    data->offer_files = true;
    data->files = {L"C:\\Drops\\refused.txt"};
    const POINT enter_point = screen_point(*widget, hwnd, {60, 70});
    const POINT drop_point = screen_point(*widget, hwnd, {300, 100});
    CHECK(drag_enter(target, data, enter_point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(sequence(log) == "enter");
    CHECK(drop_at(target, data, drop_point, DROPEFFECT_COPY) ==
          DROPEFFECT_NONE);
    CHECK(sequence(log) == "enter,leave");
    CHECK(data->get_count == 0);
    drag_leave(target);
    CHECK(sequence(log) == "enter,leave");
    data->Release();
  }

  // A refused view and a source that does not allow copy both leave the
  // view untouched and never read data.
  {
    log.clear();
    view->accept = DropKind::None;
    auto* data = new FakeDataObject();
    data->offer_files = true;
    data->files = {L"C:\\Drops\\no.txt"};
    const POINT point = screen_point(*widget, hwnd, {60, 70});
    CHECK(drag_enter(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_NONE);
    CHECK(log.empty());
    CHECK(drop_at(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_NONE);
    CHECK(log.empty() && data->get_count == 0);
    drag_leave(target);
    CHECK(log.empty());
    data->Release();
  }
  {
    log.clear();
    view->accept = DropKind::Files;
    auto* data = new FakeDataObject();
    data->offer_files = true;
    data->files = {L"C:\\Drops\\move.txt"};
    const POINT point = screen_point(*widget, hwnd, {60, 70});
    CHECK(drag_enter(target, data, point, DROPEFFECT_MOVE) ==
          DROPEFFECT_NONE);
    CHECK(log.empty());
    CHECK(drag_over(target, point, DROPEFFECT_MOVE) == DROPEFFECT_NONE);
    CHECK(drop_at(target, data, point, DROPEFFECT_MOVE) ==
          DROPEFFECT_NONE);
    CHECK(log.empty() && data->get_count == 0);
    drag_leave(target);
    data->Release();
  }

  // Leaving without a drop sends one leave.
  {
    log.clear();
    view->accept = DropKind::Files;
    auto* data = new FakeDataObject();
    data->offer_files = true;
    data->files = {L"C:\\Drops\\leave.txt"};
    const POINT point = screen_point(*widget, hwnd, {60, 70});
    CHECK(drag_enter(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(sequence(log) == "enter");
    drag_leave(target);
    CHECK(sequence(log) == "enter,leave");
    CHECK(data->get_count == 0);
    data->Release();
  }

  // Blocked input and kit popups refuse drags through the shared root.
  {
    log.clear();
    view->accept = DropKind::Files;
    widget->set_input_blocked(true);
    auto* data = new FakeDataObject();
    data->offer_files = true;
    data->files = {L"C:\\Drops\\blocked.txt"};
    const POINT point = screen_point(*widget, hwnd, {60, 70});
    CHECK(drag_enter(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_NONE);
    CHECK(log.empty());
    drag_leave(target);
    widget->set_input_blocked(false);
    data->Release();
  }

  // Disabling the window during a drag keeps its leave.
  {
    log.clear();
    view->accept = DropKind::Files;
    auto* data = new FakeDataObject();
    data->offer_files = true;
    data->files = {L"C:\\Drops\\disabled.txt"};
    const POINT point = screen_point(*widget, hwnd, {60, 70});
    CHECK(drag_enter(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(sequence(log) == "enter");
    EnableWindow(hwnd, FALSE);
    CHECK(drag_over(target, point, DROPEFFECT_COPY) == DROPEFFECT_NONE);
    CHECK(sequence(log) == "enter,leave");
    EnableWindow(hwnd, TRUE);
    data->Release();
  }

  // Screen pixels become client pixels and logical units at the window
  // scale, including above 1.
  {
    log.clear();
    view->accept = DropKind::Files;
    RECT rc{};
    GetWindowRect(hwnd, &rc);
    SendMessageW(hwnd, WM_DPICHANGED, MAKEWPARAM(144, 144),
                 reinterpret_cast<LPARAM>(&rc));
    CHECK(widget->window()->scale_factor() > 1.0f);
    const float scale = widget->window()->scale_factor();
    const LONG physical_x = 150;
    const LONG physical_y = 120;
    const POINT point = physical_screen_point(hwnd, physical_x, physical_y);
    auto* data = new FakeDataObject();
    data->offer_files = true;
    data->files = {L"C:\\Drops\\scaled.txt"};
    CHECK(drag_enter(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(drop_at(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(log.size() == 2);
    if (log.size() == 2) {
      const float expected_x =
          static_cast<float>(physical_x) / scale - 10.0f;
      const float expected_y =
          static_cast<float>(physical_y) / scale - 20.0f;
      CHECK(near(log[0].position.x, expected_x));
      CHECK(near(log[0].position.y, expected_y));
      CHECK(near(log[1].position.x, expected_x));
      CHECK(near(log[1].position.y, expected_y));
    }
    GetWindowRect(hwnd, &rc);
    SendMessageW(hwnd, WM_DPICHANGED, MAKEWPARAM(96, 96),
                 reinterpret_cast<LPARAM>(&rc));
    data->Release();
  }

  // Failed and oversized reads each send one leave and deliver no drop.
  {
    log.clear();
    view->accept = DropKind::Files;
    auto* data = new FakeDataObject();
    data->offer_files = true;
    data->fail_get = true;
    data->files = {L"C:\\Drops\\fail.txt"};
    const POINT point = screen_point(*widget, hwnd, {60, 70});
    CHECK(drag_enter(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(drop_at(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_NONE);
    CHECK(sequence(log) == "enter,leave");
    drag_leave(target);
    CHECK(sequence(log) == "enter,leave");
    data->Release();
  }
  {
    log.clear();
    view->accept = DropKind::Text;
    auto* data = new FakeDataObject();
    data->offer_text = true;
    data->oversized = true;
    data->text = L"oversized";
    const POINT point = screen_point(*widget, hwnd, {60, 70});
    CHECK(drag_enter(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(drop_at(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_NONE);
    CHECK(sequence(log) == "enter,leave");
    CHECK(data->get_count == 1);
    data->Release();
  }

  // Closing the window during on_drag_enter gives no leave and makes the
  // target answer NONE.
  {
    std::vector<Event> temp_log;
    DropView* temp_view = nullptr;
    WindowDesc desc;
    desc.title = "kk drop enter close";
    desc.width = 240;
    desc.height = 160;
    auto temp = Widget::create(desc);
    CHECK(temp != nullptr);
    if (temp) {
      auto view_up = std::make_unique<DropView>(&temp_log);
      view_up->accept = DropKind::Files;
      view_up->set_bounds({0, 0, 240, 160});
      temp_view = temp->root().add_child(std::move(view_up));
      temp_view->on_enter_action = [&temp] {
        if (temp && temp->window()) temp->window()->close();
      };
      temp->show();
      HWND temp_hwnd =
          reinterpret_cast<HWND>(temp->window()->native_handle());
      IDropTarget* temp_target = win32_drop::target_for_test(temp_hwnd);
      CHECK(temp_target != nullptr);
      if (temp_target) {
        auto* data = new FakeDataObject();
        data->offer_files = true;
        data->files = {L"C:\\Drops\\closing.txt"};
        const POINT point = screen_point(*temp, temp_hwnd, {150, 100});
        CHECK(drag_enter(temp_target, data, point, DROPEFFECT_COPY) ==
              DROPEFFECT_NONE);
        CHECK(sequence(temp_log) == "enter");
        drag_leave(temp_target);
        CHECK(sequence(temp_log) == "enter");
        CHECK(!IsWindow(temp_hwnd));
        temp_target->Release();
        data->Release();
      }
      temp.reset();
      CHECK(!temp);
    }
    // The next drag on the main window works after the closed one.
    log.clear();
    view->accept = DropKind::Files;
    auto* data = new FakeDataObject();
    data->offer_files = true;
    data->files = {L"C:\\Drops\\after-enter-close.txt"};
    const POINT point = screen_point(*widget, hwnd, {60, 70});
    CHECK(drag_enter(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(drop_at(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(log.size() == 2 && log[1].action == "drop");
    data->Release();
  }

  // Closing and deleting the window during on_drop delivers the drop, no
  // leave, and leaves the held target alive.
  {
    std::vector<Event> temp_log;
    WindowDesc desc;
    desc.title = "kk drop drop close";
    desc.width = 240;
    desc.height = 160;
    auto temp = Widget::create(desc);
    CHECK(temp != nullptr);
    if (temp) {
      auto view_up = std::make_unique<DropView>(&temp_log);
      view_up->accept = DropKind::Files;
      view_up->set_bounds({0, 0, 240, 160});
      DropView* temp_view = temp->root().add_child(std::move(view_up));
      temp_view->on_drop_action = [&temp] { temp.reset(); };
      temp->show();
      HWND temp_hwnd =
          reinterpret_cast<HWND>(temp->window()->native_handle());
      IDropTarget* temp_target = win32_drop::target_for_test(temp_hwnd);
      CHECK(temp_target != nullptr);
      if (temp_target) {
        auto* data = new FakeDataObject();
        data->offer_files = true;
        data->files = {L"C:\\Drops\\vanishing.txt"};
        const POINT point = screen_point(*temp, temp_hwnd, {150, 100});
        CHECK(drag_enter(temp_target, data, point, DROPEFFECT_COPY) ==
              DROPEFFECT_COPY);
        CHECK(drop_at(temp_target, data, point, DROPEFFECT_COPY) ==
              DROPEFFECT_COPY);
        CHECK(!temp);
        CHECK(sequence(temp_log) == "enter,drop");
        CHECK(temp_log.size() == 2 &&
              temp_log[1].dropped_files ==
                  std::vector<std::string>({"C:\\Drops\\vanishing.txt"}));
        DWORD after = DROPEFFECT_COPY;
        POINTL pointl{point.x, point.y};
        CHECK(SUCCEEDED(temp_target->DragEnter(
            data, MK_LBUTTON, pointl, &after)));
        CHECK(after == DROPEFFECT_NONE);
        CHECK(SUCCEEDED(temp_target->DragLeave()));
        CHECK(sequence(temp_log) == "enter,drop");
        temp_target->Release();
        data->Release();
      }
    }
    // The next drag on the main window works after the closed one.
    log.clear();
    view->accept = DropKind::Files;
    auto* data = new FakeDataObject();
    data->offer_files = true;
    data->files = {L"C:\\Drops\\after-drop-close.txt"};
    const POINT point = screen_point(*widget, hwnd, {60, 70});
    CHECK(drag_enter(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(drop_at(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(log.size() == 2 && log[1].action == "drop");
    data->Release();
  }

  // A referenced target used after its window is gone answers NONE.
  {
    WindowDesc desc;
    desc.title = "kk drop gone";
    desc.width = 200;
    desc.height = 120;
    auto temp = Widget::create(desc);
    CHECK(temp != nullptr);
    if (temp) {
      HWND temp_hwnd =
          reinterpret_cast<HWND>(temp->window()->native_handle());
      IDropTarget* temp_target = win32_drop::target_for_test(temp_hwnd);
      CHECK(temp_target != nullptr);
      temp.reset();
      if (temp_target) {
        auto* data = new FakeDataObject();
        data->offer_files = true;
        data->files = {L"C:\\Drops\\gone.txt"};
        DWORD effect = DROPEFFECT_COPY;
        POINTL point{100, 100};
        CHECK(SUCCEEDED(temp_target->DragEnter(data, MK_LBUTTON, point,
                                               &effect)));
        CHECK(effect == DROPEFFECT_NONE);
        effect = DROPEFFECT_COPY;
        CHECK(SUCCEEDED(temp_target->DragOver(MK_LBUTTON, point, &effect)));
        CHECK(effect == DROPEFFECT_NONE);
        effect = DROPEFFECT_COPY;
        CHECK(SUCCEEDED(temp_target->Drop(data, MK_LBUTTON, point,
                                          &effect)));
        CHECK(effect == DROPEFFECT_NONE);
        CHECK(data->get_count == 0);
        CHECK(SUCCEEDED(temp_target->DragLeave()));
        temp_target->Release();
        data->Release();
      }
    }
  }

  // Embedded child views leave drops to the host window.
  {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"KumikoDropEmbedHost";
    RegisterClassExW(&wc);
    HWND host = CreateWindowExW(0, wc.lpszClassName, L"",
                                WS_OVERLAPPEDWINDOW, 0, 0, 300, 200,
                                nullptr, nullptr, wc.hInstance, nullptr);
    CHECK(host != nullptr);
    if (host) {
      struct EmbedDelegate final : WindowDelegate {
        void on_paint(Canvas&) override {}
      } delegate;
      auto view = platform::win32::create_embed_view(host, delegate);
      CHECK(view != nullptr);
      if (view) {
        HWND child = static_cast<HWND>(view->native_handle());
        CHECK(child != nullptr);
        IDropTarget* child_target = win32_drop::target_for_test(child);
        CHECK(child_target == nullptr);
        if (child_target) child_target->Release();
        view.reset();
      }
      DestroyWindow(host);
    }
  }

  // A raw WindowDelegate without hooks gets the X11 leave behavior.
  {
    RawDelegate raw;
    WindowDesc raw_desc;
    raw_desc.title = "kk drop raw";
    raw_desc.width = 360;
    raw_desc.height = 240;
    auto raw_window = Window::create(raw_desc, raw);
    CHECK(raw_window != nullptr);
    if (raw_window) {
      raw_window->show();
      HWND raw_hwnd =
          reinterpret_cast<HWND>(raw_window->native_handle());
      IDropTarget* raw_target = win32_drop::target_for_test(raw_hwnd);
      CHECK(raw_target != nullptr);
      if (raw_target) {
        const float raw_scale = raw_window->scale_factor();
        const POINT enter_point =
            screen_point_for(raw_hwnd, raw_scale, {60, 70});
        const POINT drop_point =
            screen_point_for(raw_hwnd, raw_scale, {120, 100});
        const POINT refuse_point =
            screen_point_for(raw_hwnd, raw_scale, {300, 100});
        auto* data = new FakeDataObject();
        data->offer_files = true;
        data->files = {L"C:\\Drops\\raw.txt"};

        CHECK(drag_enter(raw_target, data, enter_point, DROPEFFECT_COPY) ==
              DROPEFFECT_COPY);
        CHECK(raw.drag_calls == 1 && raw.leaves == 0);
        drag_leave(raw_target);
        CHECK(raw.leaves == 1);
        drag_leave(raw_target);
        CHECK(raw.leaves == 1);

        raw.leaves = 0;
        raw.drops = 0;
        CHECK(drag_enter(raw_target, data, enter_point, DROPEFFECT_COPY) ==
              DROPEFFECT_COPY);
        CHECK(drop_at(raw_target, data, drop_point, DROPEFFECT_COPY) ==
              DROPEFFECT_COPY);
        CHECK(raw.drops == 1 && raw.leaves == 0);
        CHECK(raw.dropped.kind == DropKind::Files);
        CHECK(near(raw.dropped.position.x, 120.0f));
        CHECK(near(raw.dropped.position.y, 100.0f));
        CHECK(raw.dropped.files ==
              std::vector<std::string>({"C:\\Drops\\raw.txt"}));
        drag_leave(raw_target);
        CHECK(raw.leaves == 0);

        raw.leaves = 0;
        raw.drops = 0;
        auto* fail_data = new FakeDataObject();
        fail_data->offer_files = true;
        fail_data->fail_get = true;
        fail_data->files = {L"C:\\Drops\\raw-fail.txt"};
        CHECK(drag_enter(raw_target, fail_data, enter_point,
                         DROPEFFECT_COPY) == DROPEFFECT_COPY);
        CHECK(raw.leaves == 0);
        CHECK(drop_at(raw_target, fail_data, enter_point,
                      DROPEFFECT_COPY) == DROPEFFECT_NONE);
        CHECK(raw.leaves == 1 && raw.drops == 0);
        drag_leave(raw_target);
        CHECK(raw.leaves == 1);
        fail_data->Release();

        raw.leaves = 0;
        raw.drops = 0;
        CHECK(drag_enter(raw_target, data, enter_point, DROPEFFECT_COPY) ==
              DROPEFFECT_COPY);
        CHECK(raw.leaves == 0);
        CHECK(drop_at(raw_target, data, refuse_point, DROPEFFECT_COPY) ==
              DROPEFFECT_NONE);
        CHECK(raw.leaves == 1 && raw.drops == 0);
        CHECK(data->get_count == 1);
        drag_leave(raw_target);
        CHECK(raw.leaves == 1);
        data->Release();

        raw.leaves = 0;
        auto* refused_data = new FakeDataObject();
        refused_data->offer_files = true;
        refused_data->files = {L"C:\\Drops\\raw-refused.txt"};
        CHECK(drag_enter(raw_target, refused_data, refuse_point,
                         DROPEFFECT_COPY) == DROPEFFECT_NONE);
        drag_leave(raw_target);
        CHECK(raw.leaves == 1);
        refused_data->Release();

        raw_target->Release();
      }
      raw_window.reset();
    }
  }

  // One final drag after all closures and failures.
  {
    log.clear();
    view->accept = DropKind::Text;
    auto* data = new FakeDataObject();
    data->offer_text = true;
    data->text = wide_text;
    const POINT point = screen_point(*widget, hwnd, {60, 70});
    CHECK(drag_enter(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(drop_at(target, data, point, DROPEFFECT_COPY) ==
          DROPEFFECT_COPY);
    CHECK(sequence(log) == "enter,drop");
    if (log.size() == 2) CHECK(log[1].dropped_text == expected_text);
    data->Release();
  }

  target->Release();
  widget.reset();
}

int run_no_apartment() {
  if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
    std::printf("FAIL: could not enter the multithreaded apartment\n");
    return 1;
  }
  WindowDesc desc;
  desc.title = "kk drop no apartment";
  desc.width = 240;
  desc.height = 160;
  auto widget = Widget::create(desc);
  if (!widget) {
    std::printf("no display, skipped\n");
    CoUninitialize();
    return kSkipped;
  }
  widget->show();
  HWND hwnd = reinterpret_cast<HWND>(widget->window()->native_handle());
  CHECK(hwnd != nullptr);
  IDropTarget* target = win32_drop::target_for_test(hwnd);
  CHECK(target == nullptr);
  if (target) target->Release();

  desc.title = "kk drop no apartment 2";
  auto second = Widget::create(desc);
  CHECK(second != nullptr);
  if (second) {
    second->show();
    HWND second_hwnd =
        reinterpret_cast<HWND>(second->window()->native_handle());
    IDropTarget* second_target =
        win32_drop::target_for_test(second_hwnd);
    CHECK(second_target == nullptr);
    if (second_target) second_target->Release();
    second.reset();
  }
  widget.reset();
  CoUninitialize();
  return g_failures.load() ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc > 1 && std::strcmp(argv[1], "no_apartment") == 0)
    return run_no_apartment();

  test_helpers();
  test_normal_drops();
  if (g_failures.load() == 0) {
    std::printf("PASS: win32_drop_test\n");
    return 0;
  }
  std::printf("FAIL: %d failure(s)\n", g_failures.load());
  return 1;
}
