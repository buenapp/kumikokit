// UIA bridge for the owner-drawn widget tree. The HWND keeps its default
// provider; WM_GETOBJECT returns a fragment root whose children are built
// from the view-tree snapshot at query time. Exposed patterns dispatch
// actions through WindowDelegate::on_a11y_action back into the live tree.

#include "win32_a11y.h"

#include <ole2.h>
#include <uiautomation.h>
#include <uiautomationcoreapi.h>

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "kumikokit/app.h"
#include "kumikokit/window.h"

#ifndef UIA_IsDialogPropertyId
#define UIA_IsDialogPropertyId 30174
#endif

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
    case a11y::Role::MenuBar: return UIA_MenuBarControlTypeId;
    case a11y::Role::Menu: return UIA_MenuControlTypeId;
    case a11y::Role::MenuItem: return UIA_MenuItemControlTypeId;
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

const a11y::Node* find_focused_node(const a11y::Node& node) {
  if (node.focused) return &node;
  for (const a11y::Node& child : node.children) {
    if (const a11y::Node* hit = find_focused_node(child)) return hit;
  }
  return nullptr;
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

// Fragment root for the client area. One root serves each window for its
// lifetime; the subtree is reconciled from the delegate's snapshot so
// clients holding elements keep seeing updates. The root and its nodes
// have independent COM lifetimes; removed nodes stay alive while held and
// report UIA_E_ELEMENTNOTAVAILABLE.
// The SDK's MIDL declarations flatten IRawElementProviderFragment(Root)
// to IUnknown, so IRawElementProviderSimple is inherited explicitly.
class RootProvider final : public IRawElementProviderSimple,
                           public IRawElementProviderFragment,
                           public IRawElementProviderFragmentRoot {
 public:
  RootProvider(HWND hwnd, WindowDelegate& delegate)
      : hwnd_(hwnd), delegate_(&delegate) {
    // Embedded child windows are always considered focused; top-level
    // windows follow WM_SETFOCUS and WM_KILLFOCUS.
    track_window_focus_ =
        (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD) == 0;
    window_focused_ = !track_window_focus_ || ::GetFocus() == hwnd;
    live_roots().push_back(this);
  }

  // The window is gone; refuse actions and mark all nodes unavailable.
  void disconnect() {
    available_ = false;
    delegate_ = nullptr;
    window_focus_pending_ = false;
    window_focused_ = false;
    release_tree();
  }

  // Drops the registry's reference once; true the first time.
  bool take_registry_ref() {
    if (!registry_owned_) return false;
    registry_owned_ = false;
    return true;
  }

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
    if (!available_) return UIA_E_ELEMENTNOTAVAILABLE;
    *out = kProviderOptions;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID,
                                               IUnknown** out) override {
    *out = nullptr;
    if (!available_) return UIA_E_ELEMENTNOTAVAILABLE;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID id,
                                             VARIANT* out) override {
    VariantInit(out);
    if (!available_) return UIA_E_ELEMENTNOTAVAILABLE;
    switch (id) {
      case UIA_ControlTypePropertyId:
        out->vt = VT_I4;
        out->lVal = UIA_PaneControlTypeId;
        return S_OK;
      case UIA_NamePropertyId: {
        const int len = GetWindowTextLengthW(hwnd_);
        std::wstring title;
        if (len > 0) {
          title.resize(static_cast<size_t>(len) + 1);
          const int got = GetWindowTextW(hwnd_, title.data(), len + 1);
          if (got > 0) title.resize(static_cast<size_t>(got));
          else title.clear();
        }
        out->vt = VT_BSTR;
        out->bstrVal = title.empty()
                           ? SysAllocString(L"")
                           : SysAllocStringLen(
                                 title.data(),
                                 static_cast<UINT>(title.size()));
        return S_OK;
      }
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
    if (!available_) {
      *out = nullptr;
      return UIA_E_ELEMENTNOTAVAILABLE;
    }
    return UiaHostProviderFromHwnd(hwnd_, out);
  }

  // IRawElementProviderFragment
  HRESULT STDMETHODCALLTYPE Navigate(
      NavigateDirection dir, IRawElementProviderFragment** out) override;
  HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** out) override {
    *out = nullptr;  // partial provider; UIA uses the host HWND id
    if (!available_) return UIA_E_ELEMENTNOTAVAILABLE;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE
  get_BoundingRectangle(UiaRect* out) override {
    if (!available_) return UIA_E_ELEMENTNOTAVAILABLE;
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
    if (!available_) return UIA_E_ELEMENTNOTAVAILABLE;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetFocus() override {
    return available_ ? S_OK : UIA_E_ELEMENTNOTAVAILABLE;
  }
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
    return available_ && delegate_ &&
           delegate_->on_a11y_action(id, action, value, number);
  }
  using NodeSnapshotMap = std::unordered_map<uint64_t, a11y::Node>;
  void mark_stale() {
    if (available_) stale_ = true;
  }
  void refresh_if_stale();
  const std::vector<NodeProvider*>& children();
  NodeProvider* focused_child();
  NodeProvider* find_node(uint64_t id);
  a11y::Node snapshot_tree();
  NodeSnapshotMap capture_old_nodes(
      const std::vector<a11y::ChangeEvent>& events);
  bool structure_differs(const a11y::Node& fresh) const;
  void reconcile_tree(const a11y::Node& tree);
  void dispatch_batch(const a11y::Node& fresh,
                      const std::vector<a11y::ChangeEvent>& events,
                      const NodeSnapshotMap& old_nodes);
  void record_current_focus();
  void record_focus_from_tree(const a11y::Node& tree);
  void mark_focus_unknown();
  bool focus_known() const { return reported_focus_known_; }
  bool active() const { return available_ && delegate_ != nullptr; }
  bool window_has_focus() const {
    return active() && (!track_window_focus_ || window_focused_);
  }
  void set_window_focused(bool focused) {
    if (track_window_focus_) window_focused_ = focused;
  }
  void request_window_focus(uint64_t request_id) {
    if (!track_window_focus_ || !active()) return;
    window_focused_ = true;
    window_focus_pending_ = true;
    window_focus_request_id_ = request_id;
  }
  void cancel_window_focus() {
    window_focus_pending_ = false;
    window_focus_request_id_ = 0;
  }
  void flush_window_focus(uint64_t request_id);
  void announce_window_focus();

 private:
  ~RootProvider();
  void release_tree();
  void reconcile_from(const a11y::Node& tree);
  void sync_children(std::vector<NodeProvider*>& current,
                     const std::vector<a11y::Node>& fresh,
                     NodeProvider* owner);

  HWND hwnd_;
  WindowDelegate* delegate_;  // null once the window is destroyed
  LONG refs_ = 1;             // registry owns one until window destroy
  bool available_ = true;
  bool registry_owned_ = true;
  bool built_ = false;
  bool stale_ = false;
  bool reported_focus_known_ = false;
  uint64_t reported_focus_id_ = 0;
  size_t reported_focus_index_ = 0;
  bool track_window_focus_ = true;
  bool window_focused_ = false;
  bool window_focus_pending_ = false;
  uint64_t window_focus_request_id_ = 0;
  std::vector<NodeProvider*> kids_;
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
  NodeProvider(RootProvider* root, const a11y::Node& node, NodeProvider* parent,
               size_t index)
      : root_(root),
        node_(node),
        parent_(parent),
        index_(index) {
    node_.children.clear();
    root_->AddRef();
  }

  // IUnknown: each node has its own lifetime; held nodes outlive removal.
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
    if (root_) root_->refresh_if_stale();
    if (iid == __uuidof(IUnknown) ||
        iid == __uuidof(IRawElementProviderSimple)) {
      *out = static_cast<IRawElementProviderSimple*>(this);
    } else if (iid == __uuidof(IRawElementProviderFragment)) {
      *out = static_cast<IRawElementProviderFragment*>(this);
    } else if (iid == __uuidof(IInvokeProvider) &&
               has_action(node_.actions, a11y::Action::Press)) {
      *out = static_cast<IInvokeProvider*>(this);
    } else if (iid == __uuidof(IToggleProvider) && node_.checkable &&
               (has_action(node_.actions, a11y::Action::Toggle) ||
                (node_.role == a11y::Role::MenuItem &&
                 has_action(node_.actions, a11y::Action::Press)))) {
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
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    *out = kProviderOptions;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID id,
                                               IUnknown** out) override {
    *out = nullptr;
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    if (id == UIA_InvokePatternId &&
        has_action(node_.actions, a11y::Action::Press)) {
      return QueryInterface(__uuidof(IInvokeProvider),
                            reinterpret_cast<void**>(out));
    }
    if (id == UIA_TogglePatternId && node_.checkable &&
        (has_action(node_.actions, a11y::Action::Toggle) ||
         (node_.role == a11y::Role::MenuItem &&
          has_action(node_.actions, a11y::Action::Press)))) {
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
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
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
      case UIA_IsPasswordPropertyId:
        if (node_.role == a11y::Role::TextField) {
          out->vt = VT_BOOL;
          out->boolVal = node_.password ? VARIANT_TRUE : VARIANT_FALSE;
        }
        return S_OK;
      case UIA_IsDialogPropertyId:
        out->vt = VT_BOOL;
        out->boolVal =
            node_.role == a11y::Role::Dialog ? VARIANT_TRUE : VARIANT_FALSE;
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
      case UIA_PositionInSetPropertyId:
        if (node_.item_count > 0 &&
            (node_.role == a11y::Role::ListItem ||
             node_.role == a11y::Role::TreeItem ||
             node_.role == a11y::Role::Tab)) {
          out->vt = VT_I4;
          out->lVal = static_cast<LONG>(node_.index_in_set + 1);
        }
        return S_OK;
      case UIA_SizeOfSetPropertyId:
        if (node_.item_count > 0 &&
            (node_.role == a11y::Role::ListItem ||
             node_.role == a11y::Role::TreeItem ||
             node_.role == a11y::Role::Tab)) {
          out->vt = VT_I4;
          out->lVal = static_cast<LONG>(node_.item_count);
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
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    return S_OK;
  }

  // IRawElementProviderFragment
  HRESULT STDMETHODCALLTYPE Navigate(
      NavigateDirection dir, IRawElementProviderFragment** out) override {
    *out = nullptr;
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    IRawElementProviderFragment* target = nullptr;
    switch (dir) {
      case NavigateDirection_Parent:
        target = parent_ ? static_cast<IRawElementProviderFragment*>(parent_)
                         : static_cast<IRawElementProviderFragment*>(root_);
        break;
      case NavigateDirection_FirstChild:
        if (!kids_.empty()) target = kids_.front();
        break;
      case NavigateDirection_LastChild:
        if (!kids_.empty()) target = kids_.back();
        break;
      case NavigateDirection_NextSibling:
      case NavigateDirection_PreviousSibling: {
        const auto& siblings =
            parent_ ? parent_->kids_ : root_->children();
        size_t next = index_ + (dir == NavigateDirection_NextSibling ? 1 : 0);
        size_t prev = index_ > 0 ? index_ - 1 : SIZE_MAX;
        size_t idx = dir == NavigateDirection_NextSibling ? next : prev;
        if (idx < siblings.size()) target = siblings[idx];
        break;
      }
    }
    if (!target) return S_OK;
    *out = target;
    target->AddRef();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** out) override {
    *out = nullptr;
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    *out = SafeArrayCreateVector(VT_I4, 0, 4);
    if (!*out) return E_OUTOFMEMORY;
    LONG i0 = 0, i1 = 1, i2 = 2, i3 = 3;
    LONG tag = UiaAppendRuntimeId;
    LONG lo = static_cast<LONG>(static_cast<uint32_t>(node_.id & 0xffffffffu));
    LONG hi =
        static_cast<LONG>(static_cast<uint32_t>((node_.id >> 32) & 0xffffffffu));
    LONG revision = runtime_revision_;
    SafeArrayPutElement(*out, &i0, &tag);
    SafeArrayPutElement(*out, &i1, &lo);
    SafeArrayPutElement(*out, &i2, &hi);
    SafeArrayPutElement(*out, &i3, &revision);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE
  get_BoundingRectangle(UiaRect* out) override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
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
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetFocus() override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    return perform(node_.id, a11y::Action::Focus) ? S_OK : E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE get_FragmentRoot(
      IRawElementProviderFragmentRoot** out) override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    return root_->QueryInterface(
        __uuidof(IRawElementProviderFragmentRoot),
        reinterpret_cast<void**>(out));
  }

  // IInvokeProvider
  HRESULT STDMETHODCALLTYPE Invoke() override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    return perform(node_.id, a11y::Action::Press) ? S_OK : E_FAIL;
  }

  // IToggleProvider
  HRESULT STDMETHODCALLTYPE Toggle() override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    if (node_.role == a11y::Role::MenuItem)
      return perform(node_.id, a11y::Action::Press) ? S_OK : E_FAIL;
    return perform(node_.id, a11y::Action::Toggle) ? S_OK : E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE get_ToggleState(ToggleState* out) override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    *out = node_.mixed ? ToggleState_Indeterminate
           : node_.checked ? ToggleState_On
                           : ToggleState_Off;
    return S_OK;
  }

  // ISelectionItemProvider
  HRESULT STDMETHODCALLTYPE Select() override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    return perform(node_.id, a11y::Action::Select) ? S_OK : E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE AddToSelection() override { return Select(); }
  HRESULT STDMETHODCALLTYPE RemoveFromSelection() override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE get_IsSelected(BOOL* out) override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    *out = (node_.selected || node_.checked) ? TRUE : FALSE;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE
  get_SelectionContainer(IRawElementProviderSimple** out) override {
    *out = nullptr;
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    return S_OK;
  }

  // IRangeValueProvider
  HRESULT STDMETHODCALLTYPE SetValue(double value) override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    if (node_.read_only) return E_FAIL;
    return perform(node_.id, a11y::Action::SetValue, {}, value) ? S_OK
                                                                : E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE get_Value(double* out) override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    *out = node_.range_value;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_Minimum(double* out) override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    *out = node_.min_value;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_Maximum(double* out) override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    *out = node_.max_value;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_SmallChange(double* out) override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    *out = node_.step;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_LargeChange(double* out) override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    *out = node_.step > 0.0 ? node_.step * 10.0
                           : (node_.max_value - node_.min_value) / 10.0;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_IsReadOnly(BOOL* out) override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    if (node_.role == a11y::Role::TextField) {
      *out = (node_.read_only || !node_.editable) ? TRUE : FALSE;
    } else {
      *out = node_.read_only ? TRUE : FALSE;
    }
    return S_OK;
  }

  // IValueProvider (TextField only)
  HRESULT STDMETHODCALLTYPE SetValue(LPCWSTR value) override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    if (node_.read_only || !node_.editable) return E_FAIL;
    return perform(node_.id, a11y::Action::SetValue, from_wide(value)) ? S_OK
                                                                       : E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE get_Value(BSTR* out) override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    *out = to_bstr(node_.value);
    return S_OK;
  }

  // IExpandCollapseProvider
  HRESULT STDMETHODCALLTYPE Expand() override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    return perform(node_.id, a11y::Action::Expand) ? S_OK : E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE Collapse() override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    return perform(node_.id, a11y::Action::Collapse) ? S_OK : E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE get_ExpandCollapseState(
      ExpandCollapseState* out) override {
    if (!usable()) return UIA_E_ELEMENTNOTAVAILABLE;
    *out = node_.expanded ? ExpandCollapseState_Expanded
                          : ExpandCollapseState_Collapsed;
    return S_OK;
  }

  bool usable() {
    if (root_) root_->refresh_if_stale();
    return available_ && root_ && root_->active();
  }
  bool perform(uint64_t id, a11y::Action action, std::string_view value = {},
               double number = 0.0) {
    if (!usable() || !node_.enabled) return false;
    return root_->perform(id, action, value, number);
  }

  NodeProvider* find_focused() {
    if (!usable()) return nullptr;
    if (node_.focused) return this;
    for (NodeProvider* kid : kids_) {
      if (NodeProvider* hit = kid->find_focused()) return hit;
    }
    return nullptr;
  }

  NodeProvider* hit_test(POINT pt) {
    if (!usable()) return nullptr;
    const RECT rc = node_screen_rect(root_->hwnd(), node_);
    if (!PtInRect(&rc, pt)) return nullptr;
    for (auto it = kids_.rbegin(); it != kids_.rend(); ++it) {
      if (NodeProvider* hit = (*it)->hit_test(pt)) return hit;
    }
    return this;
  }

  const a11y::Node& node() const { return node_; }
  NodeProvider* find_node(uint64_t id) {
    if (!available_) return nullptr;
    if (node_.id == id) return this;
    for (NodeProvider* kid : kids_) {
      if (NodeProvider* hit = kid->find_node(id)) return hit;
    }
    return nullptr;
  }
  void update_node(const a11y::Node& fresh) {
    node_ = fresh;
    node_.children.clear();
  }
  bool same_structure(const a11y::Node& fresh) const {
    if (!available_ || node_.id != fresh.id ||
        kids_.size() != fresh.children.size())
      return false;
    for (size_t i = 0; i < kids_.size(); ++i) {
      if (!kids_[i]->same_structure(fresh.children[i])) return false;
    }
    return true;
  }
  void bump_runtime_revision() { ++runtime_revision_; }
  void make_unavailable() {
    available_ = false;
    parent_ = nullptr;
    auto kids = std::move(kids_);
    kids_.clear();
    for (NodeProvider* kid : kids) {
      kid->make_unavailable();
      kid->Release();
    }
  }

 private:
  ~NodeProvider() {
    auto kids = std::move(kids_);
    kids_.clear();
    for (NodeProvider* kid : kids) {
      kid->make_unavailable();
      kid->Release();
    }
    if (root_) root_->Release();
  }

  RootProvider* root_;     // keeps the root alive while this node is held
  NodeProvider* parent_;   // nullptr for top-level nodes
  size_t index_;           // within parent's child list
  bool available_ = true;
  LONG refs_ = 1;          // owned by parent/root until tree removal
  LONG runtime_revision_ = 0;
  a11y::Node node_;
  std::vector<NodeProvider*> kids_;

  friend class RootProvider;
};

RootProvider::~RootProvider() {
  release_tree();
  std::erase(live_roots(), this);
}

void RootProvider::release_tree() {
  auto kids = std::move(kids_);
  kids_.clear();
  for (NodeProvider* kid : kids) {
    kid->make_unavailable();
    kid->Release();
  }
  built_ = true;
  stale_ = false;
  window_focus_pending_ = false;
  window_focus_request_id_ = 0;
  mark_focus_unknown();
}

void RootProvider::record_focus_from_tree(const a11y::Node& tree) {
  if (!active()) {
    mark_focus_unknown();
    return;
  }
  const a11y::Node* focused = find_focused_node(tree);
  reported_focus_known_ = true;
  reported_focus_id_ = focused ? focused->id : 0;
  reported_focus_index_ = focused ? focused->index_in_set : 0;
}

void RootProvider::record_current_focus() {
  record_focus_from_tree(snapshot_tree());
}

void RootProvider::mark_focus_unknown() {
  reported_focus_known_ = false;
  reported_focus_id_ = 0;
  reported_focus_index_ = 0;
}

void RootProvider::flush_window_focus(uint64_t request_id) {
  if (!active() || !window_focus_pending_ ||
      window_focus_request_id_ != request_id)
    return;
  if (!window_has_focus()) {
    cancel_window_focus();
    return;
  }
  announce_window_focus();
}

void RootProvider::announce_window_focus() {
  if (!window_has_focus() || ::GetFocus() != hwnd_) {
    cancel_window_focus();
    return;
  }
  if (!built_ || stale_) {
    a11y::Node tree = snapshot_tree();
    if (!active()) {
      cancel_window_focus();
      return;
    }
    reconcile_from(tree);
  }
  if (!window_has_focus() || ::GetFocus() != hwnd_) {
    cancel_window_focus();
    return;
  }
  NodeProvider* focused = focused_child();
  const uint64_t focused_id = focused ? focused->node().id : 0;
  const size_t focused_index =
      focused ? focused->node().index_in_set : 0;
  window_focus_pending_ = false;
  window_focus_request_id_ = 0;
  reported_focus_known_ = true;
  reported_focus_id_ = focused_id;
  reported_focus_index_ = focused_index;
  IRawElementProviderSimple* provider = nullptr;
  if (focused) {
    focused->AddRef();
    provider = static_cast<IRawElementProviderSimple*>(focused);
  } else {
    AddRef();
    provider = static_cast<IRawElementProviderSimple*>(this);
  }
  UiaRaiseAutomationEvent(provider, UIA_AutomationFocusChangedEventId);
  provider->Release();
}

const std::vector<NodeProvider*>& RootProvider::children() {
  if (!built_ && delegate_) {
    a11y::Node tree = delegate_->on_a11y_snapshot();
    reconcile_from(tree);
  }
  return kids_;
}

void RootProvider::refresh_if_stale() {
  if (!stale_ || !available_ || !delegate_) return;
  a11y::Node tree = delegate_->on_a11y_snapshot();
  reconcile_from(tree);
}

void RootProvider::reconcile_from(const a11y::Node& tree) {
  if (!available_) {
    release_tree();
    return;
  }
  sync_children(kids_, tree.children, nullptr);
  built_ = true;
  stale_ = false;
}

void RootProvider::sync_children(std::vector<NodeProvider*>& current,
                                 const std::vector<a11y::Node>& fresh,
                                 NodeProvider* owner) {
  std::unordered_map<uint64_t, NodeProvider*> existing;
  existing.reserve(current.size());
  for (NodeProvider* kid : current) existing.emplace(kid->node_.id, kid);
  std::vector<NodeProvider*> next;
  next.reserve(fresh.size());
  for (size_t i = 0; i < fresh.size(); ++i) {
    const a11y::Node& fn = fresh[i];
    NodeProvider* provider = nullptr;
    auto it = existing.find(fn.id);
    if (it != existing.end()) {
      provider = it->second;
      existing.erase(it);
      provider->update_node(fn);
    } else {
      provider = new NodeProvider(this, fn, owner, i);
    }
    provider->parent_ = owner;
    provider->index_ = i;
    provider->available_ = true;
    sync_children(provider->kids_, fn.children, provider);
    next.push_back(provider);
  }
  for (auto& [id, old] : existing) {
    (void)id;
    old->make_unavailable();
    old->Release();
  }
  current.swap(next);
}

NodeProvider* RootProvider::find_node(uint64_t id) {
  for (NodeProvider* kid : children()) {
    if (NodeProvider* hit = kid->find_node(id)) return hit;
  }
  return nullptr;
}

a11y::Node RootProvider::snapshot_tree() {
  return delegate_ ? delegate_->on_a11y_snapshot() : a11y::Node{};
}

RootProvider::NodeSnapshotMap RootProvider::capture_old_nodes(
    const std::vector<a11y::ChangeEvent>& events) {
  NodeSnapshotMap out;
  if (!built_ || !available_) return out;
  for (const a11y::ChangeEvent& event : events) {
    if (!event.node_id) continue;
    if (NodeProvider* old = find_node(event.node_id))
      out.emplace(event.node_id, old->node());
  }
  return out;
}

bool RootProvider::structure_differs(const a11y::Node& fresh) const {
  if (!available_ || kids_.size() != fresh.children.size()) return true;
  for (size_t i = 0; i < kids_.size(); ++i) {
    if (!kids_[i]->same_structure(fresh.children[i])) return true;
  }
  return false;
}

void RootProvider::reconcile_tree(const a11y::Node& tree) {
  reconcile_from(tree);
}

NodeProvider* RootProvider::focused_child() {
  for (NodeProvider* kid : children()) {
    if (NodeProvider* hit = kid->find_focused()) return hit;
  }
  return nullptr;
}

namespace {

const a11y::Node* find_snapshot_node(const a11y::Node& node, uint64_t id) {
  if (node.id == id) return &node;
  for (const a11y::Node& child : node.children) {
    if (const a11y::Node* found = find_snapshot_node(child, id))
      return found;
  }
  return nullptr;
}

VARIANT variant_bool(bool value) {
  VARIANT variant;
  VariantInit(&variant);
  variant.vt = VT_BOOL;
  variant.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
  return variant;
}

VARIANT variant_long(LONG value) {
  VARIANT variant;
  VariantInit(&variant);
  variant.vt = VT_I4;
  variant.lVal = value;
  return variant;
}

VARIANT variant_double(double value) {
  VARIANT variant;
  VariantInit(&variant);
  variant.vt = VT_R8;
  variant.dblVal = value;
  return variant;
}

VARIANT variant_bstr(const std::string& value) {
  VARIANT variant;
  VariantInit(&variant);
  variant.vt = VT_BSTR;
  variant.bstrVal = to_bstr(value);
  if (!variant.bstrVal) variant.bstrVal = SysAllocString(L"");
  return variant;
}

void raise_property(IRawElementProviderSimple* provider, PROPERTYID property,
                    VARIANT old_value, VARIANT new_value) {
  UiaRaiseAutomationPropertyChangedEvent(provider, property, old_value,
                                         new_value);
  VariantClear(&old_value);
  VariantClear(&new_value);
}

LONG toggle_state(const a11y::Node& node) {
  if (node.mixed) return ToggleState_Indeterminate;
  return node.checked ? ToggleState_On : ToggleState_Off;
}

}  // namespace

void RootProvider::dispatch_batch(
    const a11y::Node& fresh, const std::vector<a11y::ChangeEvent>& events,
    const NodeSnapshotMap& old_nodes) {
  if (!available_ || !delegate_) return;
  const a11y::Node* focused_node = find_focused_node(fresh);
  const uint64_t focused_id = focused_node ? focused_node->id : 0;
  const size_t focused_index =
      focused_node ? focused_node->index_in_set : 0;
  const bool focused_tab_moved =
      reported_focus_known_ && focused_node &&
      focused_node->role == a11y::Role::Tab &&
      focused_id == reported_focus_id_ &&
      focused_index != reported_focus_index_;
  if (focused_tab_moved) {
    if (NodeProvider* focused = find_node(focused_id))
      focused->bump_runtime_revision();
  }
  bool focused_change = false;
  for (const a11y::ChangeEvent& event : events) {
    if (!available_) break;
    const a11y::Change changes = event.changes;
    NodeProvider* target = event.node_id ? find_node(event.node_id) : nullptr;
    if (target) target->AddRef();
    const a11y::Node* fresh_node =
        event.node_id ? find_snapshot_node(fresh, event.node_id) : nullptr;
    IRawElementProviderSimple* provider =
        target ? static_cast<IRawElementProviderSimple*>(target)
               : static_cast<IRawElementProviderSimple*>(this);
    if (a11y::has_change(changes, a11y::Change::Structure)) {
      UiaRaiseStructureChangedEvent(
          provider, StructureChangeType_ChildrenInvalidated, nullptr, 0);
    }
    if (target && fresh_node) {
      if (a11y::has_change(changes, a11y::Change::Focused) &&
          fresh_node->focused)
        focused_change = true;
      const auto old_it = old_nodes.find(event.node_id);
      if (old_it != old_nodes.end()) {
        const a11y::Node& old = old_it->second;
        if (a11y::has_change(changes, a11y::Change::Name) &&
            old.name != fresh_node->name) {
          raise_property(provider, UIA_NamePropertyId, variant_bstr(old.name),
                         variant_bstr(fresh_node->name));
        }
        if (a11y::has_change(changes, a11y::Change::Description) &&
            old.description != fresh_node->description) {
          raise_property(provider, UIA_HelpTextPropertyId,
                         variant_bstr(old.description),
                         variant_bstr(fresh_node->description));
        }
        if ((a11y::has_change(changes, a11y::Change::Value) ||
             a11y::has_change(changes, a11y::Change::Text))) {
          if (fresh_node->has_range &&
              old.range_value != fresh_node->range_value) {
            raise_property(provider, UIA_RangeValueValuePropertyId,
                           variant_double(old.range_value),
                           variant_double(fresh_node->range_value));
          } else if (fresh_node->role == a11y::Role::TextField &&
                     old.value != fresh_node->value) {
            const std::string old_value =
                fresh_node->password ? std::string() : old.value;
            raise_property(provider, UIA_ValueValuePropertyId,
                           variant_bstr(old_value),
                           variant_bstr(fresh_node->value));
          }
        }
        if (a11y::has_change(changes, a11y::Change::Password) &&
            old.password != fresh_node->password &&
            fresh_node->role == a11y::Role::TextField) {
          raise_property(provider, UIA_IsPasswordPropertyId,
                         variant_bool(old.password),
                         variant_bool(fresh_node->password));
        }
        if (a11y::has_change(changes, a11y::Change::Enabled) &&
            old.enabled != fresh_node->enabled) {
          raise_property(provider, UIA_IsEnabledPropertyId,
                         variant_bool(old.enabled),
                         variant_bool(fresh_node->enabled));
        }
        if (a11y::has_change(changes, a11y::Change::Checked) &&
            toggle_state(old) != toggle_state(*fresh_node)) {
          raise_property(provider, UIA_ToggleToggleStatePropertyId,
                         variant_long(toggle_state(old)),
                         variant_long(toggle_state(*fresh_node)));
        }
        if (a11y::has_change(changes, a11y::Change::Selected) ||
            a11y::has_change(changes, a11y::Change::Selection)) {
          const bool old_selected = old.selected || old.checked;
          const bool new_selected =
              fresh_node->selected || fresh_node->checked;
          if (old_selected != new_selected) {
            raise_property(provider, UIA_SelectionItemIsSelectedPropertyId,
                           variant_bool(old_selected),
                           variant_bool(new_selected));
            if (new_selected)
              UiaRaiseAutomationEvent(
                  provider, UIA_SelectionItem_ElementSelectedEventId);
          } else if (a11y::has_change(changes, a11y::Change::Selection)) {
            UiaRaiseAutomationEvent(provider,
                                    UIA_Selection_InvalidatedEventId);
          }
        }
        if (a11y::has_change(changes, a11y::Change::Expanded) &&
            old.expanded != fresh_node->expanded) {
          raise_property(
              provider, UIA_ExpandCollapseExpandCollapseStatePropertyId,
              variant_long(old.expanded ? ExpandCollapseState_Expanded
                                        : ExpandCollapseState_Collapsed),
              variant_long(fresh_node->expanded ? ExpandCollapseState_Expanded
                                                : ExpandCollapseState_Collapsed));
        }
      }
    }
    if (target) target->Release();
  }
  if (focused_node) {
    const bool same_reported_focus =
        reported_focus_known_ && focused_id == reported_focus_id_;
    const bool focus_event_wanted =
        focused_tab_moved ||
        (focused_change &&
         (window_focus_pending_ || !same_reported_focus));
    // Raise focus last: screen readers name a control twice when it is
    // selected after it got the focus.
    if (focus_event_wanted && available_ && window_has_focus()) {
      if (NodeProvider* focused = find_node(focused_id)) {
        focused->AddRef();
        window_focus_pending_ = false;
        UiaRaiseAutomationEvent(
            static_cast<IRawElementProviderSimple*>(focused),
            UIA_AutomationFocusChangedEventId);
        focused->Release();
      }
    }
  }
  record_focus_from_tree(fresh);
}

HRESULT RootProvider::Navigate(NavigateDirection dir,
                               IRawElementProviderFragment** out) {
  *out = nullptr;
  if (!available_) return UIA_E_ELEMENTNOTAVAILABLE;
  refresh_if_stale();
  const auto& kids = children();
  if (dir == NavigateDirection_FirstChild && !kids.empty()) {
    *out = kids.front();
  } else if (dir == NavigateDirection_LastChild && !kids.empty()) {
    *out = kids.back();
  }
  if (!*out) return S_OK;
  (*out)->AddRef();
  return S_OK;
}

HRESULT RootProvider::ElementProviderFromPoint(
    double x, double y, IRawElementProviderFragment** out) {
  *out = nullptr;
  if (!available_) return UIA_E_ELEMENTNOTAVAILABLE;
  refresh_if_stale();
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
  *out = nullptr;
  if (!available_) return UIA_E_ELEMENTNOTAVAILABLE;
  refresh_if_stale();
  if (!window_has_focus()) return S_OK;
  NodeProvider* focused = focused_child();
  if (!focused) {
    *out = nullptr;
    return S_OK;
  }
  *out = focused;
  focused->AddRef();
  return S_OK;
}

class Win32A11ySink final : public a11y::ChangeSink {
 public:
  bool attached() const { return attached_; }

  void attach() {
    if (attached_) return;
    attached_ = true;
    a11y::set_change_sink(this);
  }

  void detach() {
    attached_ = false;
    a11y::set_change_sink(nullptr);
  }

  void on_changes(const std::vector<a11y::ChangeEvent>& events) override {
    if (events.empty()) return;
    if (!UiaClientsAreListening()) {
      for (RootProvider* root : live_roots()) {
        root->cancel_window_focus();
        root->mark_focus_unknown();
        root->mark_stale();
      }
      return;
    }
    std::vector<RootProvider*> roots = live_roots();
    for (RootProvider* root : roots) root->AddRef();
    std::vector<a11y::Node> fresh(roots.size());
    std::vector<RootProvider::NodeSnapshotMap> old_nodes(roots.size());
    std::vector<bool> structure_changed(roots.size(), false);
    for (size_t i = 0; i < roots.size(); ++i) {
      if (!roots[i]->active()) continue;
      old_nodes[i] = roots[i]->capture_old_nodes(events);
      fresh[i] = roots[i]->snapshot_tree();
      structure_changed[i] = roots[i]->structure_differs(fresh[i]);
      roots[i]->reconcile_tree(fresh[i]);
    }
    std::vector<std::vector<a11y::ChangeEvent>> per_root(roots.size());
    for (const a11y::ChangeEvent& event : events) {
      bool matched = false;
      for (size_t i = 0; i < roots.size(); ++i) {
        if (!roots[i]->active()) continue;
        if (roots[i]->find_node(event.node_id)) {
          per_root[i].push_back(event);
          matched = true;
        }
      }
      if (!matched &&
          a11y::has_change(event.changes, a11y::Change::Structure)) {
        for (size_t i = 0; i < roots.size(); ++i) {
          if (!roots[i]->active() || !structure_changed[i]) continue;
          per_root[i].push_back(event);
        }
      }
    }
    for (size_t i = 0; i < roots.size(); ++i) {
      if (!roots[i]->active()) continue;
      if (per_root[i].empty())
        roots[i]->record_focus_from_tree(fresh[i]);
      else
        roots[i]->dispatch_batch(fresh[i], per_root[i], old_nodes[i]);
    }
    for (RootProvider* root : roots) root->Release();
  }

  void flush_window_focus(HWND hwnd, uint64_t request_id) {
    if (!UiaClientsAreListening()) {
      for (RootProvider* root : live_roots()) {
        if (root->hwnd() != hwnd || !root->active()) continue;
        root->cancel_window_focus();
        root->mark_focus_unknown();
        root->mark_stale();
      }
      return;
    }
    // Let control focus changes from the same UI step run first, while the
    // window already counts as focused, so only the final control is
    // announced.
    a11y::flush_changes();
    RootProvider* root = nullptr;
    for (RootProvider* candidate : live_roots()) {
      if (candidate->hwnd() == hwnd && candidate->active()) {
        root = candidate;
        break;
      }
    }
    if (!root) return;
    root->AddRef();
    root->flush_window_focus(request_id);
    root->Release();
  }

 private:
  bool attached_ = false;
};

Win32A11ySink& win32_sink() {
  static Win32A11ySink sink;
  return sink;
}

}  // namespace

LRESULT a11y_wm_getobject(HWND hwnd, WindowDelegate& delegate, WPARAM wp,
                          LPARAM lp) {
  if (static_cast<DWORD>(lp) != UiaRootObjectId) return 0;
  if (!enter_ui_apartment()) return 0;
  RootProvider* root = nullptr;
  for (RootProvider* candidate : live_roots()) {
    if (candidate->hwnd() == hwnd && candidate->active()) {
      root = candidate;
      break;
    }
  }
  if (!root) root = new RootProvider(hwnd, delegate);
  Win32A11ySink& sink = win32_sink();
  if (!sink.attached()) sink.attach();
  if (!root->focus_known()) root->record_current_focus();
  root->AddRef();
  LRESULT result = UiaReturnRawElementProvider(
      hwnd, wp, lp, static_cast<IRawElementProviderSimple*>(root));
  root->Release();
  return result;
}

void a11y_window_focus_gained(HWND hwnd, WindowDelegate& delegate) {
  if (!UiaClientsAreListening()) {
    for (RootProvider* root : live_roots()) {
      if (root->hwnd() != hwnd || !root->active()) continue;
      root->set_window_focused(true);
      root->cancel_window_focus();
      root->mark_focus_unknown();
      root->mark_stale();
    }
    return;
  }
  if (!enter_ui_apartment()) return;
  RootProvider* root = nullptr;
  for (RootProvider* candidate : live_roots()) {
    if (candidate->hwnd() == hwnd && candidate->active()) {
      root = candidate;
      break;
    }
  }
  if (!root) root = new RootProvider(hwnd, delegate);
  Win32A11ySink& sink = win32_sink();
  if (!sink.attached()) sink.attach();
  root->set_window_focused(true);
  root->cancel_window_focus();
  static uint64_t next_request = 0;
  const uint64_t request_id = ++next_request;
  root->request_window_focus(request_id);
  // Announce after the current UI step so same-step focus changes, such as
  // opening or closing a dialog, collapse into one event for the final
  // element.
  post_to_ui([hwnd, request_id] {
    win32_sink().flush_window_focus(hwnd, request_id);
  });
}

void a11y_window_focus_lost(HWND hwnd) {
  const bool listening = UiaClientsAreListening();
  for (RootProvider* root : live_roots()) {
    if (root->hwnd() != hwnd || !root->active()) continue;
    root->set_window_focused(false);
    root->cancel_window_focus();
    if (!listening) {
      root->mark_focus_unknown();
      root->mark_stale();
    }
  }
}

void a11y_window_stale(HWND hwnd) {
  for (RootProvider* root : live_roots()) {
    if (root->hwnd() == hwnd) root->mark_stale();
  }
}

void a11y_window_destroyed(HWND hwnd) {
  std::vector<RootProvider*> roots = live_roots();
  for (RootProvider* root : roots) root->AddRef();
  for (RootProvider* root : roots) {
    if (root->hwnd() == hwnd && root->active()) root->disconnect();
  }
  // Lets UIA drop what it cached for the window.
  UiaReturnRawElementProvider(hwnd, 0, 0, nullptr);
  for (RootProvider* root : roots) {
    if (root->hwnd() == hwnd && root->take_registry_ref())
      root->Release();
  }
  for (RootProvider* root : roots) root->Release();
  bool any_active = false;
  for (RootProvider* root : live_roots())
    if (root->active()) any_active = true;
  if (!any_active) win32_sink().detach();
}

}  // namespace kumiko
