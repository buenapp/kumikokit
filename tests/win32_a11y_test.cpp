// Holds UIA elements across renames and structure changes and checks the
// window keeps one provider root that updates them in place.
#include <windows.h>

#include <ole2.h>
#include <uiautomation.h>
#include <uiautomationcoreapi.h>

#include <atomic>
#include <cstdio>
#include <cwchar>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "kumikokit/app.h"
#include "kumikokit/ui/button.h"
#include "kumikokit/ui/dialog.h"
#include "kumikokit/ui/label.h"
#include "kumikokit/ui/scrollview.h"
#include "kumikokit/ui/view.h"
#include "kumikokit/ui/widget.h"

namespace {

constexpr int kSkipped = 77;

class TallPanel final : public kumiko::View {
 public:
  float preferred_height_for_width(float) const override { return 300.0f; }
};

struct TestState {
  std::atomic<int> failures{0};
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

class FocusHandler final : public IUIAutomationFocusChangedEventHandler {
 public:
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
    BSTR name = nullptr;
    if (sender) sender->get_CurrentName(&name);
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (name) names_.push_back(name);
    }
    SysFreeString(name);
    return S_OK;
  }
  void clear() {
    std::lock_guard<std::mutex> lock(mu_);
    names_.clear();
  }
  bool wait_for(const wchar_t* expected, int timeout_ms) {
    const ULONGLONG end = GetTickCount64() + timeout_ms;
    while (GetTickCount64() < end) {
      {
        std::lock_guard<std::mutex> lock(mu_);
        for (const std::wstring& name : names_) {
          if (name == expected) return true;
        }
      }
      Sleep(25);
    }
    return false;
  }

 private:
  std::mutex mu_;
  std::vector<std::wstring> names_;
};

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
  std::atomic<int> second_events{0};
  StructureHandler handler(state->structure_events);
  StructureHandler second_handler(second_events);
  FocusHandler focus_handler;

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

  // Focus moving to a widget that has just appeared is announced.
  if (uia && window && focus_handler_added && window_state->box) {
    focus_handler.clear();
    kumiko::post_to_ui([window_state] {
      auto* added = window_state->box->add_child(
          std::make_unique<kumiko::Button>("New"));
      added->set_bounds({10, 160, 100, 28});
      window_state->widget->root().set_focus(added);
    });
    if (!focus_handler.wait_for(L"New", 3000))
      fail("focus on a new button was not announced");
  }

  // Opening a confirm dialog moves focus to a new control inside it.
  if (uia && window && focus_handler_added && window_state->widget) {
    focus_handler.clear();
    kumiko::post_to_ui([window_state] {
      kumiko::ConfirmOptions options;
      options.ok_label = "Dialog OK";
      kumiko::show_confirm(window_state->widget->root(), "Confirm", "Body",
                           options);
    });
    if (!focus_handler.wait_for(L"Dialog OK", 3000))
      fail("focus in a newly opened confirm dialog was not announced");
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
  desc.height = 260;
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
  second_state.widget->show();

  TestState state;
  std::thread client(
      [&] { run_client(&state, &window_state, &second_state); });
  kumiko::run();
  client.join();
  if (state.failures.load() == 0) std::printf("win32 a11y: all checks passed\n");
  return state.failures.load() == 0 ? 0 : 1;
}
