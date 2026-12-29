// Holds UIA elements across renames and structure changes and checks the
// window keeps one provider root that updates them in place.
#include <windows.h>

#include <ole2.h>
#include <uiautomation.h>
#include <uiautomationcoreapi.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "kumikokit/a11y.h"
#include "kumikokit/app.h"
#include "kumikokit/events.h"
#include "kumikokit/ui/button.h"
#include "kumikokit/ui/dialog.h"
#include "kumikokit/ui/label.h"
#include "kumikokit/ui/scrollview.h"
#include "kumikokit/ui/tab_strip.h"
#include "kumikokit/ui/textarea.h"
#include "kumikokit/ui/textfield.h"
#include "kumikokit/ui/view.h"
#include "kumikokit/ui/widget.h"
#include "kumikokit/window.h"

#ifndef UIA_IsDialogPropertyId
#define UIA_IsDialogPropertyId 30174
#endif

namespace {

constexpr int kSkipped = 77;

class TallPanel final : public kumiko::View {
 public:
  float preferred_height_for_width(float) const override { return 300.0f; }
};

struct TestState {
  std::atomic<int> failures{0};
  std::atomic<int> skipped{0};
  std::atomic<int> structure_events{0};
};

class StructureHandler final : public IUIAutomationStructureChangedEventHandler {
 public:
  explicit StructureHandler(std::atomic<int>& counter) : counter_(counter) {}
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    if (iid == __uuidof(IUnknown) ||
        iid == __uuidof(IUIAutomationStructureChangedEventHandler)) {
      *out = this;
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE HandleStructureChangedEvent(
      IUIAutomationElement*, StructureChangeType, SAFEARRAY*) override {
    counter_.fetch_add(1);
    return S_OK;
  }

 private:
  std::atomic<int>& counter_;
};

std::vector<LONG> runtime_id(IUIAutomationElement* element) {
  SAFEARRAY* array = nullptr;
  if (!element || FAILED(element->GetRuntimeId(&array)) || !array)
    return {};
  LONG lower = 0;
  LONG upper = 0;
  SafeArrayGetLBound(array, 1, &lower);
  SafeArrayGetUBound(array, 1, &upper);
  std::vector<LONG> result;
  for (LONG i = lower; i <= upper; ++i) {
    LONG value = 0;
    if (SUCCEEDED(SafeArrayGetElement(array, &i, &value)))
      result.push_back(value);
  }
  SafeArrayDestroy(array);
  return result;
}

bool element_position(IUIAutomationElement* element, LONG* out) {
  if (!element) return false;
  VARIANT value;
  VariantInit(&value);
  const HRESULT hr =
      element->GetCurrentPropertyValue(UIA_PositionInSetPropertyId, &value);
  const bool ok = SUCCEEDED(hr) && value.vt == VT_I4;
  if (ok && out) *out = value.lVal;
  VariantClear(&value);
  return ok;
}

std::wstring element_string_property(IUIAutomationElement* element,
                                     PROPERTYID property) {
  if (!element) return {};
  VARIANT value;
  VariantInit(&value);
  std::wstring out;
  if (SUCCEEDED(element->GetCurrentPropertyValue(property, &value)) &&
      value.vt == VT_BSTR && value.bstrVal)
    out = value.bstrVal;
  VariantClear(&value);
  return out;
}

bool element_bool_property(IUIAutomationElement* element, PROPERTYID property,
                           bool* out = nullptr) {
  if (!element) return false;
  VARIANT value;
  VariantInit(&value);
  const HRESULT hr = element->GetCurrentPropertyValue(property, &value);
  const bool ok = SUCCEEDED(hr) && value.vt == VT_BOOL;
  if (ok && out) *out = value.boolVal != VARIANT_FALSE;
  VariantClear(&value);
  return ok;
}

bool element_long_property(IUIAutomationElement* element, PROPERTYID property,
                           LONG* out = nullptr) {
  if (!element) return false;
  VARIANT value;
  VariantInit(&value);
  const HRESULT hr = element->GetCurrentPropertyValue(property, &value);
  const bool ok = SUCCEEDED(hr) && value.vt == VT_I4;
  if (ok && out) *out = value.lVal;
  VariantClear(&value);
  return ok;
}

struct FocusRecord {
  std::wstring name;
  std::vector<LONG> runtime_id;
  LONG position = 0;
  LONG size = 0;
  LONG control_type = 0;
  LONG native_window_handle = 0;
};

FocusRecord read_focus_record(IUIAutomationElement* element) {
  FocusRecord record;
  if (!element) return record;
  BSTR name = nullptr;
  if (SUCCEEDED(element->get_CurrentName(&name)) && name) {
    record.name = name;
    SysFreeString(name);
  }
  record.runtime_id = runtime_id(element);
  const auto read_long = [&](PROPERTYID property, LONG* out) {
    VARIANT value;
    VariantInit(&value);
    if (SUCCEEDED(element->GetCurrentPropertyValue(property, &value)) &&
        value.vt == VT_I4)
      *out = value.lVal;
    VariantClear(&value);
  };
  read_long(UIA_PositionInSetPropertyId, &record.position);
  read_long(UIA_SizeOfSetPropertyId, &record.size);
  read_long(UIA_ControlTypePropertyId, &record.control_type);
  read_long(UIA_NativeWindowHandlePropertyId, &record.native_window_handle);
  return record;
}

bool same_focus_record(const FocusRecord& a, const FocusRecord& b) {
  return a.name == b.name && a.runtime_id == b.runtime_id &&
         a.position == b.position && a.size == b.size &&
         a.control_type == b.control_type &&
         a.native_window_handle == b.native_window_handle;
}

std::wstring wide_of(const std::string& text) {
  if (text.empty()) return {};
  const int length = MultiByteToWideChar(
      CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  if (length <= 0) return {};
  std::wstring out(static_cast<size_t>(length), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(),
                      static_cast<int>(text.size()), out.data(), length);
  return out;
}

void print_focus_record(const char* label, const FocusRecord& record) {
  std::printf("%s: name='%ls' type=%ld hwnd=%ld runtime=", label,
              record.name.c_str(), record.control_type,
              record.native_window_handle);
  for (LONG part : record.runtime_id) std::printf(" %ld", part);
  std::printf(" pos=%ld size=%ld\n", record.position, record.size);
}

enum class FocusEventKind { FocusChanged, ElementSelected };

class EventSequence {
 public:
  void add(FocusEventKind kind) {
    std::lock_guard<std::mutex> lock(mu_);
    events_.push_back(kind);
  }
  void clear() {
    std::lock_guard<std::mutex> lock(mu_);
    events_.clear();
  }
  std::vector<FocusEventKind> snapshot() {
    std::lock_guard<std::mutex> lock(mu_);
    return events_;
  }

 private:
  std::mutex mu_;
  std::vector<FocusEventKind> events_;
};

void print_event_sequence(const std::vector<FocusEventKind>& sequence) {
  std::printf("  event order:");
  for (FocusEventKind kind : sequence) {
    std::printf(" %s", kind == FocusEventKind::FocusChanged ? "focus"
                                                             : "selected");
  }
  std::printf("\n");
}

class FocusHandler final : public IUIAutomationFocusChangedEventHandler {
 public:
  explicit FocusHandler(EventSequence& sequence) : sequence_(sequence) {}
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    if (iid == __uuidof(IUnknown) ||
        iid == __uuidof(IUIAutomationFocusChangedEventHandler)) {
      *out = this;
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE HandleFocusChangedEvent(
      IUIAutomationElement* sender) override {
    sequence_.add(FocusEventKind::FocusChanged);
    FocusRecord record = read_focus_record(sender);
    std::lock_guard<std::mutex> lock(mu_);
    records_.push_back(std::move(record));
    return S_OK;
  }
  void clear() {
    std::lock_guard<std::mutex> lock(mu_);
    records_.clear();
  }
  size_t size() {
    std::lock_guard<std::mutex> lock(mu_);
    return records_.size();
  }
  std::vector<FocusRecord> snapshot() {
    std::lock_guard<std::mutex> lock(mu_);
    return records_;
  }

 private:
  EventSequence& sequence_;
  std::mutex mu_;
  std::vector<FocusRecord> records_;
};

class SelectionHandler final : public IUIAutomationEventHandler {
 public:
  explicit SelectionHandler(EventSequence& sequence) : sequence_(sequence) {}
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    if (iid == __uuidof(IUnknown) ||
        iid == __uuidof(IUIAutomationEventHandler)) {
      *out = this;
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE HandleAutomationEvent(
      IUIAutomationElement* sender, EVENTID eventId) override {
    if (eventId != UIA_SelectionItem_ElementSelectedEventId) return S_OK;
    sequence_.add(FocusEventKind::ElementSelected);
    FocusRecord record = read_focus_record(sender);
    std::lock_guard<std::mutex> lock(mu_);
    records_.push_back(std::move(record));
    return S_OK;
  }
  void clear() {
    std::lock_guard<std::mutex> lock(mu_);
    records_.clear();
  }
  size_t size() {
    std::lock_guard<std::mutex> lock(mu_);
    return records_.size();
  }
  std::vector<FocusRecord> snapshot() {
    std::lock_guard<std::mutex> lock(mu_);
    return records_;
  }

 private:
  EventSequence& sequence_;
  std::mutex mu_;
  std::vector<FocusRecord> records_;
};

struct PropertyRecord {
  std::vector<LONG> sender_runtime_id;
  PROPERTYID property = 0;
  bool is_string = false;
  std::wstring text;
  bool is_bool = false;
  bool bool_value = false;
};

class PropertyHandler final : public IUIAutomationPropertyChangedEventHandler {
 public:
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    if (iid == __uuidof(IUnknown) ||
        iid == __uuidof(IUIAutomationPropertyChangedEventHandler)) {
      *out = this;
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE HandlePropertyChangedEvent(
      IUIAutomationElement* sender, PROPERTYID propertyId,
      VARIANT newValue) override {
    PropertyRecord record;
    record.sender_runtime_id = runtime_id(sender);
    record.property = propertyId;
    if (newValue.vt == VT_BSTR) {
      record.is_string = true;
      if (newValue.bstrVal) record.text = newValue.bstrVal;
    } else if (newValue.vt == VT_BOOL) {
      record.is_bool = true;
      record.bool_value = newValue.boolVal != VARIANT_FALSE;
    }
    std::lock_guard<std::mutex> lock(mu_);
    records_.push_back(std::move(record));
    return S_OK;
  }
  void clear() {
    std::lock_guard<std::mutex> lock(mu_);
    records_.clear();
  }
  std::vector<PropertyRecord> snapshot() {
    std::lock_guard<std::mutex> lock(mu_);
    return records_;
  }

 private:
  std::mutex mu_;
  std::vector<PropertyRecord> records_;
};

bool find_dialog_by_name(IUIAutomation* uia, IUIAutomationElement* root,
                         const wchar_t* name, IUIAutomationElement** out) {
  *out = nullptr;
  IUIAutomationCondition* name_condition = nullptr;
  IUIAutomationCondition* type_condition = nullptr;
  IUIAutomationCondition* both = nullptr;
  VARIANT name_value;
  VariantInit(&name_value);
  name_value.vt = VT_BSTR;
  name_value.bstrVal = SysAllocString(name);
  HRESULT hr = uia->CreatePropertyCondition(UIA_NamePropertyId, name_value,
                                            &name_condition);
  VariantClear(&name_value);
  if (FAILED(hr) || !name_condition) return false;
  VARIANT type_value;
  VariantInit(&type_value);
  type_value.vt = VT_I4;
  type_value.lVal = UIA_WindowControlTypeId;
  hr = uia->CreatePropertyCondition(UIA_ControlTypePropertyId, type_value,
                                    &type_condition);
  VariantClear(&type_value);
  if (FAILED(hr) || !type_condition) {
    name_condition->Release();
    return false;
  }
  hr = uia->CreateAndCondition(name_condition, type_condition, &both);
  name_condition->Release();
  type_condition->Release();
  if (FAILED(hr) || !both) return false;
  hr = root->FindFirst(TreeScope_Subtree, both, out);
  both->Release();
  return SUCCEEDED(hr) && *out != nullptr;
}

bool find_by_name(IUIAutomation* uia, IUIAutomationElement* root,
                  const wchar_t* name, IUIAutomationElement** out) {
  *out = nullptr;
  IUIAutomationCondition* condition = nullptr;
  VARIANT value;
  VariantInit(&value);
  value.vt = VT_BSTR;
  value.bstrVal = SysAllocString(name);
  HRESULT hr =
      uia->CreatePropertyCondition(UIA_NamePropertyId, value, &condition);
  VariantClear(&value);
  if (FAILED(hr) || !condition) return false;
  hr = root->FindFirst(TreeScope_Subtree, condition, out);
  condition->Release();
  return SUCCEEDED(hr) && *out != nullptr;
}

bool wait_name(IUIAutomationElement* element, const wchar_t* expected,
               int timeout_ms) {
  const ULONGLONG end = GetTickCount64() + timeout_ms;
  while (GetTickCount64() < end) {
    BSTR name = nullptr;
    HRESULT hr = element->get_CurrentName(&name);
    if (SUCCEEDED(hr) && name) {
      const bool match = wcscmp(name, expected) == 0;
      SysFreeString(name);
      if (match) return true;
    } else {
      SysFreeString(name);
    }
    Sleep(25);
  }
  return false;
}

bool wait_structure_events(TestState& state, int before, int timeout_ms) {
  const ULONGLONG end = GetTickCount64() + timeout_ms;
  while (GetTickCount64() < end) {
    if (state.structure_events.load() > before) return true;
    Sleep(25);
  }
  return state.structure_events.load() > before;
}

bool wait_structure_counter(std::atomic<int>& counter, int before,
                            int timeout_ms) {
  const ULONGLONG end = GetTickCount64() + timeout_ms;
  while (GetTickCount64() < end) {
    if (counter.load() > before) return true;
    Sleep(25);
  }
  return counter.load() > before;
}

template <typename Fn>
bool run_on_ui(Fn&& fn) {
  auto done = std::make_shared<std::promise<void>>();
  auto future = done->get_future();
  kumiko::post_to_ui([fn = std::forward<Fn>(fn), done]() mutable {
    fn();
    done->set_value();
  });
  return future.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
}

bool window_has_keyboard_focus(HWND hwnd) {
  if (!hwnd || !IsWindow(hwnd)) return false;
  if (GetForegroundWindow() != hwnd) return false;
  const DWORD thread = GetWindowThreadProcessId(hwnd, nullptr);
  if (!thread) return false;
  GUITHREADINFO info{};
  info.cbSize = sizeof(info);
  return GetGUIThreadInfo(thread, &info) && info.hwndFocus == hwnd;
}

bool wait_window_focused(HWND hwnd, int timeout_ms) {
  const ULONGLONG end = GetTickCount64() + timeout_ms;
  while (GetTickCount64() < end) {
    if (window_has_keyboard_focus(hwnd)) return true;
    Sleep(25);
  }
  return window_has_keyboard_focus(hwnd);
}

bool wait_atomic_true(std::atomic<bool>& flag, int timeout_ms) {
  const ULONGLONG end = GetTickCount64() + timeout_ms;
  while (GetTickCount64() < end) {
    if (flag.load()) return true;
    Sleep(25);
  }
  return flag.load();
}

enum class FocusAttempt { kFailed, kAlreadyFocused, kFocused };

FocusAttempt focus_window(TestState* state, HWND hwnd, const char* what) {
  if (!hwnd || !IsWindow(hwnd)) {
    std::printf("SKIP: %s: window is unavailable\n", what);
    state->skipped.fetch_add(1);
    return FocusAttempt::kFailed;
  }
  if (window_has_keyboard_focus(hwnd)) return FocusAttempt::kAlreadyFocused;
  for (int attempt = 0; attempt < 3; ++attempt) {
    if (!run_on_ui([hwnd] {
          if (!IsWindow(hwnd)) return;
          ShowWindow(hwnd, SW_SHOW);
          BringWindowToTop(hwnd);
          SetForegroundWindow(hwnd);
          SetFocus(hwnd);
        })) {
      std::printf("FAIL: UI thread did not run the focus request\n");
      state->failures.fetch_add(1);
      return FocusAttempt::kFailed;
    }
    if (wait_window_focused(hwnd, 800)) return FocusAttempt::kFocused;
  }
  std::printf("SKIP: %s: Windows refused the foreground change\n", what);
  state->skipped.fetch_add(1);
  return FocusAttempt::kFailed;
}

// UI Automation can deliver one raised focus event more than once to a
// same-process handler. Wait for at least `minimum` records and a quiet
// interval, then return the observed count.
size_t wait_for_focus_settled(FocusHandler& handler, size_t minimum,
                              int timeout_ms) {
  const ULONGLONG end = GetTickCount64() + timeout_ms;
  size_t last = 0;
  ULONGLONG stable_since = 0;
  while (GetTickCount64() < end) {
    const size_t count = handler.size();
    if (count >= minimum) {
      if (count != last || stable_since == 0) {
        last = count;
        stable_since = GetTickCount64();
      } else if (GetTickCount64() - stable_since >= 250) {
        return count;
      }
    } else {
      last = count;
      stable_since = 0;
    }
    Sleep(20);
  }
  return handler.size();
}

bool wait_for_focus_and_selected(FocusHandler& focus_handler,
                                 SelectionHandler& selection_handler,
                                 size_t focus_minimum, int timeout_ms) {
  const ULONGLONG end = GetTickCount64() + timeout_ms;
  size_t last_focus = 0;
  size_t last_selected = 0;
  ULONGLONG stable_since = 0;
  while (GetTickCount64() < end) {
    const size_t focus = focus_handler.size();
    const size_t selected = selection_handler.size();
    if (focus >= focus_minimum && selected > 0) {
      if (focus != last_focus || selected != last_selected ||
          stable_since == 0) {
        last_focus = focus;
        last_selected = selected;
        stable_since = GetTickCount64();
      } else if (GetTickCount64() - stable_since >= 250) {
        return true;
      }
    } else {
      last_focus = focus;
      last_selected = selected;
      stable_since = 0;
    }
    Sleep(20);
  }
  return focus_handler.size() >= focus_minimum &&
         selection_handler.size() > 0;
}

bool current_focus_record(IUIAutomation* uia, FocusRecord* out) {
  if (!uia || !out) return false;
  IUIAutomationElement* focused = nullptr;
  if (FAILED(uia->GetFocusedElement(&focused)) || !focused) return false;
  *out = read_focus_record(focused);
  focused->Release();
  return true;
}

bool records_match_current_focus(IUIAutomation* uia,
                                 const std::vector<FocusRecord>& records) {
  if (!uia || records.empty()) return false;
  FocusRecord focused;
  if (!current_focus_record(uia, &focused)) return false;
  for (const FocusRecord& record : records)
    if (!same_focus_record(record, focused)) return false;
  return true;
}

bool records_named(const std::vector<FocusRecord>& records,
                   const std::wstring& expected) {
  for (const FocusRecord& record : records)
    if (record.name != expected) return false;
  return true;
}

bool wait_rect_top(IUIAutomationElement* element, LONG expected,
                   int timeout_ms) {
  const ULONGLONG end = GetTickCount64() + timeout_ms;
  while (GetTickCount64() < end) {
    RECT rc{};
    if (SUCCEEDED(element->get_CurrentBoundingRectangle(&rc)) &&
        rc.top == expected)
      return true;
    Sleep(25);
  }
  RECT rc{};
  return SUCCEEDED(element->get_CurrentBoundingRectangle(&rc)) &&
         rc.top == expected;
}

bool wait_find_by_name(IUIAutomation* uia, IUIAutomationElement* root,
                       const wchar_t* name, IUIAutomationElement** out,
                       int timeout_ms) {
  *out = nullptr;
  const ULONGLONG end = GetTickCount64() + timeout_ms;
  while (GetTickCount64() < end) {
    if (find_by_name(uia, root, name, out)) return true;
    Sleep(25);
  }
  return find_by_name(uia, root, name, out);
}

bool wait_unavailable(IUIAutomationElement* element, int timeout_ms) {
  const ULONGLONG end = GetTickCount64() + timeout_ms;
  while (GetTickCount64() < end) {
    BSTR name = nullptr;
    const HRESULT hr = element->get_CurrentName(&name);
    SysFreeString(name);
    if (hr == UIA_E_ELEMENTNOTAVAILABLE) return true;
    Sleep(25);
  }
  return false;
}

struct WindowState {
  std::unique_ptr<kumiko::Widget> widget;
  kumiko::View* box = nullptr;
  kumiko::Button* held = nullptr;
  kumiko::Button* gone = nullptr;
  kumiko::ScrollView* scroll = nullptr;
  kumiko::Button* scrolled = nullptr;
  kumiko::TabStrip* tabs = nullptr;
  kumiko::Button* button = nullptr;
  kumiko::DialogLayer* confirm_layer = nullptr;
  std::unique_ptr<kumiko::Widget> native_dialog;
  std::atomic<uintptr_t> native_dialog_hwnd{0};
  std::atomic<bool> native_dialog_closed{false};
  kumiko::TextField* password_field = nullptr;
  kumiko::TextField* named_field = nullptr;
  kumiko::TextArea* notes_area = nullptr;
};

class SnapshotProbe final : public kumiko::WindowDelegate {
 public:
  void on_paint(kumiko::Canvas&) override {}
  kumiko::a11y::Node on_a11y_snapshot() override {
    snapshots.fetch_add(1);
    kumiko::a11y::Node root;
    kumiko::a11y::Node child;
    child.id = 0x1234;
    child.role = kumiko::a11y::Role::Button;
    child.name = "Probe control";
    child.bounds = {0, 0, 120, 28};
    child.enabled = true;
    child.focused = true;
    child.actions = kumiko::a11y::Action::Press |
                    kumiko::a11y::Action::Focus;
    root.children.push_back(std::move(child));
    return root;
  }
  std::atomic<int> snapshots{0};
};

struct ProbeState {
  SnapshotProbe delegate;
  std::unique_ptr<kumiko::Window> window;
  HWND hwnd = nullptr;
};

void run_client(TestState* state, WindowState* window_state,
                WindowState* second_state) {
  auto fail = [&](const char* message) {
    std::printf("FAIL: %s\n", message);
    state->failures.fetch_add(1);
  };
  const HRESULT coinit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  const bool com_ready = SUCCEEDED(coinit);
  IUIAutomation* uia = nullptr;
  IUIAutomationElement* window = nullptr;
  IUIAutomationElement* held_before[2] = {nullptr, nullptr};
  IUIAutomationElement* held_after = nullptr;
  IUIAutomationElement* gone_element = nullptr;
  IUIAutomationElement* scrolled_element = nullptr;
  bool focus_handler_added = false;
  bool selection_handler_added = false;
  bool property_handler_added = false;
  std::atomic<int> second_events{0};
  StructureHandler handler(state->structure_events);
  StructureHandler second_handler(second_events);
  EventSequence event_sequence;
  FocusHandler focus_handler(event_sequence);
  SelectionHandler selection_handler(event_sequence);
  PropertyHandler property_handler;

  if (com_ready) {
    const HRESULT hr = CoCreateInstance(
        __uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
        __uuidof(IUIAutomation), reinterpret_cast<void**>(&uia));
    if (FAILED(hr) || !uia) fail("CoCreateInstance(CUIAutomation) failed");
  } else {
    fail("CoInitializeEx failed");
  }
  const HWND hwnd = reinterpret_cast<HWND>(
      window_state->widget->window()->native_handle());
  if (uia && FAILED(uia->ElementFromHandle(hwnd, &window)))
    fail("ElementFromHandle failed");
  if (uia) {
    if (FAILED(uia->AddFocusChangedEventHandler(nullptr, &focus_handler)))
      fail("AddFocusChangedEventHandler failed");
    else
      focus_handler_added = true;
  }
  if (uia && window) {
    if (FAILED(uia->AddAutomationEventHandler(
            UIA_SelectionItem_ElementSelectedEventId, window,
            TreeScope_Subtree, nullptr, &selection_handler))) {
      fail("AddAutomationEventHandler failed");
    } else {
      selection_handler_added = true;
    }
  }
  if (uia && window) {
    PROPERTYID watched[] = {UIA_IsPasswordPropertyId, UIA_ValueValuePropertyId,
                            UIA_NamePropertyId, UIA_HelpTextPropertyId};
    if (FAILED(uia->AddPropertyChangedEventHandlerNativeArray(
            window, TreeScope_Subtree, nullptr, &property_handler, watched,
            static_cast<int>(sizeof(watched) / sizeof(watched[0]))))) {
      fail("AddPropertyChangedEventHandlerNativeArray failed");
    } else {
      property_handler_added = true;
    }
  }
  if (uia && window) {
    if (!find_by_name(uia, window, L"Held", &held_before[0]))
      fail("held element not found before subscription");
    IUIAutomationElement* second_window = nullptr;
    if (SUCCEEDED(uia->ElementFromHandle(hwnd, &second_window)) &&
        second_window) {
      if (!find_by_name(uia, second_window, L"Held", &held_before[1]))
        fail("held element not found from second root query");
      second_window->Release();
    }
    if (FAILED(uia->AddStructureChangedEventHandler(
            window, TreeScope_Subtree, nullptr, &handler))) {
      fail("AddStructureChangedEventHandler failed");
    }
    if (!find_by_name(uia, window, L"Held", &held_after))
      fail("held element not found after subscription");
    if (!find_by_name(uia, window, L"Gone", &gone_element))
      fail("removed element not found");
    if (!find_by_name(uia, window, L"Scrolled", &scrolled_element))
      fail("scrolled element not found");
  }

  std::vector<LONG> id_before;
  if (held_before[0]) id_before = runtime_id(held_before[0]);
  if (id_before.empty()) fail("held element has no runtime id");
  if (held_after) {
    const std::vector<LONG> id_after = runtime_id(held_after);
    if (id_after != id_before)
      fail("runtime id differs between elements of the same node");
  }

  auto skip_focus_part = [&](const char* what) {
    std::printf("SKIP: %s (foreground focus unavailable)\n", what);
    state->skipped.fetch_add(1);
  };

  auto held_name = [&]() -> std::wstring {
    return window_state->held ? wide_of(window_state->held->label())
                              : std::wstring();
  };

  auto wait_property_bool = [&](const std::vector<LONG>& sender_runtime,
                                PROPERTYID property, bool expected) -> bool {
    const ULONGLONG end = GetTickCount64() + 3000;
    while (GetTickCount64() < end) {
      for (const PropertyRecord& record : property_handler.snapshot()) {
        if (record.sender_runtime_id == sender_runtime &&
            record.property == property && record.is_bool &&
            record.bool_value == expected)
          return true;
      }
      Sleep(25);
    }
    return false;
  };
  auto wait_property_string = [&](const std::vector<LONG>& sender_runtime,
                                  PROPERTYID property,
                                  const std::wstring& expected) -> bool {
    const ULONGLONG end = GetTickCount64() + 3000;
    while (GetTickCount64() < end) {
      for (const PropertyRecord& record : property_handler.snapshot()) {
        if (record.sender_runtime_id == sender_runtime &&
            record.property == property && record.is_string &&
            record.text == expected)
          return true;
      }
      Sleep(25);
    }
    return false;
  };

  int focus_factor = 0;
  bool focus_enabled = false;
  int first_activation_count = -1;
  if (uia && window && focus_handler_added) {
    Sleep(100);
    focus_handler.clear();
    const FocusAttempt initial =
        focus_window(state, hwnd, "focusing the first window");
    if (initial != FocusAttempt::kFailed) {
      if (initial == FocusAttempt::kFocused) {
        const size_t count =
            wait_for_focus_settled(focus_handler, 1, 3000);
        if (count == 0) {
          fail("first activation of the first window sent no focus event");
        } else {
          const auto records = focus_handler.snapshot();
          first_activation_count = static_cast<int>(records.size());
          if (!records_named(records, L"Logs"))
            fail("first activation of the first window was not for its "
                 "focused tab");
          if (!records_match_current_focus(uia, records))
            fail("GetFocusedElement did not match the first window "
                 "activation event");
        }
        focus_handler.clear();
      }

      // Measure the delivery factor from a control focus change in the
      // active window; the first activation of a window can add a delivery.
      focus_handler.clear();
      if (!run_on_ui([&] {
            window_state->widget->root().set_focus(window_state->held);
          })) {
        fail("UI thread did not move focus to the Held button");
      }
      const size_t held_count =
          wait_for_focus_settled(focus_handler, 1, 3000);
      if (held_count == 0) {
        fail("active-window control focus sent no event");
      } else {
        const auto records = focus_handler.snapshot();
        const std::wstring expected = held_name();
        if (!records_named(records, expected))
          fail("active-window control focus event had the wrong name");
        if (!records_match_current_focus(uia, records))
          fail("GetFocusedElement did not match active control focus");
        focus_factor = static_cast<int>(records.size());
      }
      focus_handler.clear();
      if (!run_on_ui([&] {
            window_state->widget->root().set_focus(window_state->tabs);
          })) {
        fail("UI thread did not restore tab focus");
      }
      if (focus_factor > 0) {
        const size_t expected = static_cast<size_t>(focus_factor);
        const size_t count =
            wait_for_focus_settled(focus_handler, expected, 3000);
        if (count != expected) {
          fail("restoring the focused tab sent the wrong event count");
        } else {
          const auto records = focus_handler.snapshot();
          if (!records_named(records, L"Logs") ||
              !records_match_current_focus(uia, records))
            fail("restoring tab focus did not announce the focused tab");
        }
        if (first_activation_count >= 0 &&
            first_activation_count != focus_factor &&
            first_activation_count != focus_factor + 1) {
          fail("first activation of the first window sent the wrong event "
               "count");
        }
        focus_enabled = true;
      }
      focus_handler.clear();
    }
  }

  // Closing a tab before the focused TabStrip tab moves it to a new
  // position. UIA clients must see a new runtime id and one focus change
  // for that tab, including when it is the first change after connecting.
  if (uia && window && window_state->tabs) {
    IUIAutomationElement* tab_one = nullptr;
    IUIAutomationElement* tab_two = nullptr;
    IUIAutomationElement* tab_three = nullptr;
    IUIAutomationElement* tab_logs = nullptr;
    if (!find_by_name(uia, window, L"One", &tab_one) ||
        !find_by_name(uia, window, L"Two", &tab_two) ||
        !find_by_name(uia, window, L"Three", &tab_three) ||
        !find_by_name(uia, window, L"Logs", &tab_logs)) {
      fail("tab strip elements were not found");
    }
    const std::vector<LONG> two_id = runtime_id(tab_two);
    const std::vector<LONG> three_id = runtime_id(tab_three);
    const std::vector<LONG> logs_id = runtime_id(tab_logs);
    LONG logs_position = 0;
    if (!element_position(tab_logs, &logs_position) || logs_position != 4)
      fail("focused tab started at the wrong position");

    focus_handler.clear();
    Sleep(100);
    focus_handler.clear();
    const int close_events_before = state->structure_events.load();
    kumiko::post_to_ui([window_state] {
      window_state->tabs->set_tabs(
          {{"two", "Two"}, {"three", "Three"}, {"four", "Logs"}}, 2);
    });
    std::vector<FocusRecord> close_records;
    if (focus_enabled) {
      const size_t expected = static_cast<size_t>(focus_factor);
      const size_t count =
          wait_for_focus_settled(focus_handler, expected, 3000);
      if (count == 0)
        fail("closing a tab before the selected one sent no focus event");
      else if (count != expected)
        fail("closing a tab before the selected one sent the wrong focus "
             "event count");
      close_records = focus_handler.snapshot();
    } else {
      skip_focus_part("closing a tab focus event");
    }
    if (!wait_structure_events(*state, close_events_before, 3000))
      fail("no structure event for closing the first tab");
    IUIAutomationElement* logs_after = nullptr;
    IUIAutomationElement* two_after = nullptr;
    IUIAutomationElement* three_after = nullptr;
    if (!find_by_name(uia, window, L"Logs", &logs_after) ||
        !find_by_name(uia, window, L"Two", &two_after) ||
        !find_by_name(uia, window, L"Three", &three_after)) {
      fail("remaining tabs were not found after closing the first tab");
    }
    const std::vector<LONG> logs_id_after = runtime_id(logs_after);
    LONG logs_position_after = 0;
    if (!element_position(logs_after, &logs_position_after) ||
        logs_position_after != 3)
      fail("selected tab did not report its new position");
    if (logs_id_after == logs_id)
      fail("focused tab did not get a new runtime id");
    if (runtime_id(two_after) != two_id ||
        runtime_id(three_after) != three_id)
      fail("other tabs changed runtime id");
    if (focus_enabled &&
        (!records_named(close_records, L"Logs") ||
         !records_match_current_focus(uia, close_records))) {
      fail("closing a tab focus event did not match the selected tab");
    }
    for (const FocusRecord& record : close_records) {
      if (wcscmp(record.name.c_str(), L"Logs") != 0)
        fail("focus event was not for the selected tab");
      if (record.runtime_id != logs_id_after)
        fail("focus event did not carry the new runtime id");
      if (record.position != 3 || record.size != 3)
        fail("focus event did not carry the new position");
    }

    focus_handler.clear();
    const int rename_events_before = state->structure_events.load();
    kumiko::post_to_ui([window_state] {
      window_state->tabs->set_tabs(
          {{"two", "Two with a wider title"}, {"three", "Three"},
           {"four", "Logs"}},
          2);
    });
    if (!wait_name(two_after, L"Two with a wider title", 3000))
      fail("renamed tab name did not update");
    if (!wait_structure_events(*state, rename_events_before, 3000))
      fail("no structure event for renaming another tab");
    Sleep(250);
    if (!focus_handler.snapshot().empty())
      fail("renaming another tab sent a focus event");
    if (runtime_id(logs_after) != logs_id_after)
      fail("renaming another tab changed the focused tab runtime id");

    focus_handler.clear();
    const int add_events_before = state->structure_events.load();
    kumiko::post_to_ui([window_state] {
      window_state->tabs->set_tabs(
          {{"two", "Two with a wider title"}, {"three", "Three"},
           {"four", "Logs"}, {"five", "Five"}},
          2);
    });
    if (!wait_structure_events(*state, add_events_before, 3000))
      fail("no structure event for adding a tab after the selected one");
    IUIAutomationElement* tab_five = nullptr;
    if (!wait_find_by_name(uia, window, L"Five", &tab_five, 3000))
      fail("tab after the selected one was not found");
    Sleep(200);
    focus_handler.clear();
    const int close_after_events_before = state->structure_events.load();
    kumiko::post_to_ui([window_state] {
      window_state->tabs->set_tabs(
          {{"two", "Two with a wider title"}, {"three", "Three"},
           {"four", "Logs"}},
          2);
    });
    if (!wait_structure_events(*state, close_after_events_before, 3000))
      fail("no structure event for closing the tab after the selected one");
    if (tab_five && !wait_unavailable(tab_five, 3000))
      fail("closed tab after the selected one stayed available");
    Sleep(250);
    if (!focus_handler.snapshot().empty())
      fail("closing a tab after the selected one sent a focus event");
    IUIAutomationElement* logs_after_later = nullptr;
    if (!find_by_name(uia, window, L"Logs", &logs_after_later))
      fail("selected tab was not found after closing a later tab");
    else if (runtime_id(logs_after_later) != logs_id_after)
      fail("closing a tab after the selected one changed its runtime id");

    if (tab_one) tab_one->Release();
    if (tab_two) tab_two->Release();
    if (tab_three) tab_three->Release();
    if (tab_logs) tab_logs->Release();
    if (logs_after) logs_after->Release();
    if (two_after) two_after->Release();
    if (three_after) three_after->Release();
    if (tab_five) tab_five->Release();
    if (logs_after_later) logs_after_later->Release();
  }

  if (window && held_before[0] && held_before[1] && held_after) {
    for (int round = 1; round <= 3; ++round) {
      const std::string label = "Renamed " + std::to_string(round);
      const std::wstring wide =
          L"Renamed " + std::to_wstring(round);
      const int events_before = state->structure_events.load();
      kumiko::post_to_ui([window_state, label, round] {
        window_state->held->set_label(label);
        auto* extra = window_state->box->add_child(
            std::make_unique<kumiko::Label>("extra"));
        extra->set_bounds({10.0f, 100.0f + 20.0f * round, 80.0f, 20.0f});
      });
      if (!wait_name(held_before[0], wide.c_str(), 3000))
        fail("pre-subscription element did not see the rename");
      if (!wait_name(held_before[1], wide.c_str(), 3000))
        fail("second-root element did not see the rename");
      if (!wait_name(held_after, wide.c_str(), 3000))
        fail("post-subscription element did not see the rename");
      if (!wait_structure_events(*state, events_before, 3000))
        fail("no structure changed event for the added label");
      if (runtime_id(held_before[0]) != id_before)
        fail("runtime id changed across rename and structure change");
    }
  }

  if (window && gone_element && window_state->gone) {
    const int events_before = state->structure_events.load();
    kumiko::post_to_ui([window_state] {
      auto removed = window_state->box->remove_child(window_state->gone);
      removed.reset();
    });
    if (!wait_unavailable(gone_element, 3000))
      fail("removed element did not report UIA_E_ELEMENTNOTAVAILABLE");
    if (!wait_structure_events(*state, events_before, 3000))
      fail("no structure changed event for the removed button");
  }

  // Moving or scrolling invalidates cached positions even without a change
  // event; the next client request refreshes the tree once.
  const double scale = GetDpiForWindow(hwnd) / 96.0;
  POINT client_origin{0, 0};
  ClientToScreen(hwnd, &client_origin);
  const auto expected_top = [&](float logical_y) {
    return client_origin.y + static_cast<LONG>(logical_y * scale);
  };
  if (window && held_after) {
    RECT rc{};
    if (FAILED(held_after->get_CurrentBoundingRectangle(&rc))) {
      fail("could not read held button rectangle");
    } else if (rc.top != expected_top(10.0f)) {
      fail("held button started at the wrong position");
    }
    kumiko::post_to_ui([window_state] {
      window_state->held->set_bounds({10, 50, 90, 28});
    });
    if (!wait_rect_top(held_after, expected_top(50.0f), 3000))
      fail("moved button rectangle did not update");
  }
  if (window && scrolled_element && window_state->scroll) {
    RECT rc{};
    if (FAILED(scrolled_element->get_CurrentBoundingRectangle(&rc))) {
      fail("could not read scrolled button rectangle");
    } else if (rc.top != expected_top(110.0f)) {
      fail("scrolled button started at the wrong position");
    }
    kumiko::post_to_ui([window_state] {
      window_state->scroll->set_scroll_offset(10.0f);
    });
    if (!wait_rect_top(scrolled_element, expected_top(100.0f), 3000))
      fail("scrolled button rectangle did not update");
  }

  auto ensure_main_focus = [&]() -> bool {
    if (!focus_enabled) return false;
    focus_handler.clear();
    const FocusAttempt attempt =
        focus_window(state, hwnd, "focusing the first window");
    if (attempt == FocusAttempt::kFailed) return false;
    if (attempt == FocusAttempt::kFocused) {
      const size_t expected = static_cast<size_t>(focus_factor);
      const size_t count =
          wait_for_focus_settled(focus_handler, expected, 3000);
      if (count == 0) {
        fail("focus gain of the first window sent no focus event");
      } else if (count != expected) {
        fail("focus gain of the first window sent the wrong event count");
      } else if (!records_match_current_focus(uia, focus_handler.snapshot())) {
        fail("focus gain of the first window did not match GetFocusedElement");
      }
    }
    focus_handler.clear();
    return true;
  };

  // Focus moving to a widget that has just appeared is announced.
  if (uia && window && focus_handler_added && window_state->box) {
    if (!focus_enabled) {
      skip_focus_part("focus on a new button");
    } else if (ensure_main_focus()) {
      focus_handler.clear();
      if (!run_on_ui([window_state] {
            auto* added = window_state->box->add_child(
                std::make_unique<kumiko::Button>("New"));
            added->set_bounds({10, 160, 100, 28});
            window_state->widget->root().set_focus(added);
          })) {
        fail("UI thread did not focus the new button");
      }
      const size_t expected = static_cast<size_t>(focus_factor);
      const size_t count =
          wait_for_focus_settled(focus_handler, expected, 3000);
      if (count == 0) {
        fail("focus on a new button was not announced");
      } else if (count != expected) {
        fail("focus on a new button sent the wrong event count");
      } else {
        const auto records = focus_handler.snapshot();
        if (!records_named(records, L"New") ||
            !records_match_current_focus(uia, records))
          fail("new button focus event did not match GetFocusedElement");
      }
      focus_handler.clear();
    }
  }

  // Opening a confirm dialog moves focus to a new control inside it.
  if (uia && window && focus_handler_added && window_state->widget) {
    if (!focus_enabled) {
      skip_focus_part("focus in an in-window confirm dialog");
    } else if (ensure_main_focus()) {
      focus_handler.clear();
      if (!run_on_ui([window_state] {
            kumiko::ConfirmOptions options;
            options.ok_label = "Dialog OK";
            window_state->confirm_layer = kumiko::show_confirm(
                window_state->widget->root(), "Confirm", "Body", options);
          })) {
        fail("UI thread did not open the confirm dialog");
      }
      const size_t expected = static_cast<size_t>(focus_factor);
      const size_t count =
          wait_for_focus_settled(focus_handler, expected, 3000);
      if (count == 0) {
        fail("focus in a newly opened confirm dialog was not announced");
      } else if (count != expected) {
        fail("focus in a newly opened confirm dialog sent the wrong event "
             "count");
      } else {
        const auto records = focus_handler.snapshot();
        if (!records_named(records, L"Dialog OK") ||
            !records_match_current_focus(uia, records))
          fail("dialog focus event did not match GetFocusedElement");
      }
      focus_handler.clear();
      if (property_handler_added && window) {
        IUIAutomationElement* dialog_element = nullptr;
        if (!find_dialog_by_name(uia, window, L"Confirm", &dialog_element)) {
          fail("confirm dialog element not found");
        } else {
          bool is_dialog = false;
          LONG control_type = 0;
          const std::vector<LONG> dialog_id = runtime_id(dialog_element);
          if (!element_bool_property(dialog_element, UIA_IsDialogPropertyId,
                                     &is_dialog) ||
              !is_dialog) {
            fail("confirm dialog IsDialog property was not true");
          }
          if (!element_long_property(dialog_element,
                                     UIA_ControlTypePropertyId,
                                     &control_type) ||
              control_type != UIA_WindowControlTypeId) {
            fail("confirm dialog control type wrong");
          }
          if (element_string_property(dialog_element, UIA_NamePropertyId) !=
                  L"Confirm" ||
              element_string_property(dialog_element,
                                      UIA_HelpTextPropertyId) != L"Body") {
            fail("confirm dialog name or description wrong");
          }
          property_handler.clear();
          if (!run_on_ui([window_state] {
                if (!window_state->confirm_layer) return;
                window_state->confirm_layer->set_accessible_name(
                    "Confirm renamed");
                window_state->confirm_layer->set_accessible_description(
                    "Updated body");
              })) {
            fail("UI thread did not rename the confirm dialog");
          }
          if (!wait_property_string(dialog_id, UIA_NamePropertyId,
                                    L"Confirm renamed") ||
              !wait_property_string(dialog_id, UIA_HelpTextPropertyId,
                                    L"Updated body")) {
            fail("dialog name or description property change missing");
          }
          if (element_string_property(dialog_element, UIA_NamePropertyId) !=
                  L"Confirm renamed" ||
              element_string_property(dialog_element,
                                      UIA_HelpTextPropertyId) !=
                  L"Updated body") {
            fail("dialog name or description did not update");
          }
          dialog_element->Release();
        }
      }
      if (!run_on_ui([window_state] {
            if (!window_state->confirm_layer) return;
            window_state->confirm_layer->close();
            window_state->confirm_layer = nullptr;
          })) {
        fail("UI thread did not close the confirm dialog");
      }
      wait_for_focus_settled(focus_handler,
                             static_cast<size_t>(focus_factor), 3000);
      focus_handler.clear();
    }
  }

  // A structure change of the second window's root must reach only that
  // window.
  if (uia && second_state && second_state->widget && second_state->box) {
    const HWND second_hwnd = reinterpret_cast<HWND>(
        second_state->widget->window()->native_handle());
    IUIAutomationElement* second_window = nullptr;
    if (SUCCEEDED(uia->ElementFromHandle(second_hwnd, &second_window)) &&
        second_window) {
      bool second_handler_added = false;
      if (FAILED(uia->AddStructureChangedEventHandler(
              second_window, TreeScope_Subtree, nullptr, &second_handler))) {
        fail("second window structure handler could not be added");
      } else {
        second_handler_added = true;
      }
      if (second_handler_added) {
        const int first_before = state->structure_events.load();
        const int second_before = second_events.load();
        kumiko::post_to_ui([second_state] {
          auto* added = second_state->widget->root().add_child(
              std::make_unique<kumiko::Button>("Second added"));
          added->set_bounds({10, 60, 120, 28});
        });
        if (!wait_structure_counter(second_events, second_before, 3000))
          fail("no structure event for the second window");
        Sleep(250);
        if (state->structure_events.load() != first_before)
          fail("structure event for the second window reached the first");
      }
      second_window->Release();
    } else {
      fail("second window element could not be found");
    }
  }

  auto check_current_focus_delivery =
      [&](const char* what, const std::wstring& expected_name,
          HWND expected_window_element, bool allow_extra) -> bool {
    const size_t expected = static_cast<size_t>(focus_factor);
    const size_t max_expected = expected + (allow_extra ? 1 : 0);
    const size_t count =
        wait_for_focus_settled(focus_handler, expected, 3000);
    if (count == 0) {
      std::printf("FAIL: %s sent no focus event\n", what);
      state->failures.fetch_add(1);
      return false;
    }
    if (count < expected || count > max_expected) {
      if (max_expected == expected) {
        std::printf("FAIL: %s sent %zu focus deliveries, expected %zu\n",
                    what, count, expected);
      } else {
        std::printf("FAIL: %s sent %zu focus deliveries, expected %zu or "
                    "%zu\n",
                    what, count, expected, max_expected);
      }
      state->failures.fetch_add(1);
      return false;
    }
    const auto records = focus_handler.snapshot();
    if (expected_window_element) {
      IUIAutomationElement* window_element = nullptr;
      if (FAILED(uia->ElementFromHandle(expected_window_element,
                                        &window_element)) ||
          !window_element) {
        std::printf("FAIL: %s window element was not found\n", what);
        state->failures.fetch_add(1);
        return false;
      }
      const FocusRecord window_record = read_focus_record(window_element);
      window_element->Release();
      FocusRecord focused;
      const bool have_focused = current_focus_record(uia, &focused);
      std::printf("window focus deliveries for %s:\n", what);
      for (const FocusRecord& record : records)
        print_focus_record("  record", record);
      if (have_focused) print_focus_record("  focused", focused);
      print_focus_record("  window", window_record);
      if (!have_focused) {
        std::printf("FAIL: %s could not read GetFocusedElement\n", what);
        state->failures.fetch_add(1);
        return false;
      }
      bool all_have_handle =
          window_record.native_window_handle != 0 &&
          focused.native_window_handle == window_record.native_window_handle;
      bool all_have_runtime =
          !window_record.runtime_id.empty() &&
          focused.runtime_id == window_record.runtime_id;
      for (const FocusRecord& record : records) {
        if (record.native_window_handle != window_record.native_window_handle)
          all_have_handle = false;
        if (record.runtime_id != window_record.runtime_id)
          all_have_runtime = false;
      }
      std::printf("  identity: native window handle=%s runtime id=%s\n",
                  all_have_handle ? "yes" : "no",
                  all_have_runtime ? "yes" : "no");
      if (!all_have_handle && !all_have_runtime) {
        std::printf("FAIL: %s did not identify the focused window by "
                    "native window handle or runtime id\n",
                    what);
        state->failures.fetch_add(1);
        return false;
      }
      return true;
    }
    if (!expected_name.empty() && !records_named(records, expected_name)) {
      std::printf("FAIL: %s was not for %ls\n", what,
                  expected_name.c_str());
      state->failures.fetch_add(1);
      return false;
    }
    if (!records_match_current_focus(uia, records)) {
      std::printf("FAIL: %s did not match GetFocusedElement\n", what);
      state->failures.fetch_add(1);
      return false;
    }
    return true;
  };

  bool focus_checks_ready = false;
  if (uia && window && focus_handler_added) {
    if (focus_enabled && ensure_main_focus()) {
      focus_handler.clear();
      bool changed = false;
      if (!run_on_ui([&] {
            changed = window_state->widget->root().focused() !=
                      window_state->held;
            window_state->widget->root().set_focus(window_state->held);
            kumiko::a11y::flush_changes();
          })) {
        fail("UI thread did not focus Held for window tests");
      }
      if (changed)
        check_current_focus_delivery("focusing Held in the active window",
                                     held_name(), nullptr, false);
      focus_handler.clear();
      focus_checks_ready = true;
    } else if (!focus_enabled) {
      skip_focus_part("window activation focus checks");
    }
  }

  // A second window takes the focus and gives it back. With no control
  // focused in the second window, the event is for the window element.
  if (focus_checks_ready && second_state && second_state->widget) {
    const HWND second_hwnd = reinterpret_cast<HWND>(
        second_state->widget->window()->native_handle());
    focus_handler.clear();
    const FocusAttempt to_second =
        focus_window(state, second_hwnd,
                     "focusing the second window with no focused control");
    if (to_second == FocusAttempt::kFocused) {
      check_current_focus_delivery(
          "focusing the second window with no focused control",
          std::wstring(), second_hwnd, false);
      focus_handler.clear();
    }
    if (to_second != FocusAttempt::kFailed) {
      focus_handler.clear();
      const FocusAttempt back =
          focus_window(state, hwnd,
                       "returning focus to the first window");
      if (back == FocusAttempt::kFocused) {
        check_current_focus_delivery("returning focus to the first window",
                                     held_name(), nullptr, false);
        focus_handler.clear();
      }
    }
  }

  // Moving the control focus inside an inactive window raises no event.
  // Focusing that window later announces its current control.
  if (focus_checks_ready && second_state && second_state->widget &&
      second_state->button) {
    if (ensure_main_focus()) {
      focus_handler.clear();
      if (!run_on_ui([second_state] {
            second_state->widget->root().set_focus(second_state->button);
            kumiko::a11y::flush_changes();
          })) {
        fail("UI thread did not focus the inactive window control");
      }
      Sleep(250);
      if (focus_handler.size() != 0)
        fail("focusing a control in an inactive window sent a focus event");
      FocusRecord focused;
      if (!current_focus_record(uia, &focused) ||
          focused.name != held_name())
        fail("focusing an inactive window changed GetFocusedElement");
      const HWND second_hwnd = reinterpret_cast<HWND>(
          second_state->widget->window()->native_handle());
      focus_handler.clear();
      const FocusAttempt to_second =
          focus_window(state, second_hwnd,
                       "focusing the second window with a focused control");
      if (to_second == FocusAttempt::kFocused) {
        check_current_focus_delivery(
            "focusing the second window with a focused control",
            L"Second button", nullptr, false);
        focus_handler.clear();
        const FocusAttempt back =
            focus_window(state, hwnd,
                         "returning focus after inactive control test");
        if (back == FocusAttempt::kFocused) {
          check_current_focus_delivery(
              "returning focus after inactive control test", held_name(),
              nullptr, false);
          focus_handler.clear();
        }
      }
    }
  }

  // A native dialog announces its focused control once when it opens and
  // announces the first window's final control once when it closes.
  if (focus_checks_ready && window_state->widget) {
    if (ensure_main_focus()) {
      focus_handler.clear();
      bool changed = false;
      if (!run_on_ui([&] {
            changed = window_state->widget->root().focused() !=
                      window_state->held;
            window_state->widget->root().set_focus(window_state->held);
            kumiko::a11y::flush_changes();
          })) {
        fail("UI thread did not focus Held before dialog test");
      }
      if (changed) {
        check_current_focus_delivery("focusing Held before dialog test",
                                     held_name(), nullptr, false);
        focus_handler.clear();
      }
      focus_handler.clear();
      if (!run_on_ui([window_state] {
            window_state->native_dialog_closed.store(false);
            kumiko::ConfirmOptions options;
            options.ok_label = "Native OK";
            window_state->native_dialog = kumiko::show_native_confirm(
                *window_state->widget, "Native Confirm", "Body", options,
                [window_state] {
                  window_state->native_dialog.reset();
                  window_state->native_dialog_hwnd.store(0);
                  window_state->native_dialog_closed.store(true);
                });
            if (window_state->native_dialog) {
              window_state->native_dialog_hwnd.store(
                  window_state->native_dialog->window()->native_handle());
            }
          })) {
        fail("UI thread did not open the native dialog");
      }
      const HWND dialog_hwnd = reinterpret_cast<HWND>(
          window_state->native_dialog_hwnd.load());
      if (!dialog_hwnd) {
        fail("native dialog was not created");
      } else if (!wait_window_focused(dialog_hwnd, 3000)) {
        std::printf("SKIP: focusing the native dialog: Windows refused the "
                    "foreground change\n");
        state->skipped.fetch_add(1);
        focus_handler.clear();
        if (!run_on_ui([window_state] {
              if (!window_state->native_dialog) return;
              kumiko::KeyEvent key{};
              key.kind = kumiko::KeyKind::Down;
              key.vk = kumiko::kKeyEscape;
              window_state->native_dialog->on_key(key);
            })) {
          fail("UI thread did not close the unfocused native dialog");
        }
        if (!wait_atomic_true(window_state->native_dialog_closed, 3000))
          fail("the unfocused native dialog did not close");
        focus_handler.clear();
      } else {
        check_current_focus_delivery("opening a native dialog", L"Native OK",
                                     nullptr, true);
        focus_handler.clear();
        if (!run_on_ui([window_state] {
              if (!window_state->native_dialog) return;
              kumiko::KeyEvent key{};
              key.kind = kumiko::KeyKind::Down;
              key.vk = kumiko::kKeyEscape;
              window_state->native_dialog->on_key(key);
              window_state->widget->root().set_focus(window_state->tabs);
            })) {
          fail("UI thread did not close the native dialog");
        }
        if (!wait_atomic_true(window_state->native_dialog_closed, 3000))
          fail("the native dialog did not close");
        if (!wait_window_focused(hwnd, 3000)) {
          std::printf("SKIP: closing the native dialog: focus did not return "
                      "to the first window\n");
          state->skipped.fetch_add(1);
          focus_handler.clear();
          focus_window(state, hwnd,
                       "focusing the first window after dialog close");
          focus_handler.clear();
        } else {
          check_current_focus_delivery(
              "closing a native dialog with a same-step focus change",
              L"Logs", nullptr, false);
          focus_handler.clear();
        }
      }
    }
  }

  // A window closed while it has the focus leaves no stale event; focus
  // returns to the first window and announces its control.
  if (focus_checks_ready && second_state && second_state->widget &&
      second_state->button) {
    if (ensure_main_focus()) {
      focus_handler.clear();
      bool changed = false;
      if (!run_on_ui([&] {
            changed = window_state->widget->root().focused() !=
                      window_state->held;
            window_state->widget->root().set_focus(window_state->held);
            kumiko::a11y::flush_changes();
          })) {
        fail("UI thread did not focus Held before close test");
      }
      if (changed) {
        check_current_focus_delivery("focusing Held before close test",
                                     held_name(), nullptr, false);
        focus_handler.clear();
      }
      focus_handler.clear();
      if (!run_on_ui([second_state] {
            second_state->widget->root().set_focus(second_state->button);
            kumiko::a11y::flush_changes();
          })) {
        fail("UI thread did not focus the second window control");
      }
      focus_handler.clear();
      const HWND second_hwnd = reinterpret_cast<HWND>(
          second_state->widget->window()->native_handle());
      const FocusAttempt second_focus =
          focus_window(state, second_hwnd,
                       "focusing the second window before closing it");
      if (second_focus != FocusAttempt::kFailed) {
        if (second_focus == FocusAttempt::kFocused) {
          check_current_focus_delivery(
              "focusing the second window before closing it",
              L"Second button", nullptr, false);
        }
        focus_handler.clear();
        if (!run_on_ui([second_state] {
              second_state->widget.reset();
              second_state->box = nullptr;
              second_state->button = nullptr;
            })) {
          fail("UI thread did not close the focused second window");
        }
        const FocusAttempt main_after =
            focus_window(state, hwnd,
                         "focusing the first window after closing the second");
        if (main_after != FocusAttempt::kFailed) {
          check_current_focus_delivery(
              "closing the focused second window", held_name(), nullptr,
              false);
        }
        focus_handler.clear();
      } else {
        focus_handler.clear();
        run_on_ui([second_state] {
          if (second_state->widget) {
            second_state->widget.reset();
            second_state->box = nullptr;
            second_state->button = nullptr;
          }
        });
        focus_handler.clear();
      }
    }
  }

  // Keyboard selection and deletion of the focused tab interleave element
  // selected and focus changed deliveries for the new tab, without a focus
  // delivery overtaking the selected deliveries.
  if (focus_checks_ready && uia && window && window_state->tabs &&
      selection_handler_added) {
    auto check_tab_selection_order =
        [&](const char* what, const std::wstring& expected_name) -> bool {
      const size_t expected = static_cast<size_t>(focus_factor);
      if (!wait_for_focus_and_selected(focus_handler, selection_handler,
                                       expected, 3000)) {
        std::printf("FAIL: %s did not send both selected and focus events\n",
                    what);
        state->failures.fetch_add(1);
        return false;
      }
      const auto focus_records = focus_handler.snapshot();
      const auto selected_records = selection_handler.snapshot();
      bool ok = true;
      if (focus_records.size() != expected) {
        std::printf("FAIL: %s sent %zu focus deliveries, expected %zu\n",
                    what, focus_records.size(), expected);
        state->failures.fetch_add(1);
        ok = false;
      }
      if (!records_named(focus_records, expected_name) ||
          !records_match_current_focus(uia, focus_records)) {
        std::printf("FAIL: %s focus event was not for the new tab\n", what);
        state->failures.fetch_add(1);
        ok = false;
      }
      if (selected_records.size() != expected) {
        std::printf("FAIL: %s sent %zu selected deliveries, expected %zu\n",
                    what, selected_records.size(), expected);
        state->failures.fetch_add(1);
        ok = false;
      }
      if (selected_records.empty() ||
          !records_named(selected_records, expected_name) ||
          !records_match_current_focus(uia, selected_records)) {
        std::printf("FAIL: %s element selected event was not for the new tab\n",
                    what);
        state->failures.fetch_add(1);
        ok = false;
      }
      const auto order = event_sequence.snapshot();
      bool prefix_ok = true;
      size_t selected_deliveries = 0;
      size_t focus_deliveries = 0;
      for (FocusEventKind kind : order) {
        if (kind == FocusEventKind::ElementSelected) {
          ++selected_deliveries;
        } else {
          ++focus_deliveries;
          if (focus_deliveries > selected_deliveries) prefix_ok = false;
        }
      }
      if (!prefix_ok || selected_deliveries != expected ||
          focus_deliveries != expected) {
        std::printf("FAIL: %s event order or counts wrong (selected %zu, "
                    "focus %zu, expected each %zu)\n",
                    what, selected_deliveries, focus_deliveries, expected);
        print_event_sequence(order);
        state->failures.fetch_add(1);
        ok = false;
      }
      return ok;
    };

    bool input_blocked = true;
    if (!run_on_ui([&] {
          input_blocked = window_state->widget->root().input_blocked();
        })) {
      fail("UI thread did not check input-blocked state before tab order "
           "tests");
    } else if (input_blocked) {
      fail("the first window is still input-blocked before tab order tests");
    } else if (ensure_main_focus()) {
      focus_handler.clear();
      selection_handler.clear();
      event_sequence.clear();
      bool changed = false;
      if (!run_on_ui([&] {
            auto* tabs = window_state->tabs;
            tabs->set_on_close([window_state](int index) {
              auto* tabs = window_state->tabs;
              if (!tabs || index < 0 || index >= tabs->item_count()) return;
              std::vector<kumiko::TabStrip::Item> items;
              for (int i = 0; i < tabs->item_count(); ++i) {
                if (i == index) continue;
                items.push_back({tabs->item_id(i), tabs->title(i)});
              }
              const int old_selected = tabs->selected();
              int next = old_selected;
              if (items.empty()) {
                next = -1;
              } else if (index < old_selected) {
                next = old_selected - 1;
              } else if (index == old_selected) {
                next = index < static_cast<int>(items.size())
                           ? index
                           : static_cast<int>(items.size()) - 1;
              }
              tabs->set_tabs(std::move(items), next);
            });
            changed = window_state->widget->root().focused() != tabs;
            window_state->widget->root().set_focus(tabs);
            kumiko::a11y::flush_changes();
          })) {
        fail("UI thread did not focus the tab strip for tab order tests");
      }
      if (changed) {
        const size_t expected = static_cast<size_t>(focus_factor);
        const size_t count =
            wait_for_focus_settled(focus_handler, expected, 3000);
        if (count != expected)
          fail("focusing the tab strip sent the wrong event count");
      }
      focus_handler.clear();
      selection_handler.clear();
      event_sequence.clear();

      auto send_key = [&](uint32_t vk, const char* what) -> bool {
        bool handled = false;
        if (!run_on_ui([&] {
              kumiko::KeyEvent key{};
              key.kind = kumiko::KeyKind::Down;
              key.vk = vk;
              handled = window_state->widget->root().dispatch_key(key);
            })) {
          std::printf("FAIL: UI thread did not dispatch %s\n", what);
          state->failures.fetch_add(1);
          return false;
        }
        if (!handled) {
          std::printf("FAIL: the tab strip did not handle %s\n", what);
          state->failures.fetch_add(1);
          return false;
        }
        return true;
      };
      if (send_key(kumiko::kKeyLeft, "Left")) {
        check_tab_selection_order("moving tab selection with the keyboard",
                                  L"Three");
      }
      focus_handler.clear();
      selection_handler.clear();
      event_sequence.clear();
      if (send_key(kumiko::kKeyDelete, "Delete")) {
        check_tab_selection_order(
            "deleting the selected and focused tab", L"Logs");
      }
      focus_handler.clear();
      selection_handler.clear();
      event_sequence.clear();
    }
  }

  // Password state, hidden text and field names through UIA.
  if (uia && window && property_handler_added &&
      window_state->password_field && window_state->named_field &&
      window_state->notes_area) {
    IUIAutomationElement* password_element = nullptr;
    if (!find_by_name(uia, window, L"Password", &password_element)) {
      fail("password field element not found");
    } else {
      const std::vector<LONG> password_id = runtime_id(password_element);
      bool is_password = true;
      if (!element_bool_property(password_element, UIA_IsPasswordPropertyId,
                                 &is_password) ||
          is_password) {
        fail("visible password field reported IsPassword");
      }
      if (element_string_property(password_element,
                                  UIA_ValueValuePropertyId) !=
          L"TopSecret42") {
        fail("visible password field value wrong");
      }
      property_handler.clear();
      if (!run_on_ui([window_state] {
            window_state->password_field->set_password(true);
          })) {
        fail("UI thread did not enable password mode");
      }
      if (!wait_property_bool(password_id, UIA_IsPasswordPropertyId, true)) {
        fail("password state property change missing");
      }
      Sleep(150);
      if (!element_bool_property(password_element, UIA_IsPasswordPropertyId,
                                 &is_password) ||
          !is_password ||
          !element_string_property(password_element,
                                   UIA_ValueValuePropertyId).empty()) {
        fail("password field UIA properties wrong");
      }
      for (const PropertyRecord& record : property_handler.snapshot()) {
        if (record.sender_runtime_id == password_id && record.is_string &&
            record.text.find(L"TopSecret42") != std::wstring::npos) {
          fail("password switch property event carried old text");
          break;
        }
      }
      IUIAutomationValuePattern* value_pattern = nullptr;
      if (FAILED(password_element->GetCurrentPattern(
              UIA_ValuePatternId,
              reinterpret_cast<IUnknown**>(&value_pattern))) ||
          !value_pattern) {
        fail("password field ValuePattern missing");
      } else {
        property_handler.clear();
        BSTR changed_secret = SysAllocString(L"ChangedSecret");
        if (FAILED(value_pattern->SetValue(changed_secret)))
          fail("password field SetValue failed");
        SysFreeString(changed_secret);
        bool updated = false;
        if (!run_on_ui([&] {
              updated = window_state->password_field->password() &&
                        window_state->password_field->text() ==
                            "ChangedSecret";
            })) {
          fail("UI thread did not report password field text");
        }
        if (!updated) fail("password field SetValue did not update field");
        if (!element_string_property(password_element,
                                     UIA_ValueValuePropertyId).empty())
          fail("password field exposed value after SetValue");
        Sleep(150);
        for (const PropertyRecord& record : property_handler.snapshot()) {
          if (record.sender_runtime_id == password_id && record.is_string &&
              record.text.find(L"ChangedSecret") != std::wstring::npos) {
            fail("password edit property event carried text");
            break;
          }
        }
        value_pattern->Release();
      }
      property_handler.clear();
      if (!run_on_ui([window_state] {
            window_state->password_field->set_password(false);
          })) {
        fail("UI thread did not disable password mode");
      }
      if (!wait_property_bool(password_id, UIA_IsPasswordPropertyId, false)) {
        fail("leaving password mode property change missing");
      }
      Sleep(150);
      if (!element_bool_property(password_element, UIA_IsPasswordPropertyId,
                                 &is_password) ||
          is_password ||
          element_string_property(password_element,
                                  UIA_ValueValuePropertyId) !=
              L"ChangedSecret") {
        fail("visible field after password mode wrong");
      }
      password_element->Release();
    }

    IUIAutomationElement* named_element = nullptr;
    if (!find_by_name(uia, window, L"Account name", &named_element)) {
      fail("named text field element not found");
    } else {
      const std::vector<LONG> named_id = runtime_id(named_element);
      if (element_string_property(named_element, UIA_NamePropertyId) !=
          L"Account name") {
        fail("named text field name wrong");
      }
      property_handler.clear();
      if (!run_on_ui([window_state] {
            window_state->named_field->set_accessible_name("");
          })) {
        fail("UI thread did not clear text field name");
      }
      if (!wait_property_string(named_id, UIA_NamePropertyId, std::wstring()) ||
          !element_string_property(named_element, UIA_NamePropertyId).empty()) {
        fail("clearing text field name did not update UIA name");
      }
      property_handler.clear();
      if (!run_on_ui([window_state] {
            window_state->named_field->set_placeholder("Ignored placeholder");
          })) {
        fail("UI thread did not set text field placeholder");
      }
      if (!wait_property_string(named_id, UIA_NamePropertyId,
                                L"Ignored placeholder") ||
          element_string_property(named_element, UIA_NamePropertyId) !=
              L"Ignored placeholder") {
        fail("text field placeholder fallback name did not update");
      }
      property_handler.clear();
      if (!run_on_ui([window_state] {
            window_state->named_field->set_accessible_name("Account name");
          })) {
        fail("UI thread did not restore text field name");
      }
      if (!wait_property_string(named_id, UIA_NamePropertyId,
                                L"Account name")) {
        fail("restored text field name property change missing");
      }
      property_handler.clear();
      if (!run_on_ui([window_state] {
            window_state->named_field->set_placeholder(
                "Ignored placeholder two");
          })) {
        fail("UI thread did not change hidden placeholder");
      }
      Sleep(250);
      for (const PropertyRecord& record : property_handler.snapshot()) {
        if (record.sender_runtime_id == named_id &&
            record.property == UIA_NamePropertyId) {
          fail("placeholder change below set name sent a UIA name change");
          break;
        }
      }
      if (element_string_property(named_element, UIA_NamePropertyId) !=
          L"Account name") {
        fail("placeholder change below set name changed UIA name");
      }
      named_element->Release();
    }

    IUIAutomationElement* notes_element = nullptr;
    if (!find_by_name(uia, window, L"Notes placeholder", &notes_element)) {
      fail("placeholder text area element not found");
    } else {
      const std::vector<LONG> notes_id = runtime_id(notes_element);
      if (element_string_property(notes_element, UIA_NamePropertyId) !=
          L"Notes placeholder") {
        fail("text area placeholder fallback name wrong");
      }
      property_handler.clear();
      if (!run_on_ui([window_state] {
            window_state->notes_area->set_accessible_name("Notes");
          })) {
        fail("UI thread did not set text area name");
      }
      if (!wait_property_string(notes_id, UIA_NamePropertyId, L"Notes") ||
          element_string_property(notes_element, UIA_NamePropertyId) !=
              L"Notes") {
        fail("text area accessible name did not update");
      }
      property_handler.clear();
      if (!run_on_ui([window_state] {
            window_state->notes_area->set_placeholder("Other notes");
          })) {
        fail("UI thread did not change text area placeholder");
      }
      Sleep(250);
      for (const PropertyRecord& record : property_handler.snapshot()) {
        if (record.sender_runtime_id == notes_id &&
            record.property == UIA_NamePropertyId) {
          fail("text area placeholder change below set name sent a name "
               "change");
          break;
        }
      }
      if (element_string_property(notes_element, UIA_NamePropertyId) !=
          L"Notes") {
        fail("text area placeholder change below set name changed name");
      }
      property_handler.clear();
      if (!run_on_ui([window_state] {
            window_state->notes_area->set_accessible_name("");
          })) {
        fail("UI thread did not clear text area name");
      }
      if (!wait_property_string(notes_id, UIA_NamePropertyId,
                                L"Other notes") ||
          element_string_property(notes_element, UIA_NamePropertyId) !=
              L"Other notes") {
        fail("text area placeholder fallback after clear wrong");
      }
      notes_element->Release();
    }
  }

  // The UIA window name follows the native window title.
  if (uia && window && window_state->widget) {
    if (!run_on_ui([window_state] {
          window_state->widget->window()->set_title("Renamed Документ");
        })) {
      fail("UI thread did not change the window title");
    } else {
      const std::wstring expected = wide_of("Renamed Документ");
      bool updated = false;
      const ULONGLONG end = GetTickCount64() + 3000;
      while (GetTickCount64() < end) {
        if (element_string_property(window, UIA_NamePropertyId) == expected) {
          updated = true;
          break;
        }
        Sleep(25);
      }
      if (!updated) fail("window title did not update the UIA name");
    }
  }

  // With no client listening, focusing a window creates no provider and
  // takes no snapshot; a later client still finds the focused control.
  if (uia) {
    uia->RemoveAllEventHandlers();
    focus_handler_added = false;
    Sleep(100);
    if (UiaClientsAreListening()) {
      std::printf("SKIP: no-listener window focus check because another UIA "
                  "client is listening\n");
      state->skipped.fetch_add(1);
    } else {
      ProbeState probe;
      bool created = false;
      if (!run_on_ui([&] {
            kumiko::WindowDesc desc;
            desc.title = "win32 a11y probe";
            desc.width = 240;
            desc.height = 120;
            probe.window = kumiko::Window::create(desc, probe.delegate);
            if (probe.window) {
              probe.hwnd = reinterpret_cast<HWND>(
                  probe.window->native_handle());
              probe.window->show();
              created = true;
            }
          })) {
        fail("UI thread did not create the probe window");
      }
      if (!created || !probe.hwnd) {
        fail("probe window was not created");
      } else {
        const FocusAttempt probe_focus =
            focus_window(state, probe.hwnd,
                         "focusing a probe window with no UIA client");
        if (probe_focus != FocusAttempt::kFailed) {
          Sleep(200);
          if (probe.delegate.snapshots.load() != 0)
            fail("window focus with no UIA client took an accessibility "
                 "snapshot");
          IUIAutomationElement* focused = nullptr;
          if (FAILED(uia->GetFocusedElement(&focused)) || !focused) {
            fail("late client could not get the focused element");
          } else {
            const FocusRecord record = read_focus_record(focused);
            if (record.name != L"Probe control")
              fail("late client got the wrong focused element");
            focused->Release();
          }
          if (probe.delegate.snapshots.load() == 0)
            fail("late client did not query the focused window provider");
        }
        run_on_ui([&] {
          probe.window.reset();
          probe.hwnd = nullptr;
        });
      }
    }
  }

  for (IUIAutomationElement* element : held_before)
    if (element) element->Release();
  if (held_after) held_after->Release();
  if (gone_element) gone_element->Release();
  if (scrolled_element) scrolled_element->Release();
  if (uia) uia->RemoveAllEventHandlers();
  if (window) window->Release();
  if (uia) uia->Release();
  if (com_ready) CoUninitialize();
  kumiko::post_to_ui([] { kumiko::quit(); });
}

}  // namespace

int main() {
  WindowState window_state;
  kumiko::WindowDesc desc;
  desc.title = "win32 a11y test";
  desc.width = 360;
  desc.height = 360;
  window_state.widget = kumiko::Widget::create(desc);
  if (!window_state.widget) {
    std::printf("no display, skipped\n");
    return kSkipped;
  }
  window_state.box =
      window_state.widget->set_contents(std::make_unique<kumiko::View>());
  window_state.held =
      window_state.box->add_child(std::make_unique<kumiko::Button>("Held"));
  window_state.held->set_bounds({10, 10, 90, 28});
  window_state.gone =
      window_state.box->add_child(std::make_unique<kumiko::Button>("Gone"));
  window_state.gone->set_bounds({110, 10, 90, 28});
  auto content = std::make_unique<TallPanel>();
  window_state.scrolled =
      content->add_child(std::make_unique<kumiko::Button>("Scrolled"));
  window_state.scrolled->set_bounds({10, 20, 100, 28});
  window_state.scroll =
      window_state.box->add_child(std::make_unique<kumiko::ScrollView>());
  window_state.scroll->set_bounds({10, 90, 220, 80});
  window_state.scroll->set_contents(std::move(content));
  window_state.tabs =
      window_state.box->add_child(std::make_unique<kumiko::TabStrip>());
  window_state.tabs->set_bounds({10, 200, 340, 30});
  window_state.tabs->set_accessible_name("Document tabs");
  window_state.tabs->set_tabs(
      {{"one", "One"}, {"two", "Two"}, {"three", "Three"}, {"four", "Logs"}},
      3);
  window_state.password_field =
      window_state.box->add_child(std::make_unique<kumiko::TextField>());
  window_state.password_field->set_bounds({10, 240, 200, 28});
  window_state.password_field->set_placeholder("Password placeholder");
  window_state.password_field->set_accessible_name("Password");
  window_state.password_field->set_text("TopSecret42");
  window_state.named_field =
      window_state.box->add_child(std::make_unique<kumiko::TextField>());
  window_state.named_field->set_bounds({10, 274, 200, 28});
  window_state.named_field->set_accessible_name("Account name");
  window_state.named_field->set_text("alice");
  window_state.notes_area =
      window_state.box->add_child(std::make_unique<kumiko::TextArea>());
  window_state.notes_area->set_bounds({10, 308, 260, 44});
  window_state.notes_area->set_placeholder("Notes placeholder");
  window_state.notes_area->set_text("Body");
  window_state.widget->show();

  WindowState second_state;
  kumiko::WindowDesc second_desc;
  second_desc.title = "win32 a11y second";
  second_desc.width = 320;
  second_desc.height = 220;
  second_state.widget = kumiko::Widget::create(second_desc);
  if (!second_state.widget) {
    std::printf("no display, skipped\n");
    return kSkipped;
  }
  second_state.box =
      second_state.widget->set_contents(std::make_unique<kumiko::View>());
  second_state.button =
      second_state.box->add_child(std::make_unique<kumiko::Button>(
          "Second button"));
  second_state.button->set_bounds({10, 10, 140, 28});
  second_state.widget->show();
  window_state.widget->root().set_focus(window_state.tabs);
  // Start with the second window focused so the client sees the first
  // window gain the Windows focus when the checks begin.
  const HWND second_hwnd = reinterpret_cast<HWND>(
      second_state.widget->window()->native_handle());
  SetForegroundWindow(second_hwnd);
  SetFocus(second_hwnd);

  TestState state;
  std::thread client(
      [&] { run_client(&state, &window_state, &second_state); });
  kumiko::run();
  client.join();
  const int failures = state.failures.load();
  const int skipped = state.skipped.load();
  if (failures == 0) {
    if (skipped != 0)
      std::printf("win32 a11y: all checks passed (%d focus parts skipped)\n",
                  skipped);
    else
      std::printf("win32 a11y: all checks passed\n");
  } else {
    std::printf("win32 a11y: %d checks failed (%d focus parts skipped)\n",
                failures, skipped);
  }
  return failures == 0 ? 0 : 1;
}
