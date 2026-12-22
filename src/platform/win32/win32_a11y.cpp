// UIA bridge for the owner-drawn widget tree. The HWND keeps its default
// provider; WM_GETOBJECT returns a fragment root whose children are built
// from the view-tree snapshot at query time. Exposed patterns dispatch
// actions through WindowDelegate::on_a11y_action back into the live tree.

#include "win32_a11y.h"

#include <ole2.h>
#include <uiautomation.h>
#include <uiautomationcoreapi.h>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "kumikokit/window.h"

namespace kumiko {
namespace {

long control_type(a11y::Role role) {
  switch (role) {
    case a11y::Role::Button: return UIA_ButtonControlTypeId;
    case a11y::Role::CheckBox:
    case a11y::Role::Switch: return UIA_CheckBoxControlTypeId;
    case a11y::Role::RadioButton: return UIA_RadioButtonControlTypeId;
    case a11y::Role::TextField: return UIA_EditControlTypeId;
    case a11y::Role::StaticText: return UIA_TextControlTypeId;
    case a11y::Role::List: return UIA_ListControlTypeId;
    case a11y::Role::ListItem: return UIA_ListItemControlTypeId;
    case a11y::Role::ComboBox: return UIA_ComboBoxControlTypeId;
    case a11y::Role::Slider: return UIA_SliderControlTypeId;
    case a11y::Role::ProgressBar: return UIA_ProgressBarControlTypeId;
    case a11y::Role::TabGroup: return UIA_TabControlTypeId;
    case a11y::Role::Tab: return UIA_TabItemControlTypeId;
    case a11y::Role::Dialog: return UIA_WindowControlTypeId;
    case a11y::Role::Image: return UIA_ImageControlTypeId;
    case a11y::Role::Tree: return UIA_TreeControlTypeId;
    case a11y::Role::TreeItem: return UIA_TreeItemControlTypeId;
    case a11y::Role::Group: return UIA_GroupControlTypeId;
  }
  return UIA_GroupControlTypeId;
}

BSTR to_bstr(const std::string& utf8) {
  if (utf8.empty()) return nullptr;
  int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(),
                                 nullptr, 0);
  if (wlen <= 0) return nullptr;
  std::wstring w(wlen, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), w.data(),
                      wlen);
  return SysAllocStringLen(w.data(), wlen);
}

std::string from_wide(LPCWSTR text) {
  if (!text || !*text) return {};
  int len = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr,
                                nullptr);
  if (len <= 1) return {};
  std::string out(static_cast<size_t>(len), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), len, nullptr, nullptr);
  out.pop_back();
  return out;
}

RECT node_screen_rect(HWND hwnd, const a11y::Node& node) {
  const double scale = GetDpiForWindow(hwnd) / 96.0;
  POINT tl{static_cast<LONG>(node.bounds.x * scale),
           static_cast<LONG>(node.bounds.y * scale)};
  POINT br{static_cast<LONG>((node.bounds.x + node.bounds.w) * scale),
           static_cast<LONG>((node.bounds.y + node.bounds.h) * scale)};
  ClientToScreen(hwnd, &tl);
  ClientToScreen(hwnd, &br);
  return RECT{tl.x, tl.y, br.x, br.y};
}

class NodeProvider;
class RootProvider;

// Providers still referenced by clients. UI thread only, like every
// provider call (see kProviderOptions).
std::vector<RootProvider*>& live_roots() {
  static std::vector<RootProvider*> roots;
  return roots;
}

// UIA calls in on RPC threads by default. COM threading routes the calls to
// the apartment that created the provider, the UI thread that owns the view
// tree.
constexpr auto kProviderOptions = static_cast<ProviderOptions>(
    ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);

// Puts the UI thread in a single-threaded apartment, which kProviderOptions
// relies on for as long as clients hold providers; it is never left. Fails
// when the app already made the thread multithreaded: COM would then call
// providers on its own threads, racing the UI, so none may be handed out.
bool enter_ui_apartment() {
  static const bool entered = [] {
    if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
      return true;
    OutputDebugStringW(
        L"kumikokit: accessibility is off because the UI thread is in COM's "
        L"multithreaded apartment; initialize it with "
        L"COINIT_APARTMENTTHREADED.\n");
    return false;
  }();
  return entered;
}

// Fragment root for the client area. The widget subtree is built once,
// on first navigation, from the delegate's a11y snapshot. The root and its
// nodes share one reference count, so any reference keeps the whole
// fragment alive.
// The SDK's MIDL declarations flatten IRawElementProviderFragment(Root)
// to IUnknown, so IRawElementProviderSimple is inherited explicitly.
class RootProvider final : public IRawElementProviderSimple,
                           public IRawElementProviderFragment,
                           public IRawElementProviderFragmentRoot {
 public:
  RootProvider(HWND hwnd, WindowDelegate& delegate)
      : hwnd_(hwnd), delegate_(&delegate) {
    live_roots().push_back(this);
  }

  // The window is gone; answer from the snapshot and refuse actions.
  void disconnect() { delegate_ = nullptr; }

  // IUnknown
  ULONG STDMETHODCALLTYPE AddRef() override {
    return InterlockedIncrement(&refs_);
  }
  ULONG STDMETHODCALLTYPE Release() override {
    ULONG r = InterlockedDecrement(&refs_);
    if (!r) delete this;
    return r;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid,
                                           void** out) override {
    if (iid == __uuidof(IUnknown) ||
        iid == __uuidof(IRawElementProviderSimple)) {
      *out = static_cast<IRawElementProviderSimple*>(this);
    } else if (iid == __uuidof(IRawElementProviderFragment)) {
      *out = static_cast<IRawElementProviderFragment*>(this);
    } else if (iid == __uuidof(IRawElementProviderFragmentRoot)) {
      *out = static_cast<IRawElementProviderFragmentRoot*>(this);
    } else {
      *out = nullptr;
      return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
  }

  // IRawElementProviderSimple
  HRESULT STDMETHODCALLTYPE
  get_ProviderOptions(ProviderOptions* out) override {
    *out = kProviderOptions;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID,
                                               IUnknown** out) override {
    *out = nullptr;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID id,
                                             VARIANT* out) override {
    VariantInit(out);
    switch (id) {
      case UIA_ControlTypePropertyId:
        out->vt = VT_I4;
        out->lVal = UIA_PaneControlTypeId;
        return S_OK;
      case UIA_IsContentElementPropertyId:
      case UIA_IsControlElementPropertyId:
        out->vt = VT_BOOL;
        out->boolVal = VARIANT_TRUE;
        return S_OK;
      default:
        return S_OK;
    }
  }
  HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(
      IRawElementProviderSimple** out) override {
    return UiaHostProviderFromHwnd(hwnd_, out);
  }

  // IRawElementProviderFragment
  HRESULT STDMETHODCALLTYPE Navigate(
      NavigateDirection dir, IRawElementProviderFragment** out) override;
  HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** out) override {
    *out = nullptr;  // partial provider; UIA uses the host HWND id
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE
  get_BoundingRectangle(UiaRect* out) override {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    POINT tl{rc.left, rc.top};
    ClientToScreen(hwnd_, &tl);
    out->left = tl.x;
    out->top = tl.y;
    out->width = rc.right - rc.left;
    out->height = rc.bottom - rc.top;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE
  GetEmbeddedFragmentRoots(SAFEARRAY** out) override {
    *out = nullptr;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetFocus() override { return S_OK; }
  HRESULT STDMETHODCALLTYPE get_FragmentRoot(
      IRawElementProviderFragmentRoot** out) override {
    return QueryInterface(__uuidof(IRawElementProviderFragmentRoot),
                          reinterpret_cast<void**>(out));
  }

  // IRawElementProviderFragmentRoot
  HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(
      double x, double y, IRawElementProviderFragment** out) override;
  HRESULT STDMETHODCALLTYPE
  GetFocus(IRawElementProviderFragment** out) override;

  HWND hwnd() const { return hwnd_; }
  bool perform(uint64_t id, a11y::Action action, std::string_view value = {},
               double number = 0.0) {
    return delegate_ && delegate_->on_a11y_action(id, action, value, number);
  }
  const std::vector<std::unique_ptr<NodeProvider>>& children();
  NodeProvider* focused_child();

 private:
  ~RootProvider() { std::erase(live_roots(), this); }

  HWND hwnd_;
  WindowDelegate* delegate_;  // null once the window is destroyed
  LONG refs_ = 1;
  bool built_ = false;
  std::vector<std::unique_ptr<NodeProvider>> kids_;
};

// One exposed widget node. Children (if any) are other exposed widgets.
// Patterns are exposed only when the node advertises them.
class NodeProvider final : public IRawElementProviderSimple,
                           public IRawElementProviderFragment,
                           public IInvokeProvider,
                           public IToggleProvider,
                           public ISelectionItemProvider,
                           public IRangeValueProvider,
                           public IValueProvider,
                           public IExpandCollapseProvider {
 public:
  NodeProvider(RootProvider* root, a11y::Node node, NodeProvider* parent,
               size_t index, int& next_id)
      : root_(root),
        node_(std::move(node)),
        parent_(parent),
        index_(index),
        id_(next_id++) {
    kids_.reserve(node_.children.size());
    for (size_t i = 0; i < node_.children.size(); ++i) {
      kids_.push_back(std::make_unique<NodeProvider>(
          root, std::move(node_.children[i]), this, i, next_id));
    }
    node_.children.clear();
  }

  // IUnknown: the root owns this node, so references count on the root.
  ULONG STDMETHODCALLTYPE AddRef() override { return root_->AddRef(); }
  ULONG STDMETHODCALLTYPE Release() override { return root_->Release(); }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid,
                                           void** out) override {
    if (iid == __uuidof(IUnknown) ||
        iid == __uuidof(IRawElementProviderSimple)) {
      *out = static_cast<IRawElementProviderSimple*>(this);
    } else if (iid == __uuidof(IRawElementProviderFragment)) {
      *out = static_cast<IRawElementProviderFragment*>(this);
    } else if (iid == __uuidof(IInvokeProvider) &&
               has_action(node_.actions, a11y::Action::Press)) {
      *out = static_cast<IInvokeProvider*>(this);
    } else if (iid == __uuidof(IToggleProvider) && node_.checkable &&
               has_action(node_.actions, a11y::Action::Toggle)) {
      *out = static_cast<IToggleProvider*>(this);
    } else if (iid == __uuidof(ISelectionItemProvider) &&
               has_action(node_.actions, a11y::Action::Select)) {
      *out = static_cast<ISelectionItemProvider*>(this);
    } else if (iid == __uuidof(IRangeValueProvider) && node_.has_range) {
      *out = static_cast<IRangeValueProvider*>(this);
    } else if (iid == __uuidof(IValueProvider) &&
               node_.role == a11y::Role::TextField) {
      *out = static_cast<IValueProvider*>(this);
    } else if (iid == __uuidof(IExpandCollapseProvider) &&
               node_.expandable) {
      *out = static_cast<IExpandCollapseProvider*>(this);
    } else {
      *out = nullptr;
      return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
  }

  // IRawElementProviderSimple
  HRESULT STDMETHODCALLTYPE
  get_ProviderOptions(ProviderOptions* out) override {
    *out = kProviderOptions;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID id,
                                               IUnknown** out) override {
    *out = nullptr;
    if (id == UIA_InvokePatternId &&
        has_action(node_.actions, a11y::Action::Press)) {
      return QueryInterface(__uuidof(IInvokeProvider),
                            reinterpret_cast<void**>(out));
    }
    if (id == UIA_TogglePatternId && node_.checkable &&
        has_action(node_.actions, a11y::Action::Toggle)) {
      return QueryInterface(__uuidof(IToggleProvider),
                            reinterpret_cast<void**>(out));
    }
    if (id == UIA_SelectionItemPatternId &&
        has_action(node_.actions, a11y::Action::Select)) {
      return QueryInterface(__uuidof(ISelectionItemProvider),
                            reinterpret_cast<void**>(out));
    }
    if (id == UIA_RangeValuePatternId && node_.has_range) {
      return QueryInterface(__uuidof(IRangeValueProvider),
                            reinterpret_cast<void**>(out));
    }
    if (id == UIA_ValuePatternId && node_.role == a11y::Role::TextField) {
      return QueryInterface(__uuidof(IValueProvider),
                            reinterpret_cast<void**>(out));
    }
    if (id == UIA_ExpandCollapsePatternId && node_.expandable) {
      return QueryInterface(__uuidof(IExpandCollapseProvider),
                            reinterpret_cast<void**>(out));
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID id,
                                             VARIANT* out) override {
    VariantInit(out);
    switch (id) {
      case UIA_ControlTypePropertyId:
        out->vt = VT_I4;
        out->lVal = control_type(node_.role);
        return S_OK;
      case UIA_NamePropertyId:
        out->vt = VT_BSTR;
        out->bstrVal = to_bstr(node_.name);
        return S_OK;
      case UIA_HelpTextPropertyId:
        if (!node_.description.empty()) {
          out->vt = VT_BSTR;
          out->bstrVal = to_bstr(node_.description);
        }
        return S_OK;
      case UIA_IsEnabledPropertyId:
        out->vt = VT_BOOL;
        out->boolVal = node_.enabled ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
      case UIA_HasKeyboardFocusPropertyId:
        out->vt = VT_BOOL;
        out->boolVal = node_.focused ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
      case UIA_IsKeyboardFocusablePropertyId:
        out->vt = VT_BOOL;
        out->boolVal = node_.enabled &&
                               has_action(node_.actions, a11y::Action::Focus)
                           ? VARIANT_TRUE
                           : VARIANT_FALSE;
        return S_OK;
      case UIA_IsOffscreenPropertyId:
        out->vt = VT_BOOL;
        out->boolVal = VARIANT_FALSE;
        return S_OK;
      case UIA_IsContentElementPropertyId:
      case UIA_IsControlElementPropertyId:
        out->vt = VT_BOOL;
        out->boolVal = VARIANT_TRUE;
        return S_OK;
      case UIA_ValueValuePropertyId:
        if (node_.role == a11y::Role::TextField) {
          out->vt = VT_BSTR;
          out->bstrVal = to_bstr(node_.value);
        }
        return S_OK;
      case UIA_ToggleToggleStatePropertyId:
        if (node_.checkable) {
          out->vt = VT_I4;
          out->lVal = node_.mixed ? ToggleState_Indeterminate
                     : node_.checked ? ToggleState_On
                                     : ToggleState_Off;
        }
        return S_OK;
      case UIA_SelectionItemIsSelectedPropertyId:
        if (node_.checkable || node_.role == a11y::Role::ListItem ||
            node_.role == a11y::Role::Tab) {
          out->vt = VT_BOOL;
          out->boolVal = (node_.selected || node_.checked) ? VARIANT_TRUE
                                                           : VARIANT_FALSE;
        }
        return S_OK;
      case UIA_RangeValueValuePropertyId:
        if (node_.has_range) {
          out->vt = VT_R8;
          out->dblVal = node_.range_value;
        }
        return S_OK;
      case UIA_RangeValueMinimumPropertyId:
        if (node_.has_range) {
          out->vt = VT_R8;
          out->dblVal = node_.min_value;
        }
        return S_OK;
      case UIA_RangeValueMaximumPropertyId:
        if (node_.has_range) {
          out->vt = VT_R8;
          out->dblVal = node_.max_value;
        }
        return S_OK;
      case UIA_RangeValueSmallChangePropertyId:
        if (node_.has_range) {
          out->vt = VT_R8;
          out->dblVal = node_.step;
        }
        return S_OK;
      case UIA_RangeValueLargeChangePropertyId:
        if (node_.has_range) {
          out->vt = VT_R8;
          out->dblVal = node_.step > 0.0 ? node_.step * 10.0
                                        : (node_.max_value - node_.min_value) /
                                              10.0;
        }
        return S_OK;
      case UIA_RangeValueIsReadOnlyPropertyId:
        if (node_.has_range) {
          out->vt = VT_BOOL;
          out->boolVal = node_.read_only ? VARIANT_TRUE : VARIANT_FALSE;
        }
        return S_OK;
      case UIA_ExpandCollapseExpandCollapseStatePropertyId:
        if (node_.expandable) {
          out->vt = VT_I4;
          out->lVal = node_.expanded ? ExpandCollapseState_Expanded
                                     : ExpandCollapseState_Collapsed;
        }
        return S_OK;
      default:
        return S_OK;
    }
  }
  HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(
      IRawElementProviderSimple** out) override {
    *out = nullptr;
    return S_OK;
  }

  // IRawElementProviderFragment
  HRESULT STDMETHODCALLTYPE Navigate(
      NavigateDirection dir, IRawElementProviderFragment** out) override {
    *out = nullptr;
    IRawElementProviderFragment* target = nullptr;
    switch (dir) {
      case NavigateDirection_Parent:
        target = parent_ ? static_cast<IRawElementProviderFragment*>(parent_)
                         : static_cast<IRawElementProviderFragment*>(root_);
        break;
      case NavigateDirection_FirstChild:
        if (!kids_.empty()) target = kids_.front().get();
        break;
      case NavigateDirection_LastChild:
        if (!kids_.empty()) target = kids_.back().get();
        break;
      case NavigateDirection_NextSibling:
      case NavigateDirection_PreviousSibling: {
        const auto& siblings =
            parent_ ? parent_->kids_ : root_->children();
        size_t next = index_ + (dir == NavigateDirection_NextSibling ? 1 : 0);
        size_t prev = index_ > 0 ? index_ - 1 : SIZE_MAX;
        size_t idx = dir == NavigateDirection_NextSibling ? next : prev;
        if (idx < siblings.size()) target = siblings[idx].get();
        break;
      }
    }
    if (!target) return S_OK;
    *out = target;
    target->AddRef();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** out) override {
    *out = SafeArrayCreateVector(VT_I4, 0, 2);
    if (!*out) return E_OUTOFMEMORY;
    LONG i0 = 0, i1 = 1;
    int tag = UiaAppendRuntimeId;
    SafeArrayPutElement(*out, &i0, &tag);
    SafeArrayPutElement(*out, &i1, &id_);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE
  get_BoundingRectangle(UiaRect* out) override {
    const RECT rc = node_screen_rect(root_->hwnd(), node_);
    out->left = rc.left;
    out->top = rc.top;
    out->width = rc.right - rc.left;
    out->height = rc.bottom - rc.top;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE
  GetEmbeddedFragmentRoots(SAFEARRAY** out) override {
    *out = nullptr;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetFocus() override {
    return perform(node_.id, a11y::Action::Focus) ? S_OK : E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE get_FragmentRoot(
      IRawElementProviderFragmentRoot** out) override {
    return root_->QueryInterface(
        __uuidof(IRawElementProviderFragmentRoot),
        reinterpret_cast<void**>(out));
  }

  // IInvokeProvider
  HRESULT STDMETHODCALLTYPE Invoke() override {
    return perform(node_.id, a11y::Action::Press) ? S_OK : E_FAIL;
  }

  // IToggleProvider
  HRESULT STDMETHODCALLTYPE Toggle() override {
    return perform(node_.id, a11y::Action::Toggle) ? S_OK : E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE get_ToggleState(ToggleState* out) override {
    *out = node_.mixed ? ToggleState_Indeterminate
           : node_.checked ? ToggleState_On
                           : ToggleState_Off;
    return S_OK;
  }

  // ISelectionItemProvider
  HRESULT STDMETHODCALLTYPE Select() override {
    return perform(node_.id, a11y::Action::Select) ? S_OK : E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE AddToSelection() override { return Select(); }
  HRESULT STDMETHODCALLTYPE RemoveFromSelection() override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE get_IsSelected(BOOL* out) override {
    *out = (node_.selected || node_.checked) ? TRUE : FALSE;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE
  get_SelectionContainer(IRawElementProviderSimple** out) override {
    *out = nullptr;
    return S_OK;
  }

  // IRangeValueProvider
  HRESULT STDMETHODCALLTYPE SetValue(double value) override {
    if (node_.read_only) return E_FAIL;
    return perform(node_.id, a11y::Action::SetValue, {}, value) ? S_OK
                                                                : E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE get_Value(double* out) override {
    *out = node_.range_value;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_Minimum(double* out) override {
    *out = node_.min_value;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_Maximum(double* out) override {
    *out = node_.max_value;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_SmallChange(double* out) override {
    *out = node_.step;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_LargeChange(double* out) override {
    *out = node_.step > 0.0 ? node_.step * 10.0
                           : (node_.max_value - node_.min_value) / 10.0;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_IsReadOnly(BOOL* out) override {
    if (node_.role == a11y::Role::TextField) {
      *out = (node_.read_only || !node_.editable) ? TRUE : FALSE;
    } else {
      *out = node_.read_only ? TRUE : FALSE;
    }
    return S_OK;
  }

  // IValueProvider (TextField only)
  HRESULT STDMETHODCALLTYPE SetValue(LPCWSTR value) override {
    if (node_.read_only || !node_.editable) return E_FAIL;
    return perform(node_.id, a11y::Action::SetValue, from_wide(value)) ? S_OK
                                                                       : E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE get_Value(BSTR* out) override {
    *out = to_bstr(node_.value);
    return S_OK;
  }

  // IExpandCollapseProvider
  HRESULT STDMETHODCALLTYPE Expand() override {
    return perform(node_.id, a11y::Action::Expand) ? S_OK : E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE Collapse() override {
    return perform(node_.id, a11y::Action::Collapse) ? S_OK : E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE get_ExpandCollapseState(
      ExpandCollapseState* out) override {
    *out = node_.expanded ? ExpandCollapseState_Expanded
                          : ExpandCollapseState_Collapsed;
    return S_OK;
  }

  bool perform(uint64_t id, a11y::Action action, std::string_view value = {},
               double number = 0.0) {
    if (!node_.enabled) return false;
    return root_->perform(id, action, value, number);
  }

  NodeProvider* find_focused() {
    if (node_.focused) return this;
    for (const auto& kid : kids_) {
      if (NodeProvider* hit = kid->find_focused()) return hit;
    }
    return nullptr;
  }

  NodeProvider* hit_test(POINT pt) {
    const RECT rc = node_screen_rect(root_->hwnd(), node_);
    if (!PtInRect(&rc, pt)) return nullptr;
    for (auto it = kids_.rbegin(); it != kids_.rend(); ++it) {
      if (NodeProvider* hit = (*it)->hit_test(pt)) return hit;
    }
    return this;
  }

  const a11y::Node& node() const { return node_; }

 private:
  friend struct std::default_delete<NodeProvider>;
  ~NodeProvider() = default;

  RootProvider* root_;     // owns this via kids_
  NodeProvider* parent_;   // nullptr for top-level nodes
  size_t index_;           // within parent's child list
  int id_;                 // fragment-unique runtime id
  a11y::Node node_;
  std::vector<std::unique_ptr<NodeProvider>> kids_;

  friend class RootProvider;
};

const std::vector<std::unique_ptr<NodeProvider>>& RootProvider::children() {
  if (!built_ && delegate_) {
    built_ = true;
    a11y::Node tree = delegate_->on_a11y_snapshot();
    kids_.reserve(tree.children.size());
    int next_id = 1;
    for (size_t i = 0; i < tree.children.size(); ++i) {
      kids_.push_back(std::make_unique<NodeProvider>(
          this, std::move(tree.children[i]), nullptr, i, next_id));
    }
  }
  return kids_;
}

NodeProvider* RootProvider::focused_child() {
  for (const auto& kid : children()) {
    if (NodeProvider* hit = kid->find_focused()) return hit;
  }
  return nullptr;
}

HRESULT RootProvider::Navigate(NavigateDirection dir,
                               IRawElementProviderFragment** out) {
  *out = nullptr;
  const auto& kids = children();
  if (dir == NavigateDirection_FirstChild && !kids.empty()) {
    *out = kids.front().get();
  } else if (dir == NavigateDirection_LastChild && !kids.empty()) {
    *out = kids.back().get();
  }
  if (!*out) return S_OK;
  (*out)->AddRef();
  return S_OK;
}

HRESULT RootProvider::ElementProviderFromPoint(
    double x, double y, IRawElementProviderFragment** out) {
  *out = nullptr;
  const POINT pt{static_cast<LONG>(x), static_cast<LONG>(y)};
  for (auto it = children().rbegin(); it != children().rend(); ++it) {
    if (NodeProvider* hit = (*it)->hit_test(pt)) {
      *out = hit;
      hit->AddRef();
      return S_OK;
    }
  }
  return QueryInterface(__uuidof(IRawElementProviderFragment),
                        reinterpret_cast<void**>(out));
}

HRESULT RootProvider::GetFocus(IRawElementProviderFragment** out) {
  NodeProvider* focused = focused_child();
  if (!focused) {
    *out = nullptr;
    return S_OK;
  }
  *out = focused;
  focused->AddRef();
  return S_OK;
}

}  // namespace

LRESULT a11y_wm_getobject(HWND hwnd, WindowDelegate& delegate, WPARAM wp,
                          LPARAM lp) {
  if (static_cast<DWORD>(lp) != UiaRootObjectId) return 0;
  if (!enter_ui_apartment()) return 0;
  auto* root = new RootProvider(hwnd, delegate);
  LRESULT result = UiaReturnRawElementProvider(
      hwnd, wp, lp, static_cast<IRawElementProviderSimple*>(root));
  root->Release();
  return result;
}

void a11y_window_destroyed(HWND hwnd) {
  for (RootProvider* root : live_roots())
    if (root->hwnd() == hwnd) root->disconnect();
  // Lets UIA drop what it cached for the window.
  UiaReturnRawElementProvider(hwnd, 0, 0, nullptr);
}

}  // namespace kumiko
