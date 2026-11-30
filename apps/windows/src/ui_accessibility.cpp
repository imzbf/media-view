#include <mv/app.hpp>
#include <objbase.h>
#include <unknwn.h>
#include <UIAutomation.h>
#include <oleauto.h>
#include <atomic>
#include <cmath>
#include <new>

namespace mv {
namespace {
constexpr wchar_t identity_property[] = L"MediaView.UIAutomation.Identity";
std::atomic<ULONG_PTR> next_identity{1};

// A provider retains HWND and a per-window identity, never an App pointer. All
// snapshot/action messages finish synchronously before their stack data expires.
class Provider final : public IRawElementProviderSimple,
    public IRawElementProviderFragment,
    public IRawElementProviderFragmentRoot,
    public IInvokeProvider,
    public IToggleProvider,
    public IRangeValueProvider,
    public ISelectionItemProvider,
    public ISelectionProvider {
    std::atomic<ULONG> references_{1};
    HWND window_;
    ULONG_PTR identity_;
    int id_;

    // IsWindow alone is insufficient: Windows can reuse a destroyed HWND while
    // an automation client still retains a provider for its previous owner.
    bool alive() const { return IsWindow(window_) && reinterpret_cast<ULONG_PTR>(GetPropW(window_,identity_property)) == identity_; }
    bool offscreen(const AccessibleNode& value) const {
        if (!IsWindowVisible(window_) || IsIconic(window_) || value.bounds.width <= 0 || value.bounds.height <= 0) return true;
        RECT client{}; GetClientRect(window_,&client); POINT origin{}; ClientToScreen(window_,&origin);
        return value.bounds.x + value.bounds.width <= origin.x || value.bounds.y + value.bounds.height <= origin.y || value.bounds.x >= origin.x + client.right || value.bounds.y >= origin.y + client.bottom;
    }
    HRESULT snapshot(AccessibilitySnapshot& result) const {
        if (!alive()) return UIA_E_ELEMENTNOTAVAILABLE;
        SendMessageW(window_,WM_MV_ACCESSIBILITY_SNAPSHOT,0,reinterpret_cast<LPARAM>(&result));
        return alive() ? S_OK : UIA_E_ELEMENTNOTAVAILABLE;
    }
    HRESULT node(AccessibleNode& result,AccessibilitySnapshot* all = nullptr) const {
        // Realized controls change on every render; retain an ID, not a pointer
        // into the hit list, and report removed controls as unavailable.
        AccessibilitySnapshot local;
        auto& state = all ? *all : local;
        HRESULT hr = snapshot(state); if (FAILED(hr)) return hr;
        for (const auto& value : state.nodes) if (value.id == id_) { result = value; return S_OK; }
        return UIA_E_ELEMENTNOTAVAILABLE;
    }
    Provider* make(int id) const { return new (std::nothrow) Provider(window_,identity_,id); }
    static bool selectable(const AccessibleNode& value) { return value.control_type == UIA_ListItemControlTypeId || value.control_type == UIA_TabItemControlTypeId || value.control_type == UIA_RadioButtonControlTypeId; }
    HRESULT dispatch(UINT message) {
        AccessibleNode value; HRESULT hr = node(value); if (FAILED(hr)) return hr;
        if (!value.enabled) return UIA_E_ELEMENTNOTENABLED;
        SendMessageW(window_,message,static_cast<WPARAM>(id_),0);
        return alive() ? S_OK : UIA_E_ELEMENTNOTAVAILABLE;
    }
    static HRESULT string_variant(VARIANT* output,const std::wstring& value) { output->vt = VT_BSTR; output->bstrVal = SysAllocStringLen(value.data(),static_cast<UINT>(value.size())); return output->bstrVal ? S_OK : E_OUTOFMEMORY; }
public:
    Provider(HWND window,ULONG_PTR identity,int id) : window_(window),identity_(identity),id_(id) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid,void** result) override {
        if (!result) return E_POINTER; *result = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IRawElementProviderSimple)) *result = static_cast<IRawElementProviderSimple*>(this);
        else if (riid == __uuidof(IRawElementProviderFragment)) *result = static_cast<IRawElementProviderFragment*>(this);
        else if (riid == __uuidof(IRawElementProviderFragmentRoot) && id_ == 0) *result = static_cast<IRawElementProviderFragmentRoot*>(this);
        else if (riid == __uuidof(IInvokeProvider) && id_ != 0) *result = static_cast<IInvokeProvider*>(this);
        else if (riid == __uuidof(IToggleProvider) && id_ != 0) *result = static_cast<IToggleProvider*>(this);
        else if (riid == __uuidof(IRangeValueProvider) && id_ != 0) *result = static_cast<IRangeValueProvider*>(this);
        else if (riid == __uuidof(ISelectionItemProvider) && id_ != 0) *result = static_cast<ISelectionItemProvider*>(this);
        else if (riid == __uuidof(ISelectionProvider) && id_ == 0) *result = static_cast<ISelectionProvider*>(this);
        if (!*result) return E_NOINTERFACE; AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG count = --references_; if (!count) delete this; return count; }
    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* result) override { if (!result) return E_POINTER; *result = ProviderOptions_ServerSideProvider; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID pattern,IUnknown** result) override {
        if (!result) return E_POINTER; *result = nullptr; if (!alive()) return UIA_E_ELEMENTNOTAVAILABLE;
        if (id_ == 0) { if (pattern == UIA_SelectionPatternId) *result = static_cast<ISelectionProvider*>(this); }
        else { AccessibleNode value; HRESULT hr = node(value); if (FAILED(hr)) return hr;
            if (pattern == UIA_RangeValuePatternId && value.range) *result = static_cast<IRangeValueProvider*>(this);
            else if (pattern == UIA_TogglePatternId && value.toggle) *result = static_cast<IToggleProvider*>(this);
            else if (pattern == UIA_SelectionItemPatternId && selectable(value)) *result = static_cast<ISelectionItemProvider*>(this);
            else if (pattern == UIA_InvokePatternId && !value.toggle && !value.range) *result = static_cast<IInvokeProvider*>(this);
        }
        if (*result) AddRef(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID property,VARIANT* result) override {
        if (!result) return E_POINTER; VariantInit(result);
        AccessibilitySnapshot state; AccessibleNode value;
        HRESULT hr = id_ == 0 ? snapshot(state) : node(value,&state); if (FAILED(hr)) return hr;
        auto boolean = [&](bool v) { result->vt = VT_BOOL; result->boolVal = v ? VARIANT_TRUE : VARIANT_FALSE; };
        auto integer = [&](int v) { result->vt = VT_I4; result->lVal = v; };
        switch (property) {
            case UIA_ControlTypePropertyId: integer(id_ == 0 ? UIA_WindowControlTypeId : value.control_type); break;
            case UIA_NamePropertyId: {
                if (id_) return string_variant(result,value.name);
                int length = GetWindowTextLengthW(window_); std::wstring name(length + 1,L'\0'); GetWindowTextW(window_,name.data(),length + 1); name.resize(length); return string_variant(result,name);
            }
            case UIA_AutomationIdPropertyId: return string_variant(result,id_ == 0 ? L"MediaViewWindow" : value.automation_id);
            case UIA_ClassNamePropertyId: return string_variant(result,id_ == 0 ? L"MediaViewNativeWindow" : L"MediaViewControl");
            case UIA_FrameworkIdPropertyId: return string_variant(result,L"Win32");
            case UIA_ProcessIdPropertyId: integer(static_cast<int>(GetCurrentProcessId())); break;
            case UIA_NativeWindowHandlePropertyId: if (id_ == 0) integer(static_cast<int>(reinterpret_cast<INT_PTR>(window_))); break;
            case UIA_IsControlElementPropertyId: case UIA_IsContentElementPropertyId: boolean(true); break;
            case UIA_IsEnabledPropertyId: boolean(id_ == 0 ? IsWindowEnabled(window_) != FALSE : value.enabled); break;
            case UIA_IsKeyboardFocusablePropertyId: boolean(id_ == 0 || value.enabled); break;
            case UIA_HasKeyboardFocusPropertyId: boolean(id_ ? state.focused_id == id_ : state.focused_id == 0 && GetGUIThreadInfoFocus()); break;
            case UIA_IsOffscreenPropertyId: boolean(id_ ? offscreen(value) : !IsWindowVisible(window_) || IsIconic(window_)); break;
            case UIA_IsInvokePatternAvailablePropertyId: boolean(id_ != 0 && !value.toggle && !value.range); break;
            case UIA_IsTogglePatternAvailablePropertyId: boolean(id_ != 0 && value.toggle); break;
            case UIA_IsRangeValuePatternAvailablePropertyId: boolean(id_ != 0 && value.range); break;
            case UIA_RangeValueValuePropertyId: if (id_ && value.range) { result->vt = VT_R8; result->dblVal = value.value; } break;
            case UIA_RangeValueMinimumPropertyId: if (id_ && value.range) { result->vt = VT_R8; result->dblVal = value.minimum; } break;
            case UIA_RangeValueMaximumPropertyId: if (id_ && value.range) { result->vt = VT_R8; result->dblVal = value.maximum; } break;
            case UIA_RangeValueSmallChangePropertyId: if (id_ && value.range) { result->vt = VT_R8; result->dblVal = value.small_change; } break;
            case UIA_RangeValueLargeChangePropertyId: if (id_ && value.range) { result->vt = VT_R8; result->dblVal = value.large_change; } break;
            case UIA_RangeValueIsReadOnlyPropertyId: if (id_ && value.range) boolean(!value.enabled); break;
            case UIA_IsSelectionItemPatternAvailablePropertyId: boolean(id_ != 0 && selectable(value)); break;
            case UIA_IsSelectionPatternAvailablePropertyId: boolean(id_ == 0); break;
            case UIA_SelectionItemIsSelectedPropertyId: if (id_) boolean(value.selected); break;
            case UIA_ToggleToggleStatePropertyId: if (id_ && value.toggle) integer(value.checked ? ToggleState_On : ToggleState_Off); break;
            default: break;
        }
        return S_OK;
    }
    bool GetGUIThreadInfoFocus() const { GUITHREADINFO info{sizeof(info)}; DWORD thread = GetWindowThreadProcessId(window_,nullptr); return GetGUIThreadInfo(thread,&info) && (info.hwndFocus == window_ || IsChild(window_,info.hwndFocus)); }
    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** result) override { if (!result) return E_POINTER; *result = nullptr; if (!alive()) return UIA_E_ELEMENTNOTAVAILABLE; return id_ == 0 ? UiaHostProviderFromHwnd(window_,result) : S_OK; }
    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction,IRawElementProviderFragment** result) override {
        if (!result) return E_POINTER; *result = nullptr; AccessibilitySnapshot state; HRESULT hr = snapshot(state); if (FAILED(hr)) return hr;
        int target = -1;
        if (id_ == 0) { if (!state.nodes.empty() && direction == NavigateDirection_FirstChild) target = state.nodes.front().id; else if (!state.nodes.empty() && direction == NavigateDirection_LastChild) target = state.nodes.back().id; }
        else {
            auto it = std::find_if(state.nodes.begin(),state.nodes.end(),[&](const auto& value) { return value.id == id_; }); if (it == state.nodes.end()) return UIA_E_ELEMENTNOTAVAILABLE;
            if (direction == NavigateDirection_Parent) target = 0;
            else if (direction == NavigateDirection_NextSibling && it + 1 != state.nodes.end()) target = (it + 1)->id;
            else if (direction == NavigateDirection_PreviousSibling && it != state.nodes.begin()) target = (it - 1)->id;
        }
        if (target != -1) { auto provider = make(target); if (!provider) return E_OUTOFMEMORY; *result = static_cast<IRawElementProviderFragment*>(provider); } return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** result) override {
        if (!result) return E_POINTER; *result = nullptr; if (!alive()) return UIA_E_ELEMENTNOTAVAILABLE; if (id_ == 0) return S_OK;
        SAFEARRAY* array = SafeArrayCreateVector(VT_I4,0,3); if (!array) return E_OUTOFMEMORY;
        LONG values[]{UiaAppendRuntimeId,static_cast<LONG>(identity_),id_}; for (LONG i = 0; i < 3; ++i) SafeArrayPutElement(array,&i,&values[i]); *result = array; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* result) override {
        if (!result) return E_POINTER; *result = {}; if (!alive()) return UIA_E_ELEMENTNOTAVAILABLE;
        if (!id_) { RECT rect{}; GetClientRect(window_,&rect); POINT origin{rect.left,rect.top}; ClientToScreen(window_,&origin); *result = {static_cast<double>(origin.x),static_cast<double>(origin.y),static_cast<double>(rect.right - rect.left),static_cast<double>(rect.bottom - rect.top)}; return S_OK; }
        AccessibleNode value; HRESULT hr = node(value); if (FAILED(hr)) return hr; *result = {value.bounds.x,value.bounds.y,value.bounds.width,value.bounds.height}; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** result) override { if (!result) return E_POINTER; *result = nullptr; return alive() ? S_OK : UIA_E_ELEMENTNOTAVAILABLE; }
    HRESULT STDMETHODCALLTYPE SetFocus() override {
        if (!alive()) return UIA_E_ELEMENTNOTAVAILABLE;
        if (!id_) { SendMessageW(window_,WM_MV_ACCESSIBILITY_FOCUS,0,0); return S_OK; }
        HRESULT hr = dispatch(WM_MV_ACCESSIBILITY_FOCUS); if (SUCCEEDED(hr)) UiaRaiseAutomationEvent(this,UIA_AutomationFocusChangedEventId); return hr;
    }
    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** result) override { if (!result) return E_POINTER; *result = nullptr; if (!alive()) return UIA_E_ELEMENTNOTAVAILABLE; auto provider = make(0); if (!provider) return E_OUTOFMEMORY; *result = provider; return S_OK; }
    HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(double x,double y,IRawElementProviderFragment** result) override {
        if (!result) return E_POINTER; *result = nullptr; AccessibilitySnapshot state; HRESULT hr = snapshot(state); if (FAILED(hr)) return hr;
        for (auto it = state.nodes.rbegin(); it != state.nodes.rend(); ++it) if (!offscreen(*it) && it->bounds.contains({x,y})) { auto provider = make(it->id); if (!provider) return E_OUTOFMEMORY; *result = provider; return S_OK; }
        auto provider = make(0); if (!provider) return E_OUTOFMEMORY; *result = provider; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment** result) override {
        if (!result) return E_POINTER; *result = nullptr; AccessibilitySnapshot state; HRESULT hr = snapshot(state); if (FAILED(hr)) return hr;
        if (!GetGUIThreadInfoFocus()) return S_OK;
        int target = 0; for (const auto& value : state.nodes) if (value.id == state.focused_id) { target = value.id; break; }
        auto provider = make(target); if (!provider) return E_OUTOFMEMORY; *result = provider; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Invoke() override { HRESULT hr = dispatch(WM_MV_ACCESSIBILITY_INVOKE); if (SUCCEEDED(hr)) UiaRaiseAutomationEvent(this,UIA_Invoke_InvokedEventId); return hr; }
    HRESULT STDMETHODCALLTYPE Toggle() override {
        AccessibleNode value; HRESULT hr = node(value); if (FAILED(hr)) return hr; if (!value.toggle) return UIA_E_INVALIDOPERATION;
        VARIANT before{},after{}; before.vt = after.vt = VT_I4; before.lVal = value.checked ? ToggleState_On : ToggleState_Off;
        hr = dispatch(WM_MV_ACCESSIBILITY_INVOKE); if (FAILED(hr)) return hr;
        hr = node(value); if (SUCCEEDED(hr)) { after.lVal = value.checked ? ToggleState_On : ToggleState_Off; UiaRaiseAutomationPropertyChangedEvent(this,UIA_ToggleToggleStatePropertyId,before,after); } return hr;
    }
    HRESULT STDMETHODCALLTYPE get_ToggleState(ToggleState* result) override { if (!result) return E_POINTER; AccessibleNode value; HRESULT hr = node(value); if (FAILED(hr)) return hr; if (!value.toggle) return UIA_E_INVALIDOPERATION; *result = value.checked ? ToggleState_On : ToggleState_Off; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetValue(double requested) override {
        AccessibleNode value; HRESULT hr = node(value); if (FAILED(hr)) return hr; if (!value.range) return UIA_E_INVALIDOPERATION;
        if (!value.enabled) return UIA_E_ELEMENTNOTENABLED;
        if (!std::isfinite(requested) || requested < value.minimum || requested > value.maximum) return E_INVALIDARG;
        VARIANT before{},after{}; before.vt = after.vt = VT_R8; before.dblVal = value.value;
        if (!SendMessageW(window_,WM_MV_ACCESSIBILITY_SET_VALUE,static_cast<WPARAM>(id_),reinterpret_cast<LPARAM>(&requested))) return UIA_E_INVALIDOPERATION;
        hr = node(value); if (SUCCEEDED(hr)) { after.dblVal = value.value; UiaRaiseAutomationPropertyChangedEvent(this,UIA_RangeValueValuePropertyId,before,after); } return hr;
    }
    HRESULT STDMETHODCALLTYPE get_Value(double* result) override { if (!result) return E_POINTER; AccessibleNode value; HRESULT hr = node(value); if (FAILED(hr)) return hr; if (!value.range) return UIA_E_INVALIDOPERATION; *result = value.value; return S_OK; }
    HRESULT STDMETHODCALLTYPE get_IsReadOnly(BOOL* result) override { if (!result) return E_POINTER; AccessibleNode value; HRESULT hr = node(value); if (FAILED(hr)) return hr; if (!value.range) return UIA_E_INVALIDOPERATION; *result = !value.enabled; return S_OK; }
    HRESULT STDMETHODCALLTYPE get_Maximum(double* result) override { if (!result) return E_POINTER; AccessibleNode value; HRESULT hr = node(value); if (FAILED(hr)) return hr; if (!value.range) return UIA_E_INVALIDOPERATION; *result = value.maximum; return S_OK; }
    HRESULT STDMETHODCALLTYPE get_Minimum(double* result) override { if (!result) return E_POINTER; AccessibleNode value; HRESULT hr = node(value); if (FAILED(hr)) return hr; if (!value.range) return UIA_E_INVALIDOPERATION; *result = value.minimum; return S_OK; }
    HRESULT STDMETHODCALLTYPE get_LargeChange(double* result) override { if (!result) return E_POINTER; AccessibleNode value; HRESULT hr = node(value); if (FAILED(hr)) return hr; if (!value.range) return UIA_E_INVALIDOPERATION; *result = value.large_change; return S_OK; }
    HRESULT STDMETHODCALLTYPE get_SmallChange(double* result) override { if (!result) return E_POINTER; AccessibleNode value; HRESULT hr = node(value); if (FAILED(hr)) return hr; if (!value.range) return UIA_E_INVALIDOPERATION; *result = value.small_change; return S_OK; }
    HRESULT STDMETHODCALLTYPE Select() override { AccessibleNode value; HRESULT hr = node(value); if (FAILED(hr)) return hr; if (!selectable(value)) return UIA_E_INVALIDOPERATION; if (value.selected) return S_OK; hr = dispatch(WM_MV_ACCESSIBILITY_INVOKE); if (SUCCEEDED(hr)) UiaRaiseAutomationEvent(this,UIA_SelectionItem_ElementSelectedEventId); return hr; }
    HRESULT STDMETHODCALLTYPE AddToSelection() override { return Select(); }
    HRESULT STDMETHODCALLTYPE RemoveFromSelection() override { AccessibleNode value; HRESULT hr = node(value); if (FAILED(hr)) return hr; return value.selected ? UIA_E_INVALIDOPERATION : S_OK; }
    HRESULT STDMETHODCALLTYPE get_IsSelected(BOOL* result) override { if (!result) return E_POINTER; AccessibleNode value; HRESULT hr = node(value); if (FAILED(hr)) return hr; *result = value.selected; return S_OK; }
    HRESULT STDMETHODCALLTYPE get_SelectionContainer(IRawElementProviderSimple** result) override { if (!result) return E_POINTER; *result = nullptr; if (!alive()) return UIA_E_ELEMENTNOTAVAILABLE; auto provider = make(0); if (!provider) return E_OUTOFMEMORY; *result = provider; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetSelection(SAFEARRAY** result) override {
        if (!result) return E_POINTER; *result = nullptr; AccessibilitySnapshot state; HRESULT hr = snapshot(state); if (FAILED(hr)) return hr;
        std::vector<int> selected; for (const auto& value : state.nodes) if (selectable(value) && value.selected) selected.push_back(value.id);
        SAFEARRAY* array = SafeArrayCreateVector(VT_UNKNOWN,0,static_cast<ULONG>(selected.size())); if (!array) return E_OUTOFMEMORY;
        for (LONG i = 0; i < static_cast<LONG>(selected.size()); ++i) { auto provider = make(selected[i]); if (!provider) { SafeArrayDestroy(array); return E_OUTOFMEMORY; } IUnknown* unknown = static_cast<IRawElementProviderSimple*>(provider); hr = SafeArrayPutElement(array,&i,unknown); provider->Release(); if (FAILED(hr)) { SafeArrayDestroy(array); return hr; } }
        *result = array; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_CanSelectMultiple(BOOL* result) override { if (!result) return E_POINTER; *result = TRUE; return S_OK; }
    HRESULT STDMETHODCALLTYPE get_IsSelectionRequired(BOOL* result) override { if (!result) return E_POINTER; *result = FALSE; return S_OK; }
};
} // namespace
LRESULT accessibility_object(HWND window,WPARAM wparam,LPARAM lparam) {
    if (static_cast<LONG>(lparam) != UiaRootObjectId) return 0;
    ULONG_PTR identity = reinterpret_cast<ULONG_PTR>(GetPropW(window,identity_property));
    if (!identity) { identity = next_identity.fetch_add(1); if (!SetPropW(window,identity_property,reinterpret_cast<HANDLE>(identity))) return 0; }
    auto provider = new (std::nothrow) Provider(window,identity,0); if (!provider) return 0;
    LRESULT result = UiaReturnRawElementProvider(window,wparam,lparam,provider); provider->Release(); return result;
}
} // namespace mv
