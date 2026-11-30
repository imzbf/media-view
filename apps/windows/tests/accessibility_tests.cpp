#include <windows.h>
#include <objbase.h>
#include <unknwn.h>
#include <UIAutomation.h>
#include <wrl/client.h>
#include <mv/app.hpp>
#include <atomic>
#include <future>
#include <iostream>
#include <thread>

namespace {
using Microsoft::WRL::ComPtr;
using namespace mv;
int passed = 0;
void check(bool value,const char* message) { if (!value) throw std::runtime_error(message); }
void success(HRESULT value,const char* message) { if (FAILED(value)) { std::cerr << "HRESULT=" << std::hex << value << std::dec << '\n'; throw std::runtime_error(message); } }
template<class F> void test(const char* name,F action) { action(); ++passed; std::cout << "PASS " << name << '\n'; }
struct Host {
    HWND window{};
    std::atomic<int> invocations{0};
    bool checked = false;
    double range = 3;
    std::promise<HWND> ready;
    std::thread thread;
    std::atomic<int> focus{0};
    static LRESULT CALLBACK procedure(HWND hwnd,UINT msg,WPARAM w,LPARAM l) {
        Host* self = reinterpret_cast<Host*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        if (msg == WM_NCCREATE) { self = static_cast<Host*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams); self->window = hwnd; SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self)); }
        if (!self) return DefWindowProcW(hwnd,msg,w,l);
        switch (msg) {
            case WM_GETOBJECT: return accessibility_object(hwnd,w,l);
            case WM_MV_ACCESSIBILITY_SNAPSHOT: {
                auto* snapshot = reinterpret_cast<AccessibilitySnapshot*>(l); snapshot->nodes.clear(); snapshot->focused_id = self->focus.load();
                snapshot->nodes.push_back({1,L"Open file",L"OpenFixture",{10,10,80,30},true,false,false,false,UIA_ButtonControlTypeId});
                snapshot->nodes.push_back({2,L"Removal",L"RemovalFixture",{10,50,80,30},true,false,true,self->checked,UIA_CheckBoxControlTypeId});
                AccessibleNode slider{3,L"Timeline",L"TimelineFixture",{10,90,200,30},true,false,false,false,UIA_SliderControlTypeId}; slider.range = true; slider.value = self->range; slider.minimum = 0; slider.maximum = 10; slider.small_change = .1; slider.large_change = 1; snapshot->nodes.push_back(slider);
                snapshot->nodes.push_back({4,L"Disabled",L"DisabledFixture",{10,130,80,30},false,false,false,false,UIA_ButtonControlTypeId});
                snapshot->nodes.push_back({5,L"Version",L"VersionFixture",{10,170,80,30},true,true,false,false,UIA_ListItemControlTypeId});
                return 1;
            }
            case WM_MV_ACCESSIBILITY_INVOKE: if (w == 1) ++self->invocations; else if (w == 2) self->checked = !self->checked; return 1;
            case WM_MV_ACCESSIBILITY_SET_VALUE: if (w == 3) { self->range = *reinterpret_cast<double*>(l); return 1; } return 0;
            case WM_MV_ACCESSIBILITY_FOCUS: self->focus = static_cast<int>(w); return 1;
            case WM_CLOSE: DestroyWindow(hwnd); return 0;
            case WM_DESTROY: PostQuitMessage(0); return 0;
        }
        return DefWindowProcW(hwnd,msg,w,l);
    }
    Host() {
        auto future = ready.get_future();
        thread = std::thread([this] {
            CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
            WNDCLASSEXW type{sizeof(type)}; type.lpfnWndProc = procedure; type.hInstance = GetModuleHandleW(nullptr); type.lpszClassName = L"MediaView.AccessibilityTestWindow"; RegisterClassExW(&type);
            HWND hwnd = CreateWindowExW(0,type.lpszClassName,L"MediaView accessibility fixture",WS_OVERLAPPEDWINDOW,-10000,-10000,400,320,nullptr,nullptr,type.hInstance,this);
            ready.set_value(hwnd);
            if (hwnd) { MSG message{}; while (GetMessageW(&message,nullptr,0,0) > 0) { TranslateMessage(&message); DispatchMessageW(&message); } }
            CoUninitialize();
        });
        window = future.get();
    }
    void close() { if (window && IsWindow(window)) PostMessageW(window,WM_CLOSE,0,0); if (thread.joinable()) thread.join(); }
    ~Host() { close(); }
};
ComPtr<IUIAutomationElement> find(IUIAutomation* automation,IUIAutomationElement* parent,const wchar_t* id) {
    VARIANT value{}; value.vt = VT_BSTR; value.bstrVal = SysAllocString(id); ComPtr<IUIAutomationCondition> condition;
    HRESULT hr = automation->CreatePropertyCondition(UIA_AutomationIdPropertyId,value,&condition); VariantClear(&value); success(hr,"create condition");
    ComPtr<IUIAutomationElement> result; success(parent->FindFirst(TreeScope_Children,condition.Get(),&result),"find child"); check(result != nullptr,"child missing"); return result;
}
template<class Pattern> ComPtr<Pattern> pattern(IUIAutomationElement* element,PATTERNID id) { ComPtr<Pattern> result; success(element->GetCurrentPatternAs(id,__uuidof(Pattern),reinterpret_cast<void**>(result.GetAddressOf())),"get pattern"); return result; }
}
int main() {
    HRESULT initialized = CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    try {
        success(initialized,"initialize COM"); Host host; check(host.window != nullptr,"create host");
        ComPtr<IUIAutomation> automation; success(CoCreateInstance(__uuidof(CUIAutomation),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&automation)),"create UIA");
        ComPtr<IUIAutomationElement> root; success(automation->ElementFromHandle(host.window,&root),"element from hwnd");
        test("root and fragment child properties",[&] { BSTR id{}; success(root->get_CurrentAutomationId(&id),"root id"); check(std::wstring(id,SysStringLen(id)) == L"MediaViewWindow","wrong root id"); SysFreeString(id); auto open = find(automation.Get(),root.Get(),L"OpenFixture"); CONTROLTYPEID type{}; success(open->get_CurrentControlType(&type),"child control type"); check(type == UIA_ButtonControlTypeId,"button type"); });
        test("invoke reaches the UI message protocol",[&] { auto open = find(automation.Get(),root.Get(),L"OpenFixture"); auto invoke = pattern<IUIAutomationInvokePattern>(open.Get(),UIA_InvokePatternId); success(invoke->Invoke(),"invoke"); check(host.invocations == 1,"invoke not dispatched"); });
        test("toggle exposes state and dispatches exactly once",[&] { auto box = find(automation.Get(),root.Get(),L"RemovalFixture"); auto toggle = pattern<IUIAutomationTogglePattern>(box.Get(),UIA_TogglePatternId); ToggleState state; success(toggle->get_CurrentToggleState(&state),"initial toggle"); check(state == ToggleState_Off,"initial checkbox"); success(toggle->Toggle(),"toggle"); success(toggle->get_CurrentToggleState(&state),"new toggle"); check(state == ToggleState_On,"checkbox did not change"); });
        test("range value preserves limits and updates value",[&] { auto slider = find(automation.Get(),root.Get(),L"TimelineFixture"); auto range = pattern<IUIAutomationRangeValuePattern>(slider.Get(),UIA_RangeValuePatternId); double value{}; success(range->get_CurrentMaximum(&value),"max"); check(value == 10,"range max"); success(range->SetValue(7.25),"set value"); success(range->get_CurrentValue(&value),"current value"); check(value == 7.25,"range value not changed"); check(FAILED(range->SetValue(12)),"out of range accepted"); });
        test("disabled invoke is rejected",[&] { auto button = find(automation.Get(),root.Get(),L"DisabledFixture"); auto invoke = pattern<IUIAutomationInvokePattern>(button.Get(),UIA_InvokePatternId); check(invoke->Invoke() == UIA_E_ELEMENTNOTENABLED,"disabled invoke accepted"); });
        test("selection item and selection container agree",[&] { auto item = find(automation.Get(),root.Get(),L"VersionFixture"); auto selected = pattern<IUIAutomationSelectionItemPattern>(item.Get(),UIA_SelectionItemPatternId); BOOL value{}; success(selected->get_CurrentIsSelected(&value),"is selected"); check(value,"selected item false"); auto selection = pattern<IUIAutomationSelectionPattern>(root.Get(),UIA_SelectionPatternId); ComPtr<IUIAutomationElementArray> elements; success(selection->GetCurrentSelection(&elements),"get selection"); int count{}; success(elements->get_Length(&count),"selection count"); check(count == 1,"selection container mismatch"); });
        test("root child navigation yields stable runtime identity",[&] { auto first = find(automation.Get(),root.Get(),L"OpenFixture"); auto second = find(automation.Get(),root.Get(),L"OpenFixture"); BOOL same{}; success(automation->CompareElements(first.Get(),second.Get(),&same),"compare elements"); check(same,"runtime identity changed"); });
        test("provider safely rejects destroyed host",[&] { auto item = find(automation.Get(),root.Get(),L"OpenFixture"); auto invoke = pattern<IUIAutomationInvokePattern>(item.Get(),UIA_InvokePatternId); host.close(); check(FAILED(invoke->Invoke()),"destroyed window accepted invoke"); });
        std::cout << passed << " accessibility tests passed\n"; CoUninitialize(); return 0;
    } catch (const std::exception& error) { std::cerr << "FAILED after " << passed << ": " << error.what() << '\n'; if (SUCCEEDED(initialized)) CoUninitialize(); return 1; }
}
