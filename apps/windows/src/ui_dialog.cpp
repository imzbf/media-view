#include <mv/ui_dialog.hpp>
#include <algorithm>
#include <dwmapi.h>
#include <uxtheme.h>
#include <vector>

namespace mv {
namespace {
constexpr wchar_t dialog_class[] = L"MediaView.NativeDetailsDialog";
constexpr int title_id = 401, warning_id = 402, list_id = 403, count_id = 404;
struct Dialog {
    HWND window{}, owner{}, title_control{}, warning_control{}, list{}, count{}, accept{}, cancel{};
    HFONT font{}, heading_font{};
    HBRUSH background = CreateSolidBrush(RGB(29,29,29));
    HBRUSH field = CreateSolidBrush(RGB(38,38,38));
    std::wstring title, warning;
    std::vector<std::wstring> lines;
    UINT dpi = 96;
    bool confirmation{}, done{}, accepted{};
    int scale(int value) const { return MulDiv(value,static_cast<int>(dpi),96); }
    ~Dialog() { if (font) DeleteObject(font); if (heading_font) DeleteObject(heading_font); DeleteObject(background); DeleteObject(field); }
    void replace_fonts() {
        HFONT previous = font, previous_heading = heading_font;
        font = CreateFontW(-scale(14),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
        heading_font = CreateFontW(-scale(18),0,0,0,FW_SEMIBOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
        for (HWND child : {warning_control,list,count,accept,cancel}) if (child) SendMessageW(child,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);
        if (title_control) SendMessageW(title_control,WM_SETFONT,reinterpret_cast<WPARAM>(heading_font),TRUE);
        if (previous) DeleteObject(previous); if (previous_heading) DeleteObject(previous_heading);
    }
    HWND child(const wchar_t* type,const wchar_t* text,DWORD style,int id) {
        HWND result = CreateWindowExW(0,type,text,WS_CHILD | WS_VISIBLE | style,0,0,1,1,window,reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),GetModuleHandleW(nullptr),nullptr);
        if (result) SetWindowTheme(result,L"DarkMode_Explorer",nullptr);
        return result;
    }
    void create() {
        title_control = child(L"STATIC",title.c_str(),SS_LEFT,title_id);
        warning_control = child(L"STATIC",warning.c_str(),SS_LEFT,warning_id);
        list = child(L"EDIT",L"",WS_TABSTOP | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_AUTOHSCROLL,list_id);
        std::wstring contents; for (const auto& line : lines) { if (!contents.empty()) contents += L"\r\n"; contents += line; }
        SendMessageW(list,EM_SETLIMITTEXT,static_cast<WPARAM>(std::max<std::size_t>(contents.size() + 1,65536)),0);
        SetWindowTextW(list,contents.c_str()); SendMessageW(list,EM_SETSEL,0,0);
        std::wstring count_text = confirmation ? L"共 " + std::to_wstring(lines.size()) + L" 个文件" : L"共 " + std::to_wstring(lines.size()) + L" 项";
        count = child(L"STATIC",count_text.c_str(),SS_LEFT,count_id);
        if (confirmation) accept = child(L"BUTTON",L"移到回收站",WS_TABSTOP | BS_OWNERDRAW,IDOK);
        cancel = child(L"BUTTON",confirmation ? L"取消" : L"完成",WS_TABSTOP | BS_OWNERDRAW,IDCANCEL);
        replace_fonts(); layout(); SetFocus(cancel);
    }
    void layout() {
        RECT area{}; GetClientRect(window,&area); int width = area.right, height = area.bottom;
        const int margin = scale(20), gap = scale(12), footer = scale(58), top = scale(20);
        MoveWindow(title_control,margin,top,std::max(1,width - 2 * margin),scale(29),TRUE);
        int warning_height = warning.empty() ? 0 : scale(48);
        MoveWindow(warning_control,margin,top + scale(36),std::max(1,width - 2 * margin),warning_height,TRUE);
        ShowWindow(warning_control,warning.empty() ? SW_HIDE : SW_SHOW);
        int list_y = top + scale(36) + warning_height + (warning.empty() ? 0 : scale(8));
        MoveWindow(list,margin,list_y,std::max(1,width - 2 * margin),std::max(scale(60),height - footer - list_y),TRUE);
        MoveWindow(count,margin,height - scale(36),std::max(1,width - scale(280)),scale(24),TRUE);
        int button_width = scale(112), button_height = scale(32), button_y = height - scale(42);
        MoveWindow(cancel,width - margin - button_width,button_y,button_width,button_height,TRUE);
        if (accept) MoveWindow(accept,width - margin - button_width * 2 - gap,button_y,button_width,button_height,TRUE);
    }
    void close(bool result) { accepted = result; done = true; if (window) DestroyWindow(window); }
    void draw_button(const DRAWITEMSTRUCT& item) {
        const bool disabled = (item.itemState & ODS_DISABLED) != 0, selected = (item.itemState & ODS_SELECTED) != 0;
        COLORREF color = item.CtlID == IDOK ? (selected ? RGB(29,73,116) : RGB(39,91,142)) : (selected ? RGB(55,55,55) : RGB(65,65,65));
        HBRUSH brush = CreateSolidBrush(color); HPEN pen = CreatePen(PS_SOLID,1,RGB(104,104,104));
        auto old_brush = SelectObject(item.hDC,brush), old_pen = SelectObject(item.hDC,pen);
        RoundRect(item.hDC,item.rcItem.left,item.rcItem.top,item.rcItem.right,item.rcItem.bottom,scale(8),scale(8));
        SelectObject(item.hDC,old_brush); SelectObject(item.hDC,old_pen); DeleteObject(brush); DeleteObject(pen);
        wchar_t text[96]{}; GetWindowTextW(item.hwndItem,text,96); auto old_font = SelectObject(item.hDC,font);
        SetBkMode(item.hDC,TRANSPARENT); SetTextColor(item.hDC,disabled ? RGB(125,125,125) : RGB(240,240,240)); RECT content = item.rcItem; DrawTextW(item.hDC,text,-1,&content,DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(item.hDC,old_font);
        if (item.itemState & ODS_FOCUS) { RECT focus = item.rcItem; InflateRect(&focus,-scale(3),-scale(3)); DrawFocusRect(item.hDC,&focus); }
    }
    static LRESULT CALLBACK procedure(HWND window,UINT message,WPARAM wparam,LPARAM lparam) {
        Dialog* self = reinterpret_cast<Dialog*>(GetWindowLongPtrW(window,GWLP_USERDATA));
        if (message == WM_NCCREATE) { self = static_cast<Dialog*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams); self->window = window; SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self)); }
        if (!self) return DefWindowProcW(window,message,wparam,lparam);
        switch (message) {
            case WM_CREATE: self->create(); return 0;
            case WM_SIZE: self->layout(); return 0;
            case WM_GETMINMAXINFO: { auto* info = reinterpret_cast<MINMAXINFO*>(lparam); info->ptMinTrackSize = {self->scale(420),self->scale(280)}; return 0; }
            case WM_DPICHANGED: { self->dpi = HIWORD(wparam); self->replace_fonts(); auto* rect = reinterpret_cast<RECT*>(lparam); SetWindowPos(window,nullptr,rect->left,rect->top,rect->right - rect->left,rect->bottom - rect->top,SWP_NOZORDER | SWP_NOACTIVATE); self->layout(); return 0; }
            case WM_ERASEBKGND: { RECT area{}; GetClientRect(window,&area); FillRect(reinterpret_cast<HDC>(wparam),&area,self->background); return 1; }
            case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT: { HDC dc = reinterpret_cast<HDC>(wparam); bool field = reinterpret_cast<HWND>(lparam) == self->list; SetTextColor(dc,RGB(235,235,235)); SetBkColor(dc,field ? RGB(38,38,38) : RGB(29,29,29)); return reinterpret_cast<LRESULT>(field ? self->field : self->background); }
            case WM_DRAWITEM: self->draw_button(*reinterpret_cast<DRAWITEMSTRUCT*>(lparam)); return TRUE;
            case WM_COMMAND: if (LOWORD(wparam) == IDCANCEL) { self->close(false); return 0; } if (LOWORD(wparam) == IDOK && self->confirmation) { self->close(true); return 0; } break;
            case DM_GETDEFID: return MAKELRESULT(IDCANCEL,DC_HASDEFID);
            case WM_CLOSE: self->close(false); return 0;
            case WM_DESTROY: self->done = true; return 0;
            case WM_NCDESTROY: SetWindowLongPtrW(window,GWLP_USERDATA,0); self->window = nullptr; break;
        }
        return DefWindowProcW(window,message,wparam,lparam);
    }
};
bool show_dialog(HWND owner,std::wstring_view title,const std::vector<std::wstring>& lines,std::wstring_view warning,bool confirm) {
    static const ATOM registered = [] { WNDCLASSEXW type{sizeof(type)}; type.lpfnWndProc = Dialog::procedure; type.hInstance = GetModuleHandleW(nullptr); type.hCursor = LoadCursorW(nullptr,IDC_ARROW); type.lpszClassName = dialog_class; return RegisterClassExW(&type); }();
    if (!registered) return false;
    Dialog state; state.owner = owner; state.title = title; state.lines = lines; state.warning = warning; state.confirmation = confirm; state.dpi = owner ? GetDpiForWindow(owner) : 96; if (!state.dpi) state.dpi = 96;
    RECT bounds{0,0,state.scale(530),state.scale(370)};
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_CLIPCHILDREN;
    AdjustWindowRectExForDpi(&bounds,style,FALSE,WS_EX_DLGMODALFRAME,state.dpi);
    int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
    RECT parent{}; if (!owner || !GetWindowRect(owner,&parent)) SystemParametersInfoW(SPI_GETWORKAREA,0,&parent,0);
    int x = parent.left + (parent.right - parent.left - width) / 2, y = parent.top + (parent.bottom - parent.top - height) / 2;
    HMONITOR monitor = MonitorFromWindow(owner,MONITOR_DEFAULTTONEAREST); MONITORINFO monitor_info{sizeof(monitor_info)};
    if (GetMonitorInfoW(monitor,&monitor_info)) { x = std::clamp(x,static_cast<int>(monitor_info.rcWork.left),std::max(static_cast<int>(monitor_info.rcWork.left),static_cast<int>(monitor_info.rcWork.right) - width)); y = std::clamp(y,static_cast<int>(monitor_info.rcWork.top),std::max(static_cast<int>(monitor_info.rcWork.top),static_cast<int>(monitor_info.rcWork.bottom) - height)); }
    HWND previous_focus = GetFocus(); bool enable_owner = owner && IsWindowEnabled(owner);
    // A nested caller may already have disabled the owner; restore only our change.
    if (enable_owner) EnableWindow(owner,FALSE);
    HWND window = CreateWindowExW(WS_EX_DLGMODALFRAME,dialog_class,state.title.c_str(),style,x,y,width,height,owner,nullptr,GetModuleHandleW(nullptr),&state);
    if (!window) { if (enable_owner && IsWindow(owner)) EnableWindow(owner,TRUE); return false; }
    BOOL dark = TRUE; DwmSetWindowAttribute(window,20,&dark,sizeof(dark)); ShowWindow(window,SW_SHOW); SetForegroundWindow(window); SetFocus(state.cancel);
    MSG message{};
    // Preserve WM_QUIT for the outer application loop and destroy the HWND
    // before its pointer to the stack-owned Dialog state can become invalid.
    while (!state.done) {
        int read = GetMessageW(&message,nullptr,0,0); if (read <= 0) { if (!read) PostQuitMessage(static_cast<int>(message.wParam)); break; }
        if (message.hwnd == window || IsChild(window,message.hwnd)) {
            if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) { state.close(false); continue; }
            // Enter confirms deletion only when its explicit action has focus.
            if (message.message == WM_KEYDOWN && message.wParam == VK_RETURN) { state.close(confirm && GetFocus() == state.accept); continue; }
            if (message.message == WM_KEYDOWN && message.wParam == 'A' && GetKeyState(VK_CONTROL) < 0 && GetFocus() == state.list) { SendMessageW(state.list,EM_SETSEL,0,-1); continue; }
            if (IsDialogMessageW(window,&message)) continue;
        }
        TranslateMessage(&message); DispatchMessageW(&message);
    }
    if (IsWindow(window)) DestroyWindow(window);
    if (enable_owner && IsWindow(owner)) { EnableWindow(owner,TRUE); SetActiveWindow(owner); if (IsWindow(previous_focus)) SetFocus(previous_focus); }
    return state.accepted;
}
} // namespace
bool confirmFiles(HWND owner,std::wstring_view title,const std::vector<std::wstring>& lines,std::wstring_view warning) { return show_dialog(owner,title,lines,warning,true); }
void showDetails(HWND owner,std::wstring_view title,const std::vector<std::wstring>& lines) { show_dialog(owner,title,lines,L"可滚动查看全部内容，选中文字后可复制。",false); }
void showAbout(HWND owner,std::wstring_view version) { std::vector<std::wstring> lines{L"MediaView " + std::wstring(version),L"原生 Windows 图片与视频浏览器",L"Windows 10 22H2 / Windows 11 · x64",L"图片：Windows Imaging Component",L"视频：Media Foundation",L"HEIC、HEVC、RAW 等格式由已安装的系统扩展提供支持。",L"第三方许可详见安装目录 THIRD-PARTY-NOTICES.txt。"}; show_dialog(owner,L"关于 MediaView",lines,L"浏览、选片、重复检查",false); }
} // namespace mv
