#include <mv/app.hpp>
#include <mv/files.hpp>
#include <mv/media.hpp>
#include <mv/media_bridge.hpp>
#include <mv/ui_dialog.hpp>
#include <d2d1_1.h>
#include <dwrite.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dwmapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <richedit.h>
#include <imm.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace mv {
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
namespace {
constexpr UINT wake_message = WM_APP + 1;
constexpr UINT video_message = WM_APP + 2;
constexpr UINT timer_frame = 1, timer_search = 2, timer_state = 3;
constexpr int search_id = 301, info_id = 302;
constexpr wchar_t class_name[] = L"MediaView.Native.Window";

void require(HRESULT result, const char* operation) {
    if (FAILED(result)) { std::ostringstream s; s << operation << " (0x" << std::hex << static_cast<unsigned>(result) << ")"; throw std::runtime_error(s.str()); }
}
D2D1_COLOR_F color(unsigned rgb, float alpha = 1) { return D2D1::ColorF(rgb, alpha); }
D2D1_RECT_F rect(RectD r) { return D2D1::RectF(static_cast<float>(r.x), static_cast<float>(r.y), static_cast<float>(r.x+r.width), static_cast<float>(r.y+r.height)); }
RectD inset(RectD r, double p) { return {r.x+p,r.y+p,std::max(0.,r.width-2*p),std::max(0.,r.height-2*p)}; }
std::wstring filename(const fs::path& p) { return p.filename().wstring(); }
std::wstring time_text(double seconds) {
    auto t = std::max(0, static_cast<int>(seconds)); wchar_t b[40]{};
    if(t>=3600) swprintf_s(b,L"%d:%02d:%02d",t/3600,t/60%60,t%60); else swprintf_s(b,L"%d:%02d",t/60,t%60);
    return b;
}
std::wstring size_text(std::int64_t bytes) {
    wchar_t b[64]{}; const double n = static_cast<double>(bytes);
    if(bytes>=1024*1024*1024) swprintf_s(b,L"%.2f GB",n/(1024*1024*1024));
    else if(bytes>=1024*1024) swprintf_s(b,L"%.1f MB",n/(1024*1024));
    else if(bytes>=1024) swprintf_s(b,L"%.1f KB",n/1024); else swprintf_s(b,L"%lld B",static_cast<long long>(bytes));
    return b;
}
std::wstring control_text(HWND h) { const auto n = GetWindowTextLengthW(h); std::wstring s(n+1,L'\0'); GetWindowTextW(h,s.data(),n+1); s.resize(n); return s; }

class Window;
// Detached workers retain this mailbox and shared services, never Window itself.
// Posted callbacks run on the UI thread; closing the mailbox drops late results.
struct Mailbox {
    std::mutex mutex;
    HWND hwnd{};
    bool alive{true};
    std::deque<std::function<void(Window&)>> pending;
    void post(std::function<void(Window&)> work) {
        std::lock_guard lock(mutex);
        if (!alive) return;
        pending.push_back(std::move(work));
        if(hwnd) PostMessageW(hwnd,wake_message,0,0);
    }
};
struct Hit {
    AccessibleNode node;
    std::function<void()> action;
};
struct Thumbnail {
    std::shared_ptr<const Frame> frame;
    ComPtr<ID2D1Bitmap1> bitmap;
    std::uint64_t used{};
    bool failed{};
};
struct ProgressState {
    bool visible{}, done{}, cancelled{};
    std::wstring title, detail;
    std::size_t completed{}, total{};
    fs::path directory;
    std::vector<std::wstring> failures;
};
struct MenuLabel { std::wstring text; bool top{}; };

class Window {
public:
    HINSTANCE instance{};
    HWND hwnd{}, search_edit{}, info_edit{};
    HFONT edit_font{};
    HMENU main_menu{};
    HBRUSH menu_background{};
    std::vector<std::unique_ptr<MenuLabel>> menu_labels;
    // Menus temporarily take focus, but editing commands still belong to RichEdit.
    HWND logical_edit{};
    bool menu_active{};
    std::shared_ptr<Mailbox> mailbox = std::make_shared<Mailbox>();
    std::shared_ptr<RecordStore> records = std::make_shared<RecordStore>();
    std::shared_ptr<ImageDecoder> decoder = std::make_shared<ImageDecoder>();
    std::unique_ptr<SelectionSession> selection;
    std::unique_ptr<DuplicateSession> duplicates;
    VideoPlayer player;
    bool video_initialized{};
    bool video_presented{};
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> device_context;
    ComPtr<IDXGISwapChain1> swap_chain;
    ComPtr<ID2D1Factory1> factory;
    ComPtr<ID2D1Device> d2d_device;
    ComPtr<ID2D1DeviceContext> dc;
    ComPtr<ID2D1Bitmap1> target, bitmap, video_bitmap;
    ComPtr<ID3D11Texture2D> video_texture;
    ComPtr<IDXGISurface> video_surface;
    ComPtr<IDWriteFactory> write_factory;
    ComPtr<IDWriteTextFormat> body_font, small_font, title_font, arrow_font;
    ComPtr<ID2D1SolidColorBrush> brush;
    std::shared_ptr<const Frame> presented_frame;
    std::vector<Hit> hits;
    int hover{}, pressed{}, focused{};
    std::unordered_map<std::wstring,Thumbnail> thumbs;
    std::unordered_map<std::wstring,std::stop_source> thumb_jobs;
    std::unordered_set<std::wstring> thumb_demand;
    std::uint64_t thumb_clock{}, thumb_generation{};
    std::uint64_t thumb_serial{};
    std::unordered_map<std::wstring,std::uint64_t> thumb_job_ids;
    std::size_t thumb_bytes{};
    std::vector<MediaEntry> library;
    fs::path root, current_path, before_duplicates;
    std::size_t current_index{};
    DecodedImage decoded;
    std::optional<MediaError> media_error;
    std::wstring message;
    std::wstring last_title;
    CanvasGeometry geometry;
    WorkspaceLayout layout;
    SizeD client;
    double dpi{96};
    bool recursive{true}, previous_recursive{true}, show_thumbnails{true},
        show_search{}, show_info{}, loading{}, opening{}, scanning{}, trashing{},
        fullscreen{}, minimized{}, active{true}, ime_composing{}, space_down{},
        panning{}, seeking{}, seek_was_playing{}, closing{}, modal{}, show_loading{};
    LibrarySort sort{LibrarySort::NameAscending};
    PointD last_pointer;
    RectD timeline, volume_track;
    bool volume_drag{};
    double seek_original{}, seek_target{};
    Clock::time_point last_seek{}, media_started{}, last_interaction{Clock::now()}, gif_deadline{};
    Clock::time_point last_device_recovery{};
    std::size_t gif_index{};
    unsigned gif_play{};
    bool gif_busy{};
    bool upgrading_original{}, close_when_operation_finishes{};
    bool close_when_file_finishes{}, video_click{};
    // Cancellation is cooperative: queued results must also match the request's
    // generation before they can change the current workspace.
    std::uint64_t media_generation{}, catalog_generation{}, search_generation{}, operation_generation{};
    bool catalog_preserves_workspace{};
    std::stop_source media_stop, catalog_stop, duplicate_stop, export_stop, search_stop;
    // Visibility and resolution changes invalidate GIF frames without replacing
    // the current media request or resetting its playback position.
    std::stop_source animation_stop;
    std::uint64_t animation_generation{};
    bool animation_paused{}, animation_failed{};
    Clock::duration animation_remaining{};
    std::optional<std::tuple<std::size_t,unsigned,Clock::duration>> reload_animation;
    std::wstring search_query;
    std::vector<fs::path> search_matches;
    int search_position{-1}, queued_search_direction{}, duplicate_depth{};
    bool search_busy{};
    double strip_offset{}, grid_offset{}, group_offset{}, version_offset{};
    std::size_t grid_focused{};
    WINDOWPLACEMENT normal_placement{sizeof(WINDOWPLACEMENT)};
    LONG_PTR normal_style{};
    ProgressState progress;
    std::deque<std::vector<fs::path>> queued_open;
    bool open_queue_waiting_for_save{};
    std::function<void()> pending_after_save;

    explicit Window(HINSTANCE h):instance(h){}
    ~Window() {
        { std::lock_guard lock(mailbox->mutex); mailbox->alive=false; mailbox->hwnd=nullptr; mailbox->pending.clear(); }
        cancel_workers();
        if(edit_font) DeleteObject(edit_font);
        if(menu_background)DeleteObject(menu_background);
    }
    RecordCallbacks callbacks() {
        auto store=records;
        return {[store](std::string_view c,std::string_view k){return store->load(std::string(c),std::string(k));},
            [store](std::string_view c,std::string_view k,const Json& j){store->save(std::string(c),std::string(k),j);}};
    }
    void cancel_workers() {
        media_stop.request_stop(); catalog_stop.request_stop(); duplicate_stop.request_stop(); export_stop.request_stop();search_stop.request_stop();
        animation_stop.request_stop();
        for(auto& [key,s]:thumb_jobs) s.request_stop();
    }
    void invalidate() { if(hwnd) InvalidateRect(hwnd,nullptr,FALSE); }
    const MediaEntry* current() const {
        if(duplicates) return nullptr;
        if(selection) return selection->current_photo();
        return current_index<library.size()? &library[current_index] : nullptr;
    }
    const std::vector<MediaEntry>& visible() const { return selection ? selection->visible_photos() : library; }
    bool is_video() const { return !current_path.empty() && kindForPath(current_path)==MediaKind::Video; }
    bool grid() const { return selection && !duplicates && selection->shows_grid(); }
    HWND edit_target() const { const HWND f=GetFocus();if(f==search_edit||f==info_edit)return f;return menu_active&&logical_edit&&IsWindowVisible(logical_edit)?logical_edit:nullptr; }
    bool text_editing() const { return edit_target()!=nullptr; }
    CommandState state() const {
        CommandState s;
        s.selection=selection!=nullptr; s.duplicates=duplicates!=nullptr; s.grid=grid();
        s.current=current()!=nullptr; s.decoded=decoded.frame!=nullptr;
        s.loading=loading; s.scanning=scanning; s.opening=opening; s.trashing=trashing; s.modal=modal||progress.visible;
        s.text_editing=text_editing(); s.ime_composing=ime_composing;
        if(selection && current()) s.status=selection->status_of(current()->path);
        return s;
    }
    bool create(int show);
    void initialize_graphics(bool restoring=false);
    void recover_graphics();
    void resize_graphics();
    void make_target();
    void render();
    void render_canvas(RectD bounds);
    void render_selection();
    void render_duplicates();
    void render_grid();
    void render_thumbnails();
    void render_overlays();
    void render_progress();
    void update_layout();
    RectD media_bounds() const;
    void position_edits();
    void update_info();
    void set_title();
    void fill(RectD r,unsigned c,float alpha=1,float radius=0);
    void stroke(RectD r,unsigned c,float alpha=1,float radius=0,float width=1);
    void text(std::wstring_view value,RectD r,unsigned c=0xECECEC,IDWriteTextFormat* font=nullptr,DWRITE_TEXT_ALIGNMENT align=DWRITE_TEXT_ALIGNMENT_LEADING);
    void button(int id,std::wstring label,RectD bounds,std::function<void()> action,bool enabled=true,bool selected=false,std::wstring automation={});
    void command_button(Command command,std::wstring label,RectD r,bool enabled=true,bool selected=false,std::wstring automation={}) {
        button(static_cast<int>(command),std::move(label),r,[this,command]{execute(command);},enabled,selected,std::move(automation));
    }
    void draw_thumbnail(const MediaEntry& entry,RectD bounds);
    ComPtr<ID2D1Bitmap1> make_bitmap(const Frame& frame);
    void prune_thumbnails();
    void open_inputs(std::vector<fs::path> paths,bool force=false);
    void accept_catalog(CatalogSnapshot result,std::uint64_t generation);
    void select_current(bool reload=false,bool keep_transform=false);
    void load_media(fs::path path,bool reload=false,bool keep_transform=false);
    void upgrade_original(bool actual=false);
    void set_media_visibility();
    void move(int direction);
    void start_selection();
    void exit_selection();
    void mark(PhotoSelectionStatus status);
    void set_filter(SelectionFilter filter);
    bool flush_records();
    void start_duplicates();
    void scan_duplicates_now();
    DuplicateCallbacks duplicate_callbacks();
    void select_duplicate(std::string id,std::optional<std::wstring> path={});
    void exit_duplicates();
    void clean_duplicates_now();
    void export_picked();
    void trash_current();
    void search_changed();
    void start_search();
    void navigate_search(int delta);
    void show_search_box(bool show);
    void toggle_info();
    void execute(Command command);
    bool enabled(Command command) const;
    void build_menu();
    void update_menu(HMENU menu);
    void context_menu(POINT point);
    std::vector<fs::path> choose_files(bool folder);
    void toggle_fullscreen();
    void save_window();
    void restore_window();
    void tick();
    void video_frame();
    void start_seek(PointD p);
    void update_seek(PointD p,bool final=false);
    void cancel_seek();
    void pointer_down(PointD p);
    void pointer_move(PointD p);
    void pointer_up(PointD p);
    void wheel(int delta,bool horizontal,PointD p);
    bool key(UINT key,bool down,bool repeated=false);
    void cancel_pointer();
    void dispatch_pending();
    void process_open_queue();
    void close();
    LRESULT message_handler(UINT msg,WPARAM w,LPARAM l);
    static LRESULT CALLBACK window_proc(HWND h,UINT m,WPARAM w,LPARAM l);
    static LRESULT CALLBACK edit_proc(HWND h,UINT m,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR data);
};

bool Window::create(int show) {
    WNDCLASSEXW wc{sizeof(wc)}; wc.style=CS_DBLCLKS; wc.lpfnWndProc=window_proc; wc.hInstance=instance;
    wc.hCursor=LoadCursorW(nullptr,IDC_ARROW); wc.lpszClassName=class_name;
    wc.hIcon=LoadIconW(instance,MAKEINTRESOURCEW(1)); wc.hIconSm=wc.hIcon;
    RegisterClassExW(&wc);
    hwnd=CreateWindowExW(WS_EX_ACCEPTFILES,class_name,L"MediaView",WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,
        CW_USEDEFAULT,CW_USEDEFAULT,1116,822,nullptr,nullptr,instance,this);
    if(!hwnd) return false;
    {std::lock_guard lock(mailbox->mutex); mailbox->hwnd=hwnd;}
    BOOL dark=TRUE; DwmSetWindowAttribute(hwnd,20,&dark,sizeof(dark));
    build_menu();
    LoadLibraryW(L"Msftedit.dll");
    search_edit=CreateWindowExW(0,MSFTEDIT_CLASS,L"",WS_CHILD|ES_AUTOHSCROLL|WS_TABSTOP,0,0,100,30,hwnd,reinterpret_cast<HMENU>(static_cast<INT_PTR>(search_id)),instance,nullptr);
    info_edit=CreateWindowExW(0,MSFTEDIT_CLASS,L"",WS_CHILD|ES_MULTILINE|ES_READONLY|ES_AUTOVSCROLL|WS_VSCROLL|WS_TABSTOP,0,0,100,100,hwnd,reinterpret_cast<HMENU>(static_cast<INT_PTR>(info_id)),instance,nullptr);
    for(HWND edit:{search_edit,info_edit}) {
        SendMessageW(edit,EM_SETBKGNDCOLOR,0,RGB(37,37,37));
        CHARFORMAT2W cf{}; cf.cbSize=sizeof(cf); cf.dwMask=CFM_COLOR|CFM_FACE|CFM_SIZE; cf.crTextColor=RGB(236,236,236); cf.yHeight=180; wcscpy_s(cf.szFaceName,L"Microsoft YaHei UI");
        SendMessageW(edit,EM_SETCHARFORMAT,SCF_ALL,reinterpret_cast<LPARAM>(&cf));
        SendMessageW(edit,EM_SETEVENTMASK,0,ENM_CHANGE|ENM_KEYEVENTS);
        SendMessageW(edit,EM_SETTEXTMODE,TM_PLAINTEXT,0);
        SetWindowSubclass(edit,edit_proc,1,reinterpret_cast<DWORD_PTR>(this));
    }
    SendMessageW(search_edit,EM_SETLIMITTEXT,4096,0);
    // The canvas uses letter shortcuts; only the RichEdit children need an IME
    // context. Leaving one on the parent can swallow P/X/U before key routing.
    ImmAssociateContext(hwnd,nullptr);
    initialize_graphics();
    restore_window();
    ShowWindow(hwnd,show); UpdateWindow(hwnd);
    SetTimer(hwnd,timer_frame,16,nullptr); SetTimer(hwnd,timer_state,200,nullptr);
    return true;
}

void Window::initialize_graphics(bool restoring) {
    auto hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT|D3D11_CREATE_DEVICE_VIDEO_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&device_context);
    if(FAILED(hr))hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&device_context);
    if(FAILED(hr)) hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&device_context);
    require(hr,"创建图形设备失败");
    require(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,IID_PPV_ARGS(&factory)),"创建绘图工厂失败");
    ComPtr<IDXGIDevice> dxgi; require(device.As(&dxgi),"获取图形设备失败");
    require(factory->CreateDevice(dxgi.Get(),&d2d_device),"创建绘图设备失败");
    require(d2d_device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,&dc),"创建绘图上下文失败");
    ComPtr<IDXGIAdapter> adapter; dxgi->GetAdapter(&adapter); ComPtr<IDXGIFactory2> dxgi_factory; adapter->GetParent(IID_PPV_ARGS(&dxgi_factory));
    DXGI_SWAP_CHAIN_DESC1 desc{}; desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count=1;
    // RichEdit child HWNDs draw with GDI. A blt swap chain preserves their
    // composition; flip-model presentation suppresses GDI updates on this HWND.
    desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT; desc.BufferCount=1; desc.SwapEffect=DXGI_SWAP_EFFECT_SEQUENTIAL; desc.AlphaMode=DXGI_ALPHA_MODE_IGNORE;
    require(dxgi_factory->CreateSwapChainForHwnd(device.Get(),hwnd,&desc,nullptr,nullptr,&swap_chain),"创建窗口画布失败");
    dxgi_factory->MakeWindowAssociation(hwnd,DXGI_MWA_NO_ALT_ENTER);
    require(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),reinterpret_cast<IUnknown**>(write_factory.GetAddressOf())),"创建文字引擎失败");
    auto font=[this](float size,ComPtr<IDWriteTextFormat>& out) { require(write_factory->CreateTextFormat(L"Microsoft YaHei UI",nullptr,DWRITE_FONT_WEIGHT_NORMAL,DWRITE_FONT_STYLE_NORMAL,DWRITE_FONT_STRETCH_NORMAL,size,L"zh-CN",&out),"创建字体失败"); out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); };
    font(12,body_font); font(10,small_font); font(18,title_font); font(26,arrow_font);
    require(dc->CreateSolidColorBrush(color(0xECECEC),&brush),"创建画笔失败");
    make_target();
    auto box=mailbox;
    auto err=restoring?player.reset_device(device.Get()):player.initialize(device.Get(),[box] { std::lock_guard lock(box->mutex); if(box->alive&&box->hwnd) PostMessageW(box->hwnd,video_message,0,0); });
    if(err) {
        video_initialized=false;
    } else video_initialized=true;
}
void Window::recover_graphics() {
    video_presented=false;
    if(dc)dc->SetTarget(nullptr);target.Reset();bitmap.Reset();video_bitmap.Reset();video_surface.Reset();video_texture.Reset();brush.Reset();
    for(auto& [key,thumbnail]:thumbs)thumbnail.bitmap.Reset();
    dc.Reset();d2d_device.Reset();factory.Reset();swap_chain.Reset();device_context.Reset();device.Reset();
    body_font.Reset();small_font.Reset();title_font.Reset();arrow_font.Reset();write_factory.Reset();
    initialize_graphics(true);if(presented_frame)bitmap=make_bitmap(*presented_frame);invalidate();
}
void Window::make_target() {
    if(!swap_chain) return;
    ComPtr<IDXGISurface> surface; require(swap_chain->GetBuffer(0,IID_PPV_ARGS(&surface)),"获取窗口画布失败");
    auto prop=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET|D2D1_BITMAP_OPTIONS_CANNOT_DRAW,D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_IGNORE),static_cast<float>(dpi),static_cast<float>(dpi));
    require(dc->CreateBitmapFromDxgiSurface(surface.Get(),&prop,&target),"绑定窗口画布失败");
    dc->SetTarget(target.Get()); dc->SetDpi(static_cast<float>(dpi),static_cast<float>(dpi));
    update_layout();
}
void Window::resize_graphics() {
    update_layout();
    if(!dc||minimized||client.width<1||client.height<1) return;
    dc->SetTarget(nullptr); target.Reset(); device_context->Flush();
    RECT r{}; GetClientRect(hwnd,&r);
    HRESULT hr=swap_chain->ResizeBuffers(0,static_cast<UINT>(r.right),static_cast<UINT>(r.bottom),DXGI_FORMAT_UNKNOWN,0);
    if(SUCCEEDED(hr)) make_target();else if(hr==DXGI_ERROR_DEVICE_REMOVED||hr==DXGI_ERROR_DEVICE_RESET)recover_graphics();
    invalidate();
}

void Window::fill(RectD r,unsigned c,float alpha,float radius) {
    if(r.width<=0||r.height<=0) return; brush->SetColor(color(c,alpha));
    if(radius>0) dc->FillRoundedRectangle(D2D1::RoundedRect(rect(r),radius,radius),brush.Get()); else dc->FillRectangle(rect(r),brush.Get());
}
void Window::stroke(RectD r,unsigned c,float alpha,float radius,float width) {
    brush->SetColor(color(c,alpha)); if(radius>0) dc->DrawRoundedRectangle(D2D1::RoundedRect(rect(r),radius,radius),brush.Get(),width); else dc->DrawRectangle(rect(r),brush.Get(),width);
}
void Window::text(std::wstring_view value,RectD r,unsigned c,IDWriteTextFormat* font,DWRITE_TEXT_ALIGNMENT align) {
    if(r.width<=0||r.height<=0||value.empty()) return;
    if(!font) font=body_font.Get(); font->SetTextAlignment(align); brush->SetColor(color(c));
    dc->DrawTextW(value.data(),static_cast<UINT32>(value.size()),font,rect(r),brush.Get(),D2D1_DRAW_TEXT_OPTIONS_CLIP);
}
void Window::button(int id,std::wstring label,RectD bounds,std::function<void()> action,bool is_enabled,bool selected,std::wstring automation) {
    unsigned bg=selected?0x243950:pressed==id?0x555555:hover==id?0x474747:0x333333;
    fill(bounds,bg,is_enabled?1.f:.35f,5); stroke(bounds,selected?0x65A8F3:0x505050,is_enabled?1.f:.35f,5);
    text(label,inset(bounds,4),is_enabled?0xECECEC:0x747474,nullptr,DWRITE_TEXT_ALIGNMENT_CENTER);
    if(focused==id && GetFocus()==hwnd) stroke(inset(bounds,2),0x65A8F3,1,3);
    AccessibleNode n; n.id=id; n.name=label; n.automation_id=automation.empty()?L"Command"+std::to_wstring(id):std::move(automation); n.bounds=bounds; n.enabled=is_enabled; n.selected=selected;
    hits.push_back({std::move(n),std::move(action)});
}
ComPtr<ID2D1Bitmap1> Window::make_bitmap(const Frame& frame) {
    ComPtr<ID2D1Bitmap1> result;
    if(!frame.valid()) return result;
    const auto props=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,frame.premultiplied?D2D1_ALPHA_MODE_PREMULTIPLIED:D2D1_ALPHA_MODE_IGNORE),96,96);
    require(dc->CreateBitmap(D2D1::SizeU(frame.width,frame.height),frame.bgra.data(),frame.stride,&props,&result),"上传图像失败");
    return result;
}

void Window::update_layout() {
    if(!hwnd) return; dpi=GetDpiForWindow(hwnd); if(!dpi) dpi=96;
    RECT r{}; GetClientRect(hwnd,&r); client={r.right*96./dpi,r.bottom*96./dpi};
    layout=workspace_layout(client,selection!=nullptr,grid(),duplicates!=nullptr,show_thumbnails&&!visible().empty());
    const auto canvas=media_bounds();geometry.resize({canvas.width,canvas.height},dpi/96.);
    position_edits();
    set_media_visibility();
}
RectD Window::media_bounds() const {
    auto result=layout.canvas;if(!duplicates)return result;
    if(layout.compact_duplicates){if(duplicate_depth<2)return {};result.y+=44;result.height=std::max(0.,result.height-44);return result;}
    result.x+=244;result.width=std::max(0.,result.width-244);result.height=std::max(0.,result.height-std::min(240.,std::max(90.,result.height*.45)));return result;
}
void Window::position_edits() {
    if(!search_edit) return;
    const double scale=dpi/96.;
    const auto canvas=media_bounds();
    const double search_width=std::max(0.,std::min(560.,canvas.width-24));
    const double search_x=canvas.x+(canvas.width-search_width)/2;
    const double search_y=canvas.y+12;
    if(show_search && !progress.visible) {
        MoveWindow(search_edit,static_cast<int>((search_x+10)*scale),static_cast<int>((search_y+6)*scale),static_cast<int>(std::max(24.,search_width-218)*scale),static_cast<int>(28*scale),TRUE);
        ShowWindow(search_edit,SW_SHOW);
    } else ShowWindow(search_edit,SW_HIDE);
    if(show_info && !grid() && !progress.visible && canvas.height>0) {
        const double width=std::min(320.,std::max(100.,canvas.width-24));
        const double y=canvas.y+(show_search?64:12);
        const double height=std::min(360.,std::max(60.,canvas.height-(show_search?76:24)));
        MoveWindow(info_edit,static_cast<int>((canvas.x+canvas.width-width-4)*scale),static_cast<int>((y+36)*scale),static_cast<int>((width-20)*scale),static_cast<int>(std::max(20.,height-48)*scale),TRUE);
        ShowWindow(info_edit,SW_SHOW);
    } else ShowWindow(info_edit,SW_HIDE);
}

void Window::render() {
    if(!dc||!target||minimized) return;
    hits.clear(); thumb_demand.clear();
    update_layout(); dc->BeginDraw(); dc->SetTransform(D2D1::Matrix3x2F::Identity()); dc->Clear(color(0x141414));
    if(duplicates) render_duplicates();
    else {
        if(selection) render_selection();
        if(grid()) render_grid(); else render_canvas(layout.canvas);
        if(layout.thumbnails.height>0) render_thumbnails();
    }
    render_overlays();set_title();
    if(progress.visible) render_progress();
    const auto hr=dc->EndDraw();
    if(hr==D2DERR_RECREATE_TARGET) { recover_graphics(); return; }
    if(SUCCEEDED(hr)){const auto presented=swap_chain->Present(1,0);if(presented==DXGI_ERROR_DEVICE_REMOVED||presented==DXGI_ERROR_DEVICE_RESET){recover_graphics();return;}}
    prune_thumbnails();
}

void Window::render_canvas(RectD bounds) {
    fill(bounds,0x0E0E0E);
    if(bounds.width<=0||bounds.height<=0) return;
    geometry.resize({bounds.width,bounds.height},dpi/96.);
    dc->PushAxisAlignedClip(rect(bounds),D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    ID2D1Bitmap1* source=is_video()?(video_presented?video_bitmap.Get():nullptr):bitmap.Get();
    if(source) {
        const auto o=geometry.orientation;
        const auto s=D2D1::SizeF(static_cast<float>(geometry.image_size.width),static_cast<float>(geometry.image_size.height));
        const double sc=geometry.scale;
        const double cx=bounds.x+bounds.width/2+geometry.offset.x, cy=bounds.y+bounds.height/2+geometry.offset.y;
        const auto transform=D2D1::Matrix3x2F::Translation(-s.width/2,-s.height/2)*
            D2D1::Matrix3x2F(static_cast<float>(o.a*sc),static_cast<float>(o.b*sc),static_cast<float>(o.c*sc),static_cast<float>(o.d*sc),static_cast<float>(cx),static_cast<float>(cy));
        dc->SetTransform(transform); dc->DrawBitmap(source,D2D1::RectF(0,0,s.width,s.height),1,D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
    } else {
        std::wstring title=loading?L"正在载入…":media_error?L"无法显示此媒体":current_path.empty()?L"拖入图片、视频或文件夹":L"正在准备预览…";
        if(selection&&!duplicates&&current_path.empty())title=opening?L"正在整理照片…":selection->filter()==SelectionFilter::Pending&&selection->counts().all>0?L"本轮筛选完成":L"这里还没有照片";
        text(title,{bounds.x+20,bounds.y+bounds.height/2-42,bounds.width-40,40},0xECECEC,title_font.Get(),DWRITE_TEXT_ALIGNMENT_CENTER);
        std::wstring detail=media_error?media_error->message:current_path.empty()?L"使用 ← → 浏览 · 图片可缩放拖拽 · 视频按空格播放":L"";
        if(selection&&!duplicates&&current_path.empty())detail=opening?L"选片范围包含此文件夹及其子目录。":L"共入选 "+std::to_wstring(selection->counts().picked)+L" 张照片，可以集中复核或导出原图。";
        text(detail,{bounds.x+24,bounds.y+bounds.height/2,bounds.width-48,48},0xB0B0B0,nullptr,DWRITE_TEXT_ALIGNMENT_CENTER);
        if(media_error) {
            command_button(Command::RetryMedia,L"重试",{bounds.x+bounds.width/2-90,bounds.y+bounds.height/2+56,80,30});
            if(!media_error->help_url.empty()) command_button(Command::InstallCodec,L"安装系统扩展",{bounds.x+bounds.width/2,bounds.y+bounds.height/2+56,130,30});
        } else if(current_path.empty()&&!loading&&!selection) command_button(Command::Open,L"打开…",{bounds.x+bounds.width/2-55,bounds.y+bounds.height/2+58,110,32});
    }
    if(!grid() && !current_path.empty()) {
        command_button(Command::Previous,L"‹",{bounds.x+12,bounds.y+bounds.height/2-22,44,44},enabled(Command::Previous),false,L"PreviousButton");
        command_button(Command::Next,L"›",{bounds.x+bounds.width-56,bounds.y+bounds.height/2-22,44,44},enabled(Command::Next),false,L"NextButton");
    }
    if(show_loading && loading) {fill({bounds.x+bounds.width-58,bounds.y+bounds.height-21,40,3},0x444444);const auto phase=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-media_started).count()%800;fill({bounds.x+bounds.width-58+phase/800.*26,bounds.y+bounds.height-21,14,3},0x65A8F3);}
    if(decoded.frame && (decoded.quality==PreviewQuality::embedded_preview || decoded.quality==PreviewQuality::unverified)) {
        const std::wstring label=decoded.quality==PreviewQuality::embedded_preview?L"内嵌预览 · 非完整原图":L"系统解码 · 原图质量未验证";
        fill({bounds.x+12,bounds.y+bounds.height-32,230,24},0x252525,.94f,5); text(label,{bounds.x+20,bounds.y+bounds.height-32,214,24},0xEBCB87,small_font.Get());
    }
    dc->PopAxisAlignedClip();
}

void Window::draw_thumbnail(const MediaEntry& entry,RectD bounds) {
    fill(bounds,0x191919,1,3);
    const auto key=entry.path.wstring(); thumb_demand.insert(key);
    auto it=thumbs.find(key);
    if(it!=thumbs.end()) {
        it->second.used=++thumb_clock;
        if(it->second.frame) {
            if(!it->second.bitmap) it->second.bitmap=make_bitmap(*it->second.frame);
            const auto& f=*it->second.frame; const auto scale=std::min(bounds.width/f.width,bounds.height/f.height);
            RectD dst{bounds.x+(bounds.width-f.width*scale)/2,bounds.y+(bounds.height-f.height*scale)/2,f.width*scale,f.height*scale};
            dc->DrawBitmap(it->second.bitmap.Get(),rect(dst),1,D2D1_INTERPOLATION_MODE_LINEAR); return;
        }
        text(it->second.failed?L"无法预览":L"…",bounds,0x777777,nullptr,DWRITE_TEXT_ALIGNMENT_CENTER); return;
    }
    text(entry.kind==MediaKind::Video?L"▷":L"…",bounds,0x777777,arrow_font.Get(),DWRITE_TEXT_ALIGNMENT_CENTER);
    if(thumb_jobs.size()>=4||minimized||opening) return;
    std::stop_source source; auto stop=source.get_token(); thumb_jobs.emplace(key,source);
    auto box=mailbox; auto dec=decoder; auto generation=thumb_generation;const auto serial=++thumb_serial;thumb_job_ids[key]=serial;
    std::thread([box,dec,key,kind=entry.kind,stop,generation,serial] {
        auto result=kind==MediaKind::Video?extract_video_frame(key,0,160,stop):dec->thumbnail(key,160,stop);
        box->post([key,generation,serial,cancelled=stop.stop_requested(),result=std::move(result)](Window& w) mutable {
            // A path may already have a replacement job; an older completion
            // must not remove that job before checking the catalog generation.
            auto found=w.thumb_job_ids.find(key);if(found==w.thumb_job_ids.end()||found->second!=serial)return;w.thumb_job_ids.erase(found);w.thumb_jobs.erase(key);
            if(generation!=w.thumb_generation) {w.invalidate();return;}
            if(cancelled){w.invalidate();return;}
            if(w.thumb_demand.contains(key)) {
                Thumbnail t; t.frame=result?result.value:nullptr; t.failed=!result; t.used=++w.thumb_clock;
                if(t.frame)w.thumb_bytes+=t.frame->byte_size(); w.thumbs.insert_or_assign(key,std::move(t));
            }
            w.invalidate();
        });
    }).detach();
}
void Window::prune_thumbnails() {
    for(auto& [key,job]:thumb_jobs) if(!thumb_demand.contains(key)) job.request_stop();
    while(thumbs.size()>128||thumb_bytes>32*1024*1024) {
        auto oldest=thumbs.end();
        for(auto it=thumbs.begin();it!=thumbs.end();++it) if(!thumb_demand.contains(it->first)&&(oldest==thumbs.end()||it->second.used<oldest->second.used)) oldest=it;
        if(oldest==thumbs.end()) break;
        if(oldest->second.frame) thumb_bytes-=oldest->second.frame->byte_size(); thumbs.erase(oldest);
    }
}

void Window::render_thumbnails() {
    auto area=layout.thumbnails; fill(area,0x1A1A1A); const auto& entries=visible();
    strip_offset=std::clamp(strip_offset,0.,std::max(0.,entries.size()*112.-area.width));
    const auto first=static_cast<std::size_t>(std::max(0.,std::floor(strip_offset/112)-1));
    const auto last=std::min(entries.size(),static_cast<std::size_t>(std::ceil((strip_offset+area.width)/112)+1));
    dc->PushAxisAlignedClip(rect(area),D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    for(auto i=first;i<last;++i) {
        const auto& entry=entries[i]; RectD card{area.x+i*112-strip_offset+4,area.y+8,104,96};
        const bool selected=path_equal(entry.path,current_path);
        fill(card,selected?0x243950:0x222222,1,7); if(selected)stroke(card,0x65A8F3,1,7,2);
        draw_thumbnail(entry,{card.x+4,card.y+4,96,62}); text(filename(entry.path),{card.x+4,card.y+68,96,20},0xECECEC,small_font.Get(),DWRITE_TEXT_ALIGNMENT_CENTER);
        if(selection&&selection->status_of(entry.path)==PhotoSelectionStatus::Picked)text(L"✓",{card.x+80,card.y+4,20,20},0x83D99D);
        AccessibleNode node{10000+static_cast<int>(i),filename(entry.path),L"Thumbnail"+std::to_wstring(i),card,true,selected}; node.control_type=50007;
        hits.push_back({std::move(node),[this,path=entry.path] { if(selection)selection->open_photo(path);else for(std::size_t j=0;j<library.size();++j)if(path_equal(library[j].path,path)){current_index=j;break;} select_current(); }});
    }
    dc->PopAxisAlignedClip();
}

void Window::set_title() {
    std::wstring title;
    if(duplicates)title=filename(root)+L" — 重复检查 · 照片与视频 · 包含子文件夹";
    else if(current_path.empty())title=(root.empty()?L"MediaView":filename(root)+L" — MediaView")+(opening?L" · 扫描中…":L"");
    else {
        const auto& entries=visible();const auto index=std::find_if(entries.begin(),entries.end(),[&](const auto& e){return path_equal(e.path,current_path);})-entries.begin();
        title=filename(current_path)+L" — "+std::to_wstring(index<static_cast<std::ptrdiff_t>(entries.size())?index+1:0)+L" / "+std::to_wstring(entries.size());
        if(decoded.frame)title+=L" · "+std::to_wstring(decoded.metadata.width)+L" × "+std::to_wstring(decoded.metadata.height)+L" · "+std::to_wstring(static_cast<int>(std::round(geometry.scale*geometry.backing_scale*100)))+L"%";
        else if(is_video()){const auto s=player.snapshot();if(s.width)title+=L" · "+std::to_wstring(s.width)+L" × "+std::to_wstring(s.height)+L" · "+time_text(s.duration);}
        if(trashing)title+=L" · 正在删除";else if(opening)title+=L" · 扫描中";
    }
    if(title!=last_title){last_title=title;SetWindowTextW(hwnd,title.c_str());}
}
void Window::update_info() {
    if(!info_edit) return;
    std::wstring value=current_path.wstring();
    if(decoded.frame) {
        value+=L"\r\n\r\n"+std::to_wstring(decoded.metadata.width)+L" × "+std::to_wstring(decoded.metadata.height)+L" 像素";
        value+=L"\r\n"+size_text(decoded.metadata.file_size)+L"\r\n"+decoded.metadata.format;
        for(const auto& [k,v]:decoded.metadata.properties) value+=L"\r\n"+k+L"："+v;
        if(decoded.quality==PreviewQuality::embedded_preview) value+=L"\r\n显示内嵌预览；不代表完整原始传感器图像。";
    } else if(is_video()) { auto s=player.snapshot(); value+=L"\r\n\r\n"+std::to_wstring(s.width)+L" × "+std::to_wstring(s.height)+L"\r\n时长 "+time_text(s.duration); }
    SetWindowTextW(info_edit,value.c_str());
}

void Window::open_inputs(std::vector<fs::path> paths,bool force) {
    if(paths.empty()) return;
    if(progress.visible||modal||trashing) {queued_open.push_back(std::move(paths));return;}
    if(!force && !flush_records()) {queued_open.push_front(std::move(paths));open_queue_waiting_for_save=true;return;}
    catalog_stop.request_stop(); catalog_stop=std::stop_source{}; const auto stop=catalog_stop.get_token();
    const auto generation=++catalog_generation;catalog_preserves_workspace=force; opening=true; message=L"正在扫描媒体…"; invalidate();
    // An explicit open leaves selection after the first accepted snapshot.
    // Refreshes retain its forced-recursive catalog and the current selection.
    auto box=mailbox; const bool recurse=selection?(force?true:previous_recursive):recursive;
    std::thread([box,paths=std::move(paths),generation,stop,recurse] {
        try {
            auto result=scanCatalog(paths,recurse,stop,[box,generation](const CatalogSnapshot& partial){if(!partial.entries.empty())box->post([generation,partial](Window& w)mutable{w.accept_catalog(std::move(partial),generation);});});
            if(stop.stop_requested()) return;
            box->post([result=std::move(result),generation](Window& w) mutable {w.accept_catalog(std::move(result),generation);});
        } catch(const Cancelled&){} catch(const std::exception& e) {
            box->post([generation,error=wide(e.what())](Window& w){if(generation!=w.catalog_generation)return;w.opening=false;w.message=error;w.invalidate();});
        }
    }).detach();
}
void Window::accept_catalog(CatalogSnapshot result,std::uint64_t generation) {
    if(generation!=catalog_generation) return;
    opening=!result.complete;
    // Rejected input leaves the old workspace intact. A valid, completed empty
    // catalog has a root and deliberately clears the previous media below.
    if(result.root.empty())return;
    const bool same_selection=selection&&path_equal(selection->root(),result.root);
    if(selection&&(!catalog_preserves_workspace||!same_selection)){selection.reset();recursive=previous_recursive;}
    if(duplicates){duplicate_stop.request_stop();++operation_generation;scanning=false;duplicates.reset();}
    if(result.entries.empty()) {
        if(result.complete){root=result.root;library.clear();current_index=0;if(selection)selection->update_photos({},true);select_current();}
        message=L"这个位置没有可浏览的图片或视频。";invalidate();process_open_queue();return;
    }
    root=std::move(result.root); library=sort_media(std::move(result.entries),sort);
    if(selection) selection->update_photos(library,result.complete);
    else {
        current_index=0;
        const auto preferred=result.preferred?result.preferred:(!current_path.empty()?std::optional<fs::path>(current_path):std::nullopt);
        if(preferred)for(std::size_t i=0;i<library.size();++i)if(path_equal(library[i].path,*preferred)){current_index=i;break;}
    }
    ++thumb_generation; for(auto& [key,job]:thumb_jobs)job.request_stop();
    message=result.skipped?L"已跳过 "+std::to_wstring(result.skipped)+L" 个无法访问的项目。":L"";
    select_current(); if(show_search)start_search(); if(result.complete)process_open_queue();
}
void Window::select_current(bool reload,bool keep_transform) {
    if(grid()) {
        // The session owns the selected grid item. A duplicate preview must not
        // remain the logical browse item after its workspace is dismissed.
        media_stop.request_stop();animation_stop.request_stop();++media_generation;++animation_generation;
        player.stop();decoded={};presented_frame.reset();bitmap.Reset();video_bitmap.Reset();video_texture.Reset();video_surface.Reset();
        media_error.reset();video_presented=false;loading=false;show_loading=false;gif_busy=false;upgrading_original=false;
        const auto* selected=selection->current_photo();current_path=selected?selected->path:fs::path{};geometry.set_image({});
        show_search_box(false);show_info=false;set_media_visibility();set_title();update_info();invalidate();position_edits();return;
    }
    if(show_search)start_search();
    const auto entry=current();
    if(!entry) {media_stop.request_stop();animation_stop.request_stop();++animation_generation;player.stop();decoded={};presented_frame.reset();bitmap.Reset();video_bitmap.Reset();current_path.clear();loading=false;geometry.set_image({});set_title();update_info();invalidate();return;}
    if(!reload&&path_equal(current_path,entry->path)&&((decoded.frame&&!media_error)||is_video())) {media_stop=std::stop_source{};set_media_visibility();invalidate();return;}
    load_media(entry->path,reload,keep_transform);
    const auto& entries=visible(); for(std::size_t i=0;i<entries.size();++i)if(path_equal(entries[i].path,entry->path)) {
        if(i*112<strip_offset)strip_offset=i*112.;else if((i+1)*112>strip_offset+client.width)strip_offset=(i+1)*112-client.width;break;
    }
}
void Window::load_media(fs::path path,bool reload,bool keep_transform) {
    media_stop.request_stop(); media_stop=std::stop_source{}; const auto stop=media_stop.get_token(); const auto generation=++media_generation;
    cancel_pointer(); player.stop();video_presented=false; video_bitmap.Reset();video_texture.Reset();video_surface.Reset();
    const bool preserve=reload&&path_equal(current_path,path)&&decoded.frame;
    reload_animation.reset();if(preserve&&decoded.animation)reload_animation=std::tuple{gif_index,gif_play,std::max(Clock::duration::zero(),gif_deadline-Clock::now())};
    current_path=std::move(path); media_error.reset(); loading=true;show_loading=false;media_started=Clock::now();
    animation_stop.request_stop();animation_stop=std::stop_source{};++animation_generation;animation_paused=false;animation_failed=false;
    gif_index=0;gif_play=0;gif_busy=false;upgrading_original=false;
    if(!preserve) {decoded={};presented_frame.reset();bitmap.Reset();geometry.set_image({});}
    set_title(); update_info(); invalidate();
    if(kindForPath(current_path)==MediaKind::Video) {
        if(auto error=player.open(current_path,generation,false)) {media_error=std::move(error);loading=false;invalidate();}
        set_media_visibility(); return;
    }
    auto box=mailbox;auto dec=decoder; const auto file=current_path;
    if(reload)dec->invalidate(file);
    const unsigned max_dimension=static_cast<unsigned>(std::max(2048.,std::max(client.width,client.height)*dpi/96.*2));
    std::thread([box,dec,file,generation,stop,preserve,keep_transform,max_dimension] {
        auto result=dec->decode(file,max_dimension,stop,true);
        if(stop.stop_requested())return;
        box->post([result=std::move(result),generation,preserve,keep_transform](Window& w) mutable {
            if(generation!=w.media_generation)return;
            w.loading=false;w.show_loading=false;
            if(result) {
                w.gif_index=0;w.gif_play=0;w.reload_animation.reset();
                w.decoded=std::move(result.value);w.presented_frame=w.decoded.frame;w.bitmap=w.make_bitmap(*w.presented_frame);
                const bool original=w.decoded.metadata.full_source_quality&&w.decoded.quality!=PreviewQuality::embedded_preview&&w.decoded.quality!=PreviewQuality::unverified;
                w.geometry.set_image({static_cast<double>(original?w.decoded.metadata.width:w.decoded.frame->width),static_cast<double>(original?w.decoded.metadata.height:w.decoded.frame->height)},!keep_transform);
                w.gif_deadline=Clock::now()+std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(w.decoded.animation?w.decoded.animation->delay_seconds(0):0));
                w.set_media_visibility();
            } else {w.media_error=std::move(result.error);if(!preserve){w.decoded={};w.bitmap.Reset();}else if(w.reload_animation){const auto [index,play,remaining]=*w.reload_animation;w.gif_index=index;w.gif_play=play;w.gif_deadline=Clock::now()+remaining;w.reload_animation.reset();w.set_media_visibility();}}
            w.update_info();w.invalidate();
        });
    }).detach();
}
void Window::upgrade_original(bool actual) {
    // Swap the decoder source without restarting GIF playback; the current
    // frame is re-read under a fresh animation generation after the upgrade.
    if(!decoded.frame||decoded.quality!=PreviewQuality::scaled||upgrading_original)return;
    upgrading_original=true;auto box=mailbox;auto dec=decoder;auto path=current_path;auto generation=media_generation;auto stop=media_stop.get_token();
    std::thread([box,dec,path,generation,stop,actual] {
        auto result=dec->decode(path,0,stop,true);
        box->post([generation,actual,result=std::move(result)](Window& w)mutable{
            if(generation!=w.media_generation)return;w.upgrading_original=false;
            if(result){w.animation_stop.request_stop();w.animation_stop=std::stop_source{};++w.animation_generation;w.gif_busy=false;w.decoded=std::move(result.value);if(!w.decoded.animation||w.gif_index==0){w.presented_frame=w.decoded.frame;w.bitmap=w.make_bitmap(*w.presented_frame);}else {const auto epoch=w.animation_generation;auto animation=w.decoded.animation;auto index=w.gif_index;auto box=w.mailbox;auto stop=w.animation_stop.get_token();w.gif_busy=true;std::thread([box,animation,index,epoch,stop]{auto frame=animation->frame(index,stop);box->post([epoch,frame=std::move(frame)](Window& view)mutable{if(epoch!=view.animation_generation)return;view.gif_busy=false;if(frame){view.presented_frame=frame.value;view.bitmap=view.make_bitmap(*view.presented_frame);view.invalidate();}});}).detach();}if(actual)w.geometry.actual_size();w.update_info();}
            else if(result.error&&result.error->kind!=MediaErrorKind::cancelled)w.message=L"无法载入完整图像，继续显示当前预览："+result.error->message;
            w.invalidate();
        });
    }).detach();
}
void Window::set_media_visibility() {
    const bool visible=!minimized&&IsWindowVisible(hwnd)&&!opening&&!grid()&&(!duplicates||media_bounds().height>0);
    player.set_visible(visible);
    if(!decoded.animation)return;
    if(!visible&&!animation_paused){animation_remaining=std::max(Clock::duration::zero(),gif_deadline-Clock::now());animation_paused=true;animation_stop.request_stop();++animation_generation;gif_busy=false;}
    else if(visible&&animation_paused){animation_paused=false;animation_stop=std::stop_source{};gif_deadline=Clock::now()+animation_remaining;}
}
void Window::move(int direction) {
    if(opening||progress.visible)return;
    if(duplicates) {
        const auto* group=duplicates->selected_group();const auto* file=duplicates->selected_file();if(!group||!file)return;
        auto index=std::find_if(group->files.begin(),group->files.end(),[&](const auto& f){return f.path==file->path;});
        auto at=static_cast<int>(index-group->files.begin())+direction;
        if(at>=0&&at<static_cast<int>(group->files.size()))select_duplicate(group->id,group->files[at].path);return;
    }
    if(selection)selection->move(direction);
    else if(!library.empty())current_index=static_cast<std::size_t>(std::clamp(static_cast<std::int64_t>(current_index)+direction,std::int64_t{0},static_cast<std::int64_t>(library.size()-1)));
    select_current();
}
void Window::start_selection() {
    if(selection){exit_selection();return;}
    if(duplicates&&!flush_records())return;
    if(root.empty()) {auto paths=choose_files(true);if(paths.empty())return;root=paths.front();}
    if(!flush_records())return;
    duplicates.reset(); previous_recursive=recursive;recursive=true;
    try {selection=std::make_unique<SelectionSession>(root,callbacks());selection->update_photos(library,false);}
    catch(const std::exception& e){message=wide(e.what());invalidate();return;}
    strip_offset=0;grid_offset=0;open_inputs({root},true);set_title();invalidate();
}
void Window::exit_selection() {
    if(!selection||!flush_records())return;
    const auto photo=selection->current_photo(); const auto path=photo?photo->path:current_path;
    selection.reset();recursive=previous_recursive;
    for(std::size_t i=0;i<library.size();++i)if(path_equal(library[i].path,path)){current_index=i;break;}
    select_current();set_title();invalidate();
}
void Window::mark(PhotoSelectionStatus status) {
    if(!state().can_mark(status))return;
    if(selection->mark(status)) {select_current();invalidate();}
}
void Window::set_filter(SelectionFilter filter) {
    if(!selection)return;selection->set_filter(filter);grid_offset=0;grid_focused=0;select_current();invalidate();
}
bool Window::flush_records() {
    // Callers must keep the current session alive on failure so its pending
    // decisions remain available for RetrySave instead of being discarded.
    bool okay=true;
    if(duplicates&&!duplicates->flush()){message=L"重复检查记录保存失败。请重试保存后再离开。\n"+wide(duplicates->save_error());okay=false;}
    if(selection&&!selection->flush()){message=L"选片记录保存失败。请重试保存后再离开。\n"+wide(selection->save_error());okay=false;}
    if(!okay)invalidate();return okay;
}

void Window::render_selection() {
    const auto c=selection->counts();const auto h=layout.header;fill(h,0x1A1A1A);
    const bool narrow=client.width<800,back_grid=selection->filter()==SelectionFilter::Picked&&!grid();
    const double export_width=108,exit_width=80,back_width=88;
    const double commands_width=export_width+exit_width+8+(back_grid?back_width+8:0);
    double command_x=client.width-14-commands_width;
    if(back_grid){command_button(Command::PickedGrid,L"返回网格",{command_x,8,back_width,28},true,false,L"BackGridButton");command_x+=back_width+8;}
    command_button(Command::Export,L"导出入选 "+std::to_wstring(c.picked),{command_x,8,export_width,28},enabled(Command::Export),false,L"ExportButton");
    command_button(Command::Selection,L"退出选片",{client.width-14-exit_width,8,exit_width,28},true,false,L"ExitSelectionButton");
    if(narrow)text(L"照片选片",{14,8,std::max(20.,client.width-commands_width-40),28});
    const double filter_y=narrow?42:8;
    const double filter_available=narrow?client.width-28:std::max(80.,client.width-commands_width-44);
    double x=14;
    auto filter=[&](Command cmd,std::wstring label,int count,SelectionFilter f){const double width=(filter_available-12)/4;command_button(cmd,label+L" "+std::to_wstring(count),{x,filter_y,width,28},!opening,selection->filter()==f);x+=width+4;};
    filter(Command::SelectionAll,L"全部",c.all,SelectionFilter::All);
    filter(Command::SelectionPending,L"待选",c.pending,SelectionFilter::Pending);
    filter(Command::SelectionPicked,L"入选",c.picked,SelectionFilter::Picked);
    filter(Command::SelectionSkipped,L"跳过",c.skipped,SelectionFilter::Skipped);
    const double status_y=narrow?76:42;
    std::wstring progress_text=L"已处理 "+std::to_wstring(c.reviewed())+L" / "+std::to_wstring(c.all)+L" · 入选 "+std::to_wstring(c.picked);
    if(selection->missing_picked_count())progress_text+=L" · "+std::to_wstring(selection->missing_picked_count())+L" 张入选文件缺失";
    if(opening)progress_text+=L" · 扫描中…";
    const bool failed=selection->save_state()==SaveState::Failed;
    text(progress_text,{17,status_y,std::max(0.,client.width-(failed?210:120)),22},0xB0B0B0,small_font.Get());
    std::wstring saved=selection->save_state()==SaveState::Saved?L"已保存":selection->save_state()==SaveState::Saving?L"保存中…":L"保存失败";
    text(saved,{client.width-(failed?168:80),status_y,66,22},failed?0xE6A0A0:0xB0B0B0,small_font.Get());
    if(failed)command_button(Command::RetrySave,L"重试",{client.width-86,status_y,72,22});
    auto f=layout.footer;fill(f,0x1A1A1A);
    if(grid())text(L"点击照片查看大图 · 移出入选后恢复为待选",{14,f.y+6,client.width-28,32},0xECECEC,nullptr,DWRITE_TEXT_ALIGNMENT_CENTER);
    else {
        const double buttons_width=std::min(420.,client.width-28),button_width=(buttons_width-16)/3;
        const double left=(client.width-buttons_width)/2;
        const auto status=current()?selection->status_of(current()->path):PhotoSelectionStatus::Pending;
        command_button(Command::Skip,status==PhotoSelectionStatus::Skipped?L"已跳过 X":L"跳过 X",{left,f.y+6,button_width,32},enabled(Command::Skip),false,L"SkipButton");
        command_button(Command::Pick,status==PhotoSelectionStatus::Picked?L"已入选 P":L"入选 P",{left+button_width+8,f.y+6,button_width,32},enabled(Command::Pick),false,L"PickButton");
        command_button(Command::Pending,L"恢复待选 U",{left+2*(button_width+8),f.y+6,button_width,32},enabled(Command::Pending),false,L"PendingButton");
        command_button(Command::AutoAdvance,selection->auto_advance()?L"☑ 标记后自动下一张":L"☐ 标记后自动下一张",{14,f.y+42,174,24},true,false,L"AutoAdvance");
        auto& node=hits.back().node;node.toggle=true;node.checked=selection->auto_advance();node.control_type=50002;
    }
    command_button(Command::Undo,L"撤销 Ctrl+Z",{client.width-120,f.y+42,106,24},enabled(Command::Undo),false,L"UndoButton");
}
void Window::render_grid() {
    auto area=layout.canvas;fill(area,0x191919); const auto& entries=selection->picked_photos();
    auto g=grid_layout(area.width,area.height,grid_offset,entries.size());
    grid_offset=std::clamp(grid_offset,0.,std::max(0.,g.extent-area.height));g=grid_layout(area.width,area.height,grid_offset,entries.size());
    dc->PushAxisAlignedClip(rect(area),D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    if(entries.empty()){text(L"还没有入选照片",{area.x+20,area.y+area.height/2-30,area.width-40,30},0xECECEC,title_font.Get(),DWRITE_TEXT_ALIGNMENT_CENTER);text(L"在待选中把喜欢的照片标记为入选，再来集中复核。",{area.x+20,area.y+area.height/2+4,area.width-40,30},0xB0B0B0,nullptr,DWRITE_TEXT_ALIGNMENT_CENTER);}
    for(std::size_t i=g.first;i<g.last;++i) {
        const auto entry=entries[i];RectD card{area.x+16+(i%g.columns)*(g.cell_width+12),area.y+16+(i/g.columns)*(g.cell_height+12)-grid_offset,g.cell_width,g.cell_height};
        fill(card,i==grid_focused?0x243950:0x222222,1,7);if(i==grid_focused)stroke(card,0x65A8F3,1,7,2);
        draw_thumbnail(entry,{card.x+6,card.y+6,card.width-12,card.height-70});
        if(selection->missing_paths().contains(entry.path.native()))text(L"文件缺失",{card.x+6,card.y+6,card.width-12,card.height-70},0xF0BB68,nullptr,DWRITE_TEXT_ALIGNMENT_CENTER);
        text(filename(entry.path),{card.x+8,card.y+card.height-60,card.width-16,22},0xECECEC,nullptr,DWRITE_TEXT_ALIGNMENT_CENTER);
        const int id=20000+static_cast<int>(i);
        AccessibleNode node{id,filename(entry.path),L"PickedPhoto"+std::to_wstring(i),{card.x,card.y,card.width,card.height-34},true,i==grid_focused};node.control_type=50007;
        hits.push_back({std::move(node),[this,i,path=entry.path]{grid_focused=i;selection->set_grid(false);selection->open_photo(path);select_current();}});
        button(30000+static_cast<int>(i),L"移出入选",{card.x+8,card.y+card.height-32,card.width-16,25},[this,path=entry.path]{selection->mark(PhotoSelectionStatus::Pending,path);invalidate();},!opening);
    }
    dc->PopAxisAlignedClip();
    if(g.extent>area.height) {const auto height=std::max(24.,area.height*area.height/g.extent);fill({area.x+area.width-6,area.y+grid_offset/g.extent*area.height,4,height},0x666666,1,2);}
}

DuplicateCallbacks Window::duplicate_callbacks() {return makeDuplicateCallbacks(*decoder);}
void Window::start_duplicates() {
    if(duplicates){exit_duplicates();return;}
    if(root.empty()){auto paths=choose_files(true);if(paths.empty())return;root=paths.front();}
    if(!flush_records())return;
    const auto* entry=current();before_duplicates=entry?entry->path:current_path;
    try {duplicates=std::make_unique<DuplicateSession>(root,callbacks());}catch(const std::exception& e){message=wide(e.what());invalidate();return;}
    duplicate_depth=0;group_offset=version_offset=0;show_search_box(false);player.pause();scan_duplicates_now();set_title();
}
void Window::scan_duplicates_now() {
    if(!duplicates)return;
    if(scanning){duplicate_stop.request_stop();message=L"正在取消检查…";invalidate();return;}
    duplicate_stop=std::stop_source{};const auto stop=duplicate_stop.get_token();const auto generation=++operation_generation;
    duplicates->set_busy(true);scanning=true;message=L"正在检查重复媒体…";
    auto box=mailbox;auto dec=decoder;auto cb=callbacks();auto directory=duplicates->root();invalidate();
    std::thread([box,dec,cb,directory,stop,generation] {
        try {
            auto files=makeDuplicateCallbacks(*dec);
            auto result=mv::scan_duplicates(directory,files,cb,[box,generation](const DuplicateProgress& p) {
                box->post([generation,p](Window& w){if(generation==w.operation_generation){w.message=wide(p.phase)+L" "+std::to_wstring(p.completed)+L" / "+std::to_wstring(p.total);w.invalidate();}});
            },stop);
            box->post([generation,result=std::move(result)](Window& w)mutable{if(generation!=w.operation_generation||!w.duplicates)return;w.scanning=false;w.duplicates->apply_scan_result(std::move(result));w.message=L"检查完成";if(auto* group=w.duplicates->selected_group()){const auto depth=w.duplicate_depth;w.select_duplicate(group->id);w.duplicate_depth=depth;}else{w.current_path.clear();w.bitmap.Reset();w.decoded={};w.player.stop();}w.invalidate();});
        } catch(const std::exception& e) {
            box->post([generation,error=wide(e.what())](Window& w){if(generation!=w.operation_generation||!w.duplicates)return;w.scanning=false;w.duplicates->set_busy(false);w.message=error;w.invalidate();});
        }
    }).detach();
}
void Window::select_duplicate(std::string id,std::optional<std::wstring> path) {
    if(!duplicates)return;duplicates->select_group(id);if(path)duplicates->select_file(*path);
    if(const auto* f=duplicates->selected_file())load_media(resolve_path(duplicates->root(),f->path));
    if(layout.compact_duplicates&&duplicate_depth==0)duplicate_depth=1;invalidate();
}
void Window::exit_duplicates() {
    if(!duplicates||!flush_records())return;
    duplicate_stop.request_stop();++operation_generation;scanning=false;
    duplicates.reset();message.clear();duplicate_depth=0;
    // The underlying selection session retains its filter, grid and logical
    // selection; duplicate preview paths must not become its return position.
    if(selection)select_current();else {if(current_index>=library.size())current_index=library.empty()?0:library.size()-1;for(std::size_t i=0;i<library.size();++i)if(path_equal(library[i].path,before_duplicates)){current_index=i;break;}select_current();}
    set_title();open_inputs({root},true);
}

void Window::render_duplicates() {
    const bool compact=layout.compact_duplicates;const auto h=layout.header;fill(h,0x1A1A1A);
    text(L"重复检查",{16,7,120,26},0xECECEC,title_font.Get());
    command_button(Command::DuplicateScan,scanning?L"取消检查":trashing?L"取消清理":L"重新检查",{client.width-196,8,92,28},!opening,true,L"DuplicateScanButton");
    command_button(Command::Duplicates,L"返回浏览",{client.width-96,8,84,28},!trashing,false,L"ExitDuplicateButton");
    const double fy=client.width<800?68:40;double x=12;
    const std::pair<Command,std::wstring> filters[]={{Command::DuplicateAll,L"全部"},{Command::DuplicateExact,L"完全重复"},{Command::DuplicateSimilar,L"疑似重复"},{Command::DuplicateIgnored,L"已忽略"}};
    for(int i=0;i<4;++i){const double width=std::min(104.,(client.width-42)/4);command_button(filters[i].first,filters[i].second,{x,fy,width,26},!scanning,static_cast<int>(duplicates->filter())==i);x+=width+6;}
    if(client.width<800)text(message,{16,37,client.width-32,25},0xB0B0B0,small_font.Get());
    else text(message,{x+4,fy,std::max(0.,client.width-x-16),26},0xB0B0B0,small_font.Get());
    auto area=layout.canvas;fill(area,0x191919);
    auto groups=duplicates->visible_groups();const auto* selected_group=duplicates->selected_group();const auto* selected_file=duplicates->selected_file();
    RectD group_area=compact?area:RectD{area.x,area.y,244,area.height};
    RectD detail=compact?area:RectD{area.x+244,area.y,area.width-244,area.height};
    if(!compact||duplicate_depth==0) {
        group_offset=std::clamp(group_offset,0.,std::max(0.,groups.size()*72.-group_area.height));
        dc->PushAxisAlignedClip(rect(group_area),D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        if(groups.empty())text(scanning?L"正在检查…":duplicates->has_completed()?L"此筛选下没有重复组":L"等待检查",inset(group_area,16),0xB0B0B0,nullptr,DWRITE_TEXT_ALIGNMENT_CENTER);
        for(std::size_t i=0;i<groups.size();++i){RectD r{group_area.x+8,group_area.y+8+i*72-group_offset,group_area.width-16,64};if(r.y+r.height<group_area.y||r.y>group_area.y+group_area.height)continue;const auto* group=groups[i];bool chosen=selected_group&&group->id==selected_group->id;fill(r,chosen?0x243950:0x222222,1,7);if(chosen)stroke(r,0x65A8F3,1,7,2);text(group->match==DuplicateMatch::Exact?L"完全重复":L"疑似重复",{r.x+10,r.y+6,r.width-20,24},chosen?0x65A8F3:0xECECEC);text(std::to_wstring(group->files.size())+L" 个版本 · "+fs::path(group->files.front().path).filename().wstring(),{r.x+10,r.y+31,r.width-20,23},0xB0B0B0,small_font.Get());AccessibleNode n{40000+static_cast<int>(i),L"重复组 "+std::to_wstring(i+1),L"DuplicateGroup"+std::to_wstring(i),r,!scanning,chosen};n.control_type=50007;hits.push_back({std::move(n),[this,id=group->id]{select_duplicate(id);}});}
        dc->PopAxisAlignedClip();
    }
    if(!compact||duplicate_depth>0) {
        RectD versions=detail,preview=detail;
        if(compact){command_button(Command::DuplicateBack,duplicate_depth==1?L"‹ 重复组":L"‹ 各个版本",{detail.x+12,detail.y+8,124,28},true,false,L"DuplicateBackButton");if(duplicate_depth==1)command_button(Command::DuplicatePreview,L"预览",{detail.x+detail.width-84,detail.y+8,72,28},selected_file!=nullptr,false,L"DuplicatePreviewButton");versions.y+=44;versions.height-=44;preview=versions;}
        else {const double version_height=std::min(240.,std::max(90.,detail.height*.45));preview.height=std::max(0.,detail.height-version_height);versions.y+=preview.height;versions.height=version_height;}
        if(!compact||duplicate_depth==2)render_canvas(preview);
        if((!compact||duplicate_depth==1)&&selected_group) {
            fill(versions,0x1A1A1A);version_offset=std::clamp(version_offset,0.,std::max(0.,selected_group->files.size()*74.-versions.height));
            dc->PushAxisAlignedClip(rect(versions),D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            for(std::size_t i=0;i<selected_group->files.size();++i){const auto file=selected_group->files[i];RectD r{versions.x+8,versions.y+6+i*74-version_offset,versions.width-16,66};if(r.y+r.height<versions.y||r.y>versions.y+versions.height)continue;bool chosen=selected_file&&file.path==selected_file->path;fill(r,chosen?0x243950:0x222222,1,7);if(chosen)stroke(r,0x65A8F3,1,7,2);MediaEntry entry{resolve_path(duplicates->root(),file.path),file.kind,file.path,file.stamp.length,file.stamp.modified_ticks};draw_thumbnail(entry,{r.x+4,r.y+4,58,58});const double text_width=std::max(20.,r.width-228);text(filename(entry.path),{r.x+70,r.y+3,text_width,22});text(size_text(file.stamp.length),{r.x+70,r.y+24,text_width,18},0xB0B0B0,small_font.Get());text(file.path,{r.x+70,r.y+42,text_width,19},0xB0B0B0,small_font.Get());AccessibleNode n{50000+static_cast<int>(i),file.path,L"DuplicateVersion"+std::to_wstring(i),{r.x,r.y,std::max(62.,r.width-150),r.height},!scanning,chosen};n.control_type=50007;hits.push_back({std::move(n),[this,id=selected_group->id,path=file.path]{select_duplicate(id,path);}});const bool removal=duplicates->is_removal(file.path);button(51000+static_cast<int>(i),removal?L"☑ 待清理":L"☐ 待清理",{r.x+r.width-146,r.y+7,134,23},[this,path=file.path]{if(!duplicates->set_removal(path,!duplicates->is_removal(path)))message=L"每组至少需要保留一个版本。";invalidate();},duplicates->can_review());hits.back().node.toggle=true;hits.back().node.checked=removal;hits.back().node.control_type=50002;button(52000+static_cast<int>(i),L"保留此版本",{r.x+r.width-146,r.y+35,134,23},[this,path=file.path]{duplicates->keep_only(path);invalidate();},duplicates->can_review());}
            dc->PopAxisAlignedClip();
        }
    }
    auto f=layout.footer;fill(f,0x1A1A1A);
    command_button(Command::DuplicateKeep,L"保留这份，勾选其余",{12,f.y+7,std::min(174.,client.width*.38),28},duplicates->can_review()&&selected_file);
    command_button(Command::DuplicateIgnore,duplicates->is_ignored()?L"取消忽略":L"忽略这组",{std::min(194.,client.width*.38+20),f.y+7,84,28},duplicates->can_review()&&selected_group);
    if(client.width>=640)command_button(Command::Reveal,L"在资源管理器中查看",{290,f.y+7,150,28},!current_path.empty());
    command_button(Command::DuplicateCleanup,L"移到回收站…",{client.width-132,f.y+7,120,28},duplicates->can_clean(),false,L"DuplicateCleanupButton");
    std::wstring status=std::to_wstring(groups.size())+L" 组 · 待清理 "+std::to_wstring(duplicates->pending_files().size())+L" 个";
    if(!duplicates->issues().empty())status+=L" · "+std::to_wstring(duplicates->issues().size())+L" 个文件未完成检查";
    text(status,{12,f.y+41,client.width-124,23},0xB0B0B0,small_font.Get());
    if(duplicates->save_state()==SaveState::Failed)command_button(Command::RetrySave,L"重试保存",{client.width-96,f.y+40,84,26});
    else if(!duplicates->issues().empty())button(70002,L"查看问题",{client.width-96,f.y+40,84,26},[this]{std::vector<std::wstring> lines;for(const auto& issue:duplicates->issues())lines.push_back(issue.path.wstring()+L"\r\n"+wide(issue.message));modal=true;showDetails(hwnd,L"重复检查问题",lines);modal=false;process_open_queue();});
}

void Window::clean_duplicates_now() {
    if(!duplicates||!duplicates->can_clean())return;
    auto pending=duplicates->pending_files();std::vector<std::wstring> lines;int picked{};
    std::set<std::wstring,PathLess> removals;for(const auto& f:pending){removals.insert(f.path);lines.push_back(f.path);if(selection&&selection->status_of(resolve_path(duplicates->root(),f.path))==PhotoSelectionStatus::Picked)++picked;}
    std::wstring warning=L"以下文件将移到回收站，可从回收站恢复。";if(picked)warning+=L" 其中 "+std::to_wstring(picked)+L" 个文件已入选。";
    modal=true;const bool decision=confirmFiles(hwnd,L"将所选重复文件移到回收站？",lines,warning);modal=false;
    if(!decision){process_open_queue();return;}
    duplicate_stop=std::stop_source{};const auto stop=duplicate_stop.get_token();const auto generation=++operation_generation;
    duplicates->set_busy(true);trashing=true;progress={true,false,false,L"正在清理重复文件",L"",0,pending.size()};position_edits();
    auto box=mailbox;auto dec=decoder;auto directory=duplicates->root();auto groups=duplicates->groups();
    std::thread([box,dec,directory,groups=std::move(groups),removals=std::move(removals),stop,generation] {
        try {
            auto result=mv::clean_duplicates(directory,groups,removals,makeDuplicateCallbacks(*dec),[box,generation](const DuplicateProgress& p){box->post([generation,p](Window& w){if(generation!=w.operation_generation)return;w.progress.completed=p.completed;w.progress.total=p.total;w.progress.detail=wide(p.phase);w.invalidate();});},stop);
            box->post([generation,result=std::move(result)](Window& w)mutable{if(generation!=w.operation_generation||!w.duplicates)return;w.trashing=false;w.duplicates->apply_cleanup_result(result);w.progress.done=true;w.progress.cancelled=result.cancelled;w.progress.title=result.cancelled?L"清理已取消":L"清理完成";w.progress.detail=L"已移到回收站 "+std::to_wstring(result.removed.size())+L" 个文件";for(const auto& issue:result.issues)w.progress.failures.push_back(issue.path.wstring()+L"："+wide(issue.message));std::erase_if(w.library,[&](const MediaEntry& e){const auto relative=relative_path(w.duplicates->root(),e.path);return relative&&result.removed.contains(*relative);});if(w.selection)w.selection->update_photos(w.library,true);if(auto* g=w.duplicates->selected_group())w.select_duplicate(g->id);else{w.current_path.clear();w.bitmap.Reset();w.decoded={};}w.invalidate();});
        }catch(const std::exception& e){box->post([generation,error=wide(e.what())](Window& w){if(generation!=w.operation_generation)return;w.trashing=false;if(w.duplicates)w.duplicates->set_busy(false);w.progress.done=true;w.progress.title=L"清理未完成";w.progress.detail=error;w.invalidate();});}
    }).detach();invalidate();
}

void Window::export_picked() {
    if(!selection||selection->picked_photos().empty())return;
    auto destination=choose_files(true);if(destination.empty())return;
    std::vector<fs::path> sources;for(const auto& p:selection->picked_photos())sources.push_back(p.path);
    const auto name=filename(selection->root());const auto target_directory=destination.front();
    export_stop=std::stop_source{};const auto stop=export_stop.get_token();const auto generation=++operation_generation;
    progress={true,false,false,L"导出入选原图",L"",0,sources.size()};position_edits();auto box=mailbox;
    std::thread([box,sources=std::move(sources),name,target_directory,stop,generation] {
        try {
            auto result=exportOriginals(sources,name,target_directory,stop,[box,generation](std::size_t n,std::size_t total){box->post([generation,n,total](Window& w){if(generation!=w.operation_generation)return;w.progress.completed=n;w.progress.total=total;w.invalidate();});});
            box->post([generation,result=std::move(result)](Window& w)mutable{if(generation!=w.operation_generation)return;w.progress.done=true;w.progress.cancelled=result.cancelled;w.progress.directory=result.directory;w.progress.title=result.cancelled?L"导出已取消":L"导出完成";w.progress.detail=L"已导出 "+std::to_wstring(result.copied.size())+L" 个原文件";for(const auto& f:result.failures)w.progress.failures.push_back(f.source.wstring()+L"："+f.message);w.invalidate();});
        }catch(const std::exception& e){box->post([generation,error=wide(e.what())](Window& w){if(generation!=w.operation_generation)return;w.progress.done=true;w.progress.title=L"导出未完成";w.progress.detail=error;w.invalidate();});}
    }).detach();invalidate();
}
void Window::render_progress() {
    fill({0,0,client.width,client.height},0,.58f);
    const double width=std::min(510.,client.width-24),height=std::min(320.,client.height-24);
    RectD panel{(client.width-width)/2,(client.height-height)/2,width,height};fill(panel,0x252525,1,10);stroke(panel,0xFFFFFF,.25f,10);
    text(progress.title,{panel.x+22,panel.y+16,panel.width-44,34},0xECECEC,title_font.Get());
    fill({panel.x+22,panel.y+64,panel.width-44,12},0x444444,1,4);
    const double fraction=progress.total?std::min(1.,static_cast<double>(progress.completed)/progress.total):0;
    fill({panel.x+22,panel.y+64,(panel.width-44)*fraction,12},0x65A8F3,1,4);
    text(std::to_wstring(progress.completed)+L" / "+std::to_wstring(progress.total),{panel.x+22,panel.y+82,panel.width-44,24},0xB0B0B0);
    text(progress.detail,{panel.x+22,panel.y+110,panel.width-44,30});
    double y=panel.y+145;for(const auto& failure:progress.failures){if(y>panel.y+panel.height-70)break;text(failure,{panel.x+22,y,panel.width-44,20},0xE6A0A0,small_font.Get());y+=22;}
    if(!progress.done)command_button(Command::ProgressCancel,L"取消",{panel.x+panel.width-110,panel.y+panel.height-50,88,28});
    else {if(!progress.directory.empty())command_button(Command::ProgressReveal,L"显示导出文件夹",{panel.x+22,panel.y+panel.height-50,136,28});if(!progress.failures.empty())button(70001,L"查看全部问题",{panel.x+(progress.directory.empty()?22:166),panel.y+panel.height-50,112,28},[this]{modal=true;showDetails(hwnd,L"操作中遇到的问题",progress.failures);modal=false;});command_button(Command::ProgressDone,L"完成",{panel.x+panel.width-110,panel.y+panel.height-50,88,28});}
    std::erase_if(hits,[](const Hit& h){return h.node.id!=70001&&(h.node.id<static_cast<int>(Command::ProgressCancel)||h.node.id>static_cast<int>(Command::ProgressReveal));});
}

void Window::trash_current() {
    if(current_path.empty()||trashing||duplicates)return;
    const auto path=current_path;modal=true;
    const bool answer=confirmFiles(hwnd,L"将文件移到回收站？",{path.wstring()},L"文件可从回收站恢复。");modal=false;
    if(!answer){process_open_queue();return;}
    player.stop();trashing=true;auto box=mailbox;
    std::thread([box,path] {try{trashFile(path);box->post([path](Window& w){w.trashing=false;std::erase_if(w.library,[&](const auto& entry){return path_equal(entry.path,path);});if(w.selection)w.selection->update_photos(w.library,true);if(w.current_index>=w.library.size())w.current_index=w.library.empty()?0:w.library.size()-1;w.select_current();w.process_open_queue();});}catch(const std::exception& e){box->post([error=wide(e.what())](Window& w){w.trashing=false;w.message=error;w.select_current(true,true);w.invalidate();});}}).detach();invalidate();
}

void Window::search_changed() {
    if(ime_composing)return;
    search_stop.request_stop();search_query=control_text(search_edit);search_matches.clear();search_position=-1;queued_search_direction=0;++search_generation;
    KillTimer(hwnd,timer_search);SetTimer(hwnd,timer_search,150,nullptr);invalidate();
}
void Window::start_search() {
    KillTimer(hwnd,timer_search);search_stop.request_stop();search_stop=std::stop_source{};const auto stop=search_stop.get_token();const auto generation=++search_generation;auto entries=visible();const auto query=search_query;
    if(!show_search||duplicates){search_busy=false;search_matches.clear();search_position=-1;queued_search_direction=0;return;}
    if(query.empty()){search_matches.clear();search_position=-1;search_busy=false;invalidate();return;}
    search_busy=true;auto box=mailbox;
    std::thread([box,generation,entries=std::move(entries),query,stop] {
        try {
        auto matches=search_media(entries,query,stop);std::vector<fs::path> paths;for(auto& entry:matches)paths.push_back(std::move(entry.path));if(stop.stop_requested())return;
        box->post([generation,paths=std::move(paths)](Window& w)mutable{if(generation!=w.search_generation||!w.show_search||w.duplicates)return;w.search_busy=false;w.search_matches=std::move(paths);w.search_position=-1;for(std::size_t i=0;i<w.search_matches.size();++i)if(path_equal(w.search_matches[i],w.current_path)){w.search_position=static_cast<int>(i);break;}if(w.queued_search_direction){const int d=w.queued_search_direction;w.queued_search_direction=0;w.navigate_search(d);}w.invalidate();});
        }catch(const Cancelled&){}catch(const std::exception& e){box->post([generation,error=wide(e.what())](Window& w){if(generation!=w.search_generation)return;w.search_busy=false;w.message=L"查找失败："+error;w.invalidate();});}
    }).detach();invalidate();
}
void Window::navigate_search(int delta) {
    if(search_busy){queued_search_direction=delta;return;}
    if(search_matches.empty())return;
    search_position=search_position<0?(delta>0?0:static_cast<int>(search_matches.size())-1):(search_position+delta+static_cast<int>(search_matches.size()))%static_cast<int>(search_matches.size());
    const auto path=search_matches[search_position];
    if(selection){selection->set_grid(false);selection->open_photo(path);}else for(std::size_t i=0;i<library.size();++i)if(path_equal(library[i].path,path)){current_index=i;break;}
    select_current();invalidate();
}
void Window::show_search_box(bool show) {
    show_search=show;position_edits();if(show){SetFocus(search_edit);SendMessageW(search_edit,EM_SETSEL,0,-1);start_search();}else{KillTimer(hwnd,timer_search);search_stop.request_stop();++search_generation;search_busy=false;search_matches.clear();search_position=-1;queued_search_direction=0;SetFocus(hwnd);}
    invalidate();
}
void Window::toggle_info() {show_info=!show_info;update_info();position_edits();if(!show_info&&GetFocus()==info_edit)SetFocus(hwnd);invalidate();}

void Window::render_overlays() {
    auto bounds=media_bounds();if(bounds.width<=0||bounds.height<=0)return;
    if(show_search&&!progress.visible){const double width=std::min(560.,bounds.width-24);RectD panel{bounds.x+(bounds.width-width)/2,bounds.y+12,width,40};fill(panel,0x252525,.95f,10);stroke(panel,0xFFFFFF,.25f,10);const double x=panel.x+panel.width-140;std::wstring count=search_busy?L"…":search_query.empty()?L"":search_matches.empty()?L"0 个":std::to_wstring(std::max(0,search_position+1))+L"/"+std::to_wstring(search_matches.size());text(count,{x-48,panel.y+6,48,28},0xB0B0B0,small_font.Get(),DWRITE_TEXT_ALIGNMENT_CENTER);command_button(Command::SearchPrevious,L"↑",{x,panel.y+6,36,28},!search_matches.empty(),false,L"SearchPreviousButton");command_button(Command::SearchNext,L"↓",{x+42,panel.y+6,36,28},!search_matches.empty(),false,L"SearchNextButton");command_button(Command::SearchClose,L"×",{x+92,panel.y+6,36,28},true,false,L"SearchCloseButton");}
    if(show_info&&!grid()&&!progress.visible){const double width=std::min(320.,std::max(100.,bounds.width-24));const double y=bounds.y+(show_search?64:12);const double height=std::min(360.,std::max(60.,bounds.height-(show_search?76:24)));RectD panel{bounds.x+bounds.width-width-12,y,width,height};fill(panel,0x252525,.94f,10);stroke(panel,0xFFFFFF,.25f,10);text(L"文件信息",{panel.x+12,panel.y+6,panel.width-56,26});command_button(Command::InfoClose,L"×",{panel.x+panel.width-38,panel.y+6,28,26},true,false,L"InfoCloseButton");}
    const auto playback=player.snapshot();
    if(is_video()&&!grid()&&!progress.visible&&(!playback.playing||seeking||Clock::now()-last_interaction<std::chrono::seconds(2))) {
        RectD panel{bounds.x+8,bounds.y+bounds.height-52,bounds.width-16,44};fill(panel,0x252525,.95f,10);stroke(panel,0xFFFFFF,.25f,10);
        command_button(Command::VideoPlay,playback.playing?L"Ⅱ":L"▶",{panel.x+8,panel.y+7,36,30},playback.ready,false,L"VideoPlayButton");
        const double right_width=panel.width>=540?220:152;
        timeline={panel.x+56,panel.y+7,std::max(20.,panel.width-68-right_width),30};fill({timeline.x,timeline.y+13,timeline.width,4},0x777777,1,2);
        const double ratio=playback.duration>0?std::clamp((seeking?seek_target:playback.position)/playback.duration,0.,1.):0;
        fill({timeline.x,timeline.y+13,timeline.width*ratio,4},0x65A8F3,1,2);fill({timeline.x+timeline.width*ratio-5,timeline.y+10,10,10},0xECECEC,1,5);
        AccessibleNode seek_node{60001,L"播放进度",L"Timeline",timeline,playback.ready};seek_node.control_type=50015;seek_node.range=true;seek_node.value=seeking?seek_target:playback.position;seek_node.maximum=playback.duration;seek_node.small_change=1;seek_node.large_change=10;hits.push_back({std::move(seek_node),[] {}});
        text(time_text(seeking?seek_target:playback.position)+L" / "+time_text(playback.duration),{timeline.x+timeline.width+10,panel.y+8,102,28},0xECECEC,small_font.Get(),DWRITE_TEXT_ALIGNMENT_CENTER);
        command_button(Command::VideoMute,playback.muted?L"静音":L"声音",{panel.x+panel.width-(panel.width>=540?114:48),panel.y+7,42,30},true,false,L"VideoMuteButton");
        if(panel.width>=540){volume_track={panel.x+panel.width-64,panel.y+7,52,30};fill({volume_track.x,volume_track.y+13,volume_track.width,4},0x777777,1,2);fill({volume_track.x,volume_track.y+13,volume_track.width*playback.volume,4},0x65A8F3,1,2);AccessibleNode volume_node{60002,L"音量",L"VolumeSlider",volume_track,true};volume_node.control_type=50015;volume_node.range=true;volume_node.value=playback.volume;hits.push_back({std::move(volume_node),[] {}});}else volume_track={};
    } else {timeline={};volume_track={};}
    if(!message.empty()&&!duplicates&&!progress.visible){const double y=std::max(bounds.y+4,bounds.y+bounds.height-38);fill({bounds.x+70,y,std::max(0.,bounds.width-140),28},0x252525,.95f,6);text(message,{bounds.x+78,y,std::max(0.,bounds.width-156),28},0xD6C18A,small_font.Get(),DWRITE_TEXT_ALIGNMENT_CENTER);}
}

bool Window::enabled(Command command) const {
    if(progress.visible)return command==Command::ProgressCancel||command==Command::ProgressDone||command==Command::ProgressReveal;
    const bool blocked=opening||trashing||modal;
    switch(command) {
    case Command::Pick:return state().can_mark(PhotoSelectionStatus::Picked);
    case Command::Skip:return state().can_mark(PhotoSelectionStatus::Skipped);
    case Command::Pending:return state().can_mark(PhotoSelectionStatus::Pending);
    case Command::Previous:case Command::Next:{if(blocked||grid()||text_editing())return false;const bool next=command==Command::Next;if(duplicates){const auto* group=duplicates->selected_group();const auto* file=duplicates->selected_file();if(!group||!file||duplicates->busy())return false;auto index=std::find_if(group->files.begin(),group->files.end(),[&](const auto& item){return item.path==file->path;})-group->files.begin();return next?index+1<static_cast<std::ptrdiff_t>(group->files.size()):index>0;}const auto& entries=visible();auto index=std::find_if(entries.begin(),entries.end(),[&](const auto& e){return path_equal(e.path,current_path);})-entries.begin();return index<static_cast<std::ptrdiff_t>(entries.size())&&(next?index+1<static_cast<std::ptrdiff_t>(entries.size()):index>0);}
    case Command::Trash:return !blocked&&!current_path.empty()&&!duplicates&&!text_editing();
    case Command::Copy: return text_editing()||!current_path.empty();
    case Command::CopyFile:return !current_path.empty()&&!blocked;
    case Command::Cut:case Command::Paste:case Command::SelectAll:return text_editing();
    case Command::Undo:return text_editing()||(selection&&!duplicates&&selection->can_undo()&&!blocked);
    case Command::Redo:return text_editing()||(selection&&!duplicates&&selection->can_redo()&&!blocked);
    case Command::Export:return selection&&!selection->picked_photos().empty()&&!blocked;
    case Command::PickedGrid:return selection&&!duplicates&&!blocked;
    case Command::Selection:return (selection||!root.empty())&&!duplicates&&!blocked;
    case Command::Duplicates:return duplicates||(!root.empty()&&!blocked);
    case Command::Recursive:return !selection&&!duplicates&&!blocked;
    case Command::Search:return !duplicates&&!visible().empty();
    case Command::Information:return (!current_path.empty()&&!grid())||show_info;
    case Command::ZoomIn:case Command::ZoomOut:case Command::Fit:case Command::RotateLeft:case Command::RotateRight:case Command::MirrorHorizontal:case Command::MirrorVertical:case Command::ResetTransform:return decoded.frame&&geometry.has_image()&&!grid()&&!blocked;
    case Command::Actual:return decoded.frame&&geometry.has_image()&&!grid()&&!blocked&&decoded.metadata.full_source_quality;
    case Command::Reload:return !current_path.empty()&&!blocked;
    case Command::Refresh:return !root.empty()&&!blocked;
    case Command::DuplicateKeep:case Command::DuplicateIgnore:return duplicates&&duplicates->can_review();
    case Command::DuplicateCleanup:return duplicates&&duplicates->can_clean();
    default:return !modal;
    }
}
void Window::execute(Command command) {
    if(!enabled(command))return;
    last_interaction=Clock::now();
    switch(command) {
    case Command::Open:{auto p=choose_files(false);if(!p.empty())open_inputs(std::move(p));break;}
    case Command::OpenFolder:{auto p=choose_files(true);if(!p.empty())open_inputs(std::move(p));break;}
    case Command::Reload:select_current(true,true);break;
    case Command::Refresh:open_inputs({root},true);break;
    case Command::Duplicates:start_duplicates();break;
    case Command::Trash:trash_current();break;
    case Command::Close:close();break;
    case Command::Undo:if(text_editing())SendMessageW(edit_target(),EM_UNDO,0,0);else if(selection){selection->undo();select_current();}break;
    case Command::Redo:if(text_editing())SendMessageW(edit_target(),EM_REDO,0,0);else if(selection){selection->redo();select_current();}break;
    case Command::Cut:SendMessageW(edit_target(),WM_CUT,0,0);break;
    case Command::Copy:if(text_editing())SendMessageW(edit_target(),WM_COPY,0,0);else try{copyToClipboard(hwnd,current_path);}catch(const std::exception&e){message=wide(e.what());}break;
    case Command::CopyFile:try{copyToClipboard(hwnd,current_path);}catch(const std::exception&e){message=wide(e.what());}break;
    case Command::Paste:SendMessageW(edit_target(),WM_PASTE,0,0);break;
    case Command::SelectAll:SendMessageW(edit_target(),EM_SETSEL,0,-1);break;
    case Command::Previous:move(-1);break;case Command::Next:move(1);break;
    case Command::Search:show_search_box(true);break;
    case Command::Information:toggle_info();break;
    case Command::ZoomIn:geometry.zoom(1.25,{geometry.viewport_size.width/2,geometry.viewport_size.height/2});upgrade_original();break;
    case Command::ZoomOut:geometry.zoom(.8,{geometry.viewport_size.width/2,geometry.viewport_size.height/2});break;
    case Command::Fit:geometry.fit();break;
    case Command::Actual:geometry.actual_size();upgrade_original(true);break;
    case Command::RotateLeft:geometry.rotate(false);break;case Command::RotateRight:geometry.rotate(true);break;
    case Command::MirrorHorizontal:geometry.mirror(true);break;case Command::MirrorVertical:geometry.mirror(false);break;
    case Command::ResetTransform:geometry.reset_orientation();break;
    case Command::Recursive:recursive=!recursive;if(!root.empty())open_inputs({root},true);break;
    case Command::SortName:case Command::SortNameDescending:case Command::SortNewest:case Command::SortOldest:{sort=static_cast<LibrarySort>(static_cast<int>(command)-static_cast<int>(Command::SortName));auto path=current_path;library=sort_media(std::move(library),sort);if(selection)selection->update_photos(library,true);else for(std::size_t i=0;i<library.size();++i)if(path_equal(library[i].path,path)){current_index=i;break;}break;}
    case Command::Thumbnails:show_thumbnails=!show_thumbnails;break;
    case Command::Selection:start_selection();break;
    case Command::Pick:mark(PhotoSelectionStatus::Picked);break;case Command::Skip:mark(PhotoSelectionStatus::Skipped);break;case Command::Pending:mark(PhotoSelectionStatus::Pending);break;
    case Command::PickedGrid:selection->set_filter(SelectionFilter::Picked);selection->set_grid(true);select_current();break;
    case Command::Export:export_picked();break;case Command::AutoAdvance:if(selection)selection->set_auto_advance(!selection->auto_advance());break;
    case Command::Fullscreen:toggle_fullscreen();break;case Command::Minimize:ShowWindow(hwnd,SW_MINIMIZE);break;
    case Command::About:modal=true;showAbout(hwnd,MEDIAVIEW_VERSION);modal=false;process_open_queue();break;
    case Command::RetrySave:if(selection)selection->retry_save();if(duplicates)duplicates->retry_save();open_queue_waiting_for_save=false;message=L"正在重试保存…";break;
    case Command::RetryMedia:load_media(current_path,true,true);break;
    case Command::InstallCodec:if(media_error&&!media_error->help_url.empty())ShellExecuteW(hwnd,L"open",media_error->help_url.c_str(),nullptr,nullptr,SW_SHOWNORMAL);break;
    case Command::SearchPrevious:navigate_search(-1);break;case Command::SearchNext:navigate_search(1);break;case Command::SearchClose:show_search_box(false);break;
    case Command::InfoClose:if(show_info)toggle_info();break;
    case Command::SelectionAll:set_filter(SelectionFilter::All);break;case Command::SelectionPending:set_filter(SelectionFilter::Pending);break;case Command::SelectionPicked:set_filter(SelectionFilter::Picked);break;case Command::SelectionSkipped:set_filter(SelectionFilter::Skipped);break;
    case Command::DuplicateAll:case Command::DuplicateExact:case Command::DuplicateSimilar:case Command::DuplicateIgnored:if(duplicates){duplicates->set_filter(static_cast<DuplicateFilter>(static_cast<int>(command)-static_cast<int>(Command::DuplicateAll)));group_offset=0;duplicate_depth=0;}break;
    case Command::DuplicateScan:if(trashing)duplicate_stop.request_stop();else scan_duplicates_now();break;
    case Command::DuplicateKeep:if(duplicates&&duplicates->selected_file())duplicates->keep_only(duplicates->selected_file()->path);break;
    case Command::DuplicateIgnore:if(duplicates)duplicates->toggle_ignored();break;
    case Command::DuplicateCleanup:clean_duplicates_now();break;
    case Command::DuplicateBack:duplicate_depth=std::max(0,duplicate_depth-1);break;
    case Command::DuplicatePreview:if(duplicates&&duplicates->selected_file()){duplicate_depth=2;set_media_visibility();}break;
    case Command::Reveal:if(!current_path.empty())reveal(current_path);break;
    case Command::VideoPlay:player.toggle();break;case Command::VideoMute:player.set_muted(!player.snapshot().muted);break;
    case Command::ProgressCancel:export_stop.request_stop();duplicate_stop.request_stop();progress.detail=L"正在取消，已完成的文件会保留。";break;
    case Command::ProgressDone:progress.visible=false;position_edits();process_open_queue();break;
    case Command::ProgressReveal:if(!progress.directory.empty())reveal(progress.directory);break;
    }
    invalidate();
}

void Window::build_menu() {
    main_menu=CreateMenu();
    menu_background=CreateSolidBrush(RGB(32,32,32));MENUINFO info{sizeof(info)};info.fMask=MIM_BACKGROUND;info.hbrBack=menu_background;SetMenuInfo(main_menu,&info);
    auto make_label=[this](const wchar_t* label,bool top){auto value=std::make_unique<MenuLabel>();value->text=label;value->top=top;auto* result=value.get();menu_labels.push_back(std::move(value));return result;};
    auto menu=[this,&make_label,&info](const wchar_t* label){HMENU m=CreatePopupMenu();SetMenuInfo(m,&info);MENUITEMINFOW item{sizeof(item)};item.fMask=MIIM_FTYPE|MIIM_SUBMENU|MIIM_STRING|MIIM_DATA;item.fType=MFT_OWNERDRAW;item.hSubMenu=m;item.dwTypeData=const_cast<LPWSTR>(label);item.dwItemData=reinterpret_cast<ULONG_PTR>(make_label(label,true));InsertMenuItemW(main_menu,static_cast<UINT>(GetMenuItemCount(main_menu)),TRUE,&item);return m;};
    auto add=[&make_label](HMENU m,Command c,const wchar_t* label){MENUITEMINFOW item{sizeof(item)};item.fMask=MIIM_FTYPE|MIIM_ID|MIIM_STRING|MIIM_DATA;item.fType=MFT_OWNERDRAW;item.wID=static_cast<UINT>(c);item.dwTypeData=const_cast<LPWSTR>(label);item.dwItemData=reinterpret_cast<ULONG_PTR>(make_label(label,false));InsertMenuItemW(m,static_cast<UINT>(GetMenuItemCount(m)),TRUE,&item);};
    auto sep=[](HMENU m){AppendMenuW(m,MF_SEPARATOR,0,nullptr);};
    auto submenu=[&make_label,&info](HMENU parent,const wchar_t* label){HMENU m=CreatePopupMenu();SetMenuInfo(m,&info);MENUITEMINFOW item{sizeof(item)};item.fMask=MIIM_FTYPE|MIIM_SUBMENU|MIIM_STRING|MIIM_DATA;item.fType=MFT_OWNERDRAW;item.hSubMenu=m;item.dwTypeData=const_cast<LPWSTR>(label);item.dwItemData=reinterpret_cast<ULONG_PTR>(make_label(label,false));InsertMenuItemW(parent,static_cast<UINT>(GetMenuItemCount(parent)),TRUE,&item);return m;};
    auto file=menu(L"文件(&F)");add(file,Command::Open,L"打开…\tCtrl+O");add(file,Command::OpenFolder,L"打开文件夹…\tCtrl+Shift+O");sep(file);add(file,Command::Reload,L"重新载入文件\tCtrl+R");add(file,Command::Refresh,L"刷新文件夹\tCtrl+Shift+R");add(file,Command::Duplicates,L"检查重复照片与视频…");sep(file);add(file,Command::Trash,L"删除（移到回收站）\tDelete");sep(file);add(file,Command::Close,L"关闭窗口\tCtrl+W");
    auto edit=menu(L"编辑(&E)");add(edit,Command::Undo,L"撤销\tCtrl+Z");add(edit,Command::Redo,L"重做\tCtrl+Shift+Z");sep(edit);add(edit,Command::Cut,L"剪切\tCtrl+X");add(edit,Command::Copy,L"复制\tCtrl+C");add(edit,Command::Paste,L"粘贴\tCtrl+V");add(edit,Command::SelectAll,L"全选\tCtrl+A");
    auto view=menu(L"查看(&V)");add(view,Command::Previous,L"上一项\t←");add(view,Command::Next,L"下一项\t→");sep(view);add(view,Command::Search,L"查找文件…\tCtrl+F");add(view,Command::Information,L"文件信息\tCtrl+I");sep(view);add(view,Command::ZoomIn,L"放大\tCtrl++");add(view,Command::ZoomOut,L"缩小\tCtrl+-");add(view,Command::Fit,L"适合窗口\tCtrl+0");add(view,Command::Actual,L"原始尺寸\tCtrl+1");auto orientation_menu=submenu(view,L"图片方向");add(orientation_menu,Command::RotateLeft,L"向左旋转 90°\tCtrl+[");add(orientation_menu,Command::RotateRight,L"向右旋转 90°\tCtrl+]");sep(orientation_menu);add(orientation_menu,Command::MirrorHorizontal,L"水平镜像");add(orientation_menu,Command::MirrorVertical,L"垂直镜像");add(orientation_menu,Command::ResetTransform,L"恢复方向");sep(view);add(view,Command::Recursive,L"包含子文件夹");auto sort_menu=submenu(view,L"排序");add(sort_menu,Command::SortName,L"名称：升序");add(sort_menu,Command::SortNameDescending,L"名称：降序");add(sort_menu,Command::SortNewest,L"修改时间：从新到旧");add(sort_menu,Command::SortOldest,L"修改时间：从旧到新");sep(view);add(view,Command::Thumbnails,L"显示缩略条");
    auto pick=menu(L"选片(&P)");add(pick,Command::Selection,L"开始选片\tCtrl+Shift+P");sep(pick);add(pick,Command::Pick,L"入选\tP");add(pick,Command::Skip,L"跳过（保留原文件）\tX");add(pick,Command::Pending,L"恢复待选\tU");add(pick,Command::PickedGrid,L"查看入选");sep(pick);add(pick,Command::Export,L"导出入选原图…\tCtrl+Shift+E");
    auto window=menu(L"窗口(&W)");add(window,Command::Fullscreen,L"切换全屏\tF11");add(window,Command::Minimize,L"最小化");sep(window);add(window,Command::About,L"关于 MediaView");
    SetMenu(hwnd,main_menu);
}
void Window::update_menu(HMENU menu) {
    const int count=GetMenuItemCount(menu);
    for(int i=0;i<count;++i){const UINT id=GetMenuItemID(menu,i);if(id==static_cast<UINT>(-1)||id==0)continue;const auto cmd=static_cast<Command>(id);EnableMenuItem(menu,id,MF_BYCOMMAND|(enabled(cmd)?MF_ENABLED:MF_GRAYED));bool check=cmd==Command::Recursive?recursive:cmd==Command::Thumbnails?show_thumbnails:cmd==Command::Information?show_info:cmd==Command::Search?show_search:cmd==Command::Fullscreen?fullscreen:cmd==Command::PickedGrid?grid():cmd==Command::Selection?selection!=nullptr:cmd>=Command::SortName&&cmd<=Command::SortOldest?static_cast<int>(sort)==static_cast<int>(cmd)-static_cast<int>(Command::SortName):false;CheckMenuItem(menu,id,MF_BYCOMMAND|(check?MF_CHECKED:MF_UNCHECKED));}
}
void Window::context_menu(POINT point) {
    cancel_pointer();HMENU menu=CreatePopupMenu();MENUINFO menu_info{sizeof(menu_info)};menu_info.fMask=MIM_BACKGROUND;menu_info.hbrBack=menu_background;SetMenuInfo(menu,&menu_info);
    const auto label_start=menu_labels.size();
    auto add=[&](Command command,const wchar_t* title){auto label=std::make_unique<MenuLabel>();label->text=title;MENUITEMINFOW item{sizeof(item)};item.fMask=MIIM_FTYPE|MIIM_ID|MIIM_STRING|MIIM_DATA|MIIM_STATE;item.fType=MFT_OWNERDRAW;item.wID=static_cast<UINT>(command);item.dwTypeData=const_cast<LPWSTR>(title);item.dwItemData=reinterpret_cast<ULONG_PTR>(label.get());item.fState=enabled(command)?MFS_ENABLED:MFS_DISABLED;menu_labels.push_back(std::move(label));InsertMenuItemW(menu,static_cast<UINT>(GetMenuItemCount(menu)),TRUE,&item);};
    auto separator=[&]{AppendMenuW(menu,MF_SEPARATOR,0,nullptr);};
    add(Command::Pick,L"入选");add(Command::Skip,L"跳过（保留原文件）");add(Command::Pending,L"恢复待选");separator();
    add(Command::CopyFile,L"复制原文件");add(Command::Trash,L"删除（移到回收站）");separator();
    add(Command::Fit,L"适合窗口");add(Command::Actual,L"原始尺寸");add(Command::RotateLeft,L"向左旋转 90°");add(Command::RotateRight,L"向右旋转 90°");add(Command::MirrorHorizontal,L"水平镜像");add(Command::MirrorVertical,L"垂直镜像");add(Command::ResetTransform,L"恢复方向");separator();
    add(Command::Information,L"文件信息");add(Command::Reload,L"重新载入文件");add(Command::Refresh,L"刷新文件夹");separator();add(Command::Open,L"打开…");add(Command::OpenFolder,L"打开文件夹…");
    const auto id=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,point.x,point.y,0,hwnd,nullptr);DestroyMenu(menu);menu_labels.resize(label_start);
    if(id)execute(static_cast<Command>(id));
}
std::vector<fs::path> Window::choose_files(bool folder) {
    cancel_pointer();modal=true;std::vector<fs::path> result;ComPtr<IFileOpenDialog> dialog;
    if(SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&dialog)))) {
        DWORD options{};dialog->GetOptions(&options);dialog->SetOptions(options|FOS_FORCEFILESYSTEM|FOS_PATHMUSTEXIST|(folder?FOS_PICKFOLDERS:FOS_ALLOWMULTISELECT|FOS_FILEMUSTEXIST));dialog->SetTitle(folder?L"选择文件夹":L"打开图片或视频");
        if(!folder){COMDLG_FILTERSPEC filters[]={{L"图片和视频",L"*.jpg;*.jpeg;*.jpe;*.png;*.gif;*.bmp;*.dib;*.ico;*.tif;*.tiff;*.webp;*.heic;*.heif;*.dng;*.cr2;*.cr3;*.crw;*.nef;*.nrw;*.arw;*.srf;*.sr2;*.raf;*.rw2;*.orf;*.ori;*.pef;*.ptx;*.rwl;*.raw;*.3fr;*.fff;*.iiq;*.kdc;*.dcr;*.mos;*.mrw;*.erf;*.srw;*.x3f;*.mp4;*.mov;*.m4v"},{L"所有文件",L"*.*"}};dialog->SetFileTypes(2,filters);}
        if(SUCCEEDED(dialog->Show(hwnd))){ComPtr<IShellItemArray> items;if(SUCCEEDED(dialog->GetResults(&items))){DWORD count{};items->GetCount(&count);for(DWORD i=0;i<count;++i){ComPtr<IShellItem> item;PWSTR path{};if(SUCCEEDED(items->GetItemAt(i,&item))&&SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH,&path))){result.emplace_back(path);CoTaskMemFree(path);}}}}
    }
    modal=false;return result;
}

void Window::toggle_fullscreen() {
    cancel_pointer();
    if(!fullscreen){normal_style=GetWindowLongPtrW(hwnd,GWL_STYLE);GetWindowPlacement(hwnd,&normal_placement);MONITORINFO monitor{sizeof(monitor)};GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&monitor);SetWindowLongPtrW(hwnd,GWL_STYLE,normal_style&~WS_OVERLAPPEDWINDOW);SetMenu(hwnd,nullptr);SetWindowPos(hwnd,HWND_TOP,monitor.rcMonitor.left,monitor.rcMonitor.top,monitor.rcMonitor.right-monitor.rcMonitor.left,monitor.rcMonitor.bottom-monitor.rcMonitor.top,SWP_FRAMECHANGED);fullscreen=true;}
    else {SetWindowLongPtrW(hwnd,GWL_STYLE,normal_style);SetMenu(hwnd,main_menu);SetWindowPlacement(hwnd,&normal_placement);SetWindowPos(hwnd,nullptr,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_FRAMECHANGED);fullscreen=false;}
    resize_graphics();
}
void Window::restore_window() {
    try {const auto saved=records->loadNamed(L"window.json");if(!saved)return;const auto& j=*saved;
        if(j.is_array()&&j.size()==4&&std::all_of(j.begin(),j.end(),[](const Json& n){return n.is_number()&&std::isfinite(n.get<double>());})) {
            const double scale=dpi/96.;const int width=static_cast<int>(std::max(436.,j[2].get<double>())*scale),height=static_cast<int>(std::max(354.,j[3].get<double>())*scale);
            RECT r{static_cast<LONG>(j[0].get<double>()*scale),static_cast<LONG>(j[1].get<double>()*scale),0,0};r.right=r.left+width;r.bottom=r.top+height;
            MONITORINFO monitor{sizeof(monitor)};GetMonitorInfoW(MonitorFromRect(&r,MONITOR_DEFAULTTONEAREST),&monitor);
            SetWindowPos(hwnd,nullptr,std::clamp(r.left,monitor.rcWork.left,monitor.rcWork.right-100),std::clamp(r.top,monitor.rcWork.top,monitor.rcWork.bottom-100),width,height,SWP_NOZORDER|SWP_NOACTIVATE);return;
        }
        auto number=[&](const char* first,const char* second,double fallback){if(j.contains(first)&&j[first].is_number())return j[first].get<double>();if(j.contains(second)&&j[second].is_number())return j[second].get<double>();return fallback;};
        const int width=static_cast<int>(std::max(436.,number("Width","width",1116))),height=static_cast<int>(std::max(354.,number("Height","height",822)));
        const int left=static_cast<int>(number("Left","left",100)),top=static_cast<int>(number("Top","top",100));
        RECT r{left,top,left+width,top+height};const auto monitor=MonitorFromRect(&r,MONITOR_DEFAULTTONULL);if(monitor)SetWindowPos(hwnd,nullptr,left,top,width,height,SWP_NOZORDER|SWP_NOACTIVATE);
        if(j.contains("recursive")&&j["recursive"].is_boolean())recursive=j["recursive"].get<bool>();if(j.contains("thumbnails")&&j["thumbnails"].is_boolean())show_thumbnails=j["thumbnails"].get<bool>();
    }catch(const std::exception& e){message=L"无法读取窗口设置："+wide(e.what());}
}
void Window::save_window() {
    WINDOWPLACEMENT p{sizeof(p)};GetWindowPlacement(hwnd,&p);if(fullscreen)p=normal_placement;const auto r=p.rcNormalPosition;
    try {const double scale=dpi/96.;records->saveNamed(L"window.json",Json::array({r.left/scale,r.top/scale,(r.right-r.left)/scale,(r.bottom-r.top)/scale}));}catch(const std::exception& e){message=L"窗口设置保存失败："+wide(e.what());}
}
void Window::video_frame() {
    if(!is_video()||minimized||grid())return;
    const bool dirty=player.on_video_tick();
    const auto snapshot=player.snapshot();
    if(snapshot.generation!=media_generation)return;
    if(snapshot.error){if(snapshot.error->kind==MediaErrorKind::device_lost&&Clock::now()-last_device_recovery>std::chrono::seconds(5)){last_device_recovery=Clock::now();recover_graphics();return;}media_error=snapshot.error;loading=false;invalidate();return;}
    if(snapshot.width&&snapshot.height&&(!video_texture||geometry.image_size.width!=snapshot.width||geometry.image_size.height!=snapshot.height)) {
        video_bitmap.Reset();video_surface.Reset();video_texture.Reset();D3D11_TEXTURE2D_DESC desc{};desc.Width=snapshot.width;desc.Height=snapshot.height;desc.MipLevels=1;desc.ArraySize=1;desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;desc.SampleDesc.Count=1;desc.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
        if(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&video_texture))&&SUCCEEDED(video_texture.As(&video_surface))){const auto props=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_IGNORE),96,96);dc->CreateBitmapFromDxgiSurface(video_surface.Get(),&props,&video_bitmap);geometry.set_image({static_cast<double>(snapshot.width),static_cast<double>(snapshot.height)});}
    }
    if(video_surface&&dirty){RECT destination{0,0,static_cast<LONG>(snapshot.width),static_cast<LONG>(snapshot.height)};if(SUCCEEDED(player.transfer_current_frame(video_surface.Get(),destination))){video_presented=true;loading=false;show_loading=false;invalidate();}}
    if(snapshot.ready&&!snapshot.error)update_info();
}
void Window::tick() {
    if(close_when_operation_finishes&&progress.done){progress.visible=false;close_when_operation_finishes=false;PostMessageW(hwnd,WM_CLOSE,0,0);return;}
    if(close_when_file_finishes&&!trashing){close_when_file_finishes=false;PostMessageW(hwnd,WM_CLOSE,0,0);return;}
    if(minimized||!IsWindowVisible(hwnd))return;
    if(loading&&!show_loading&&Clock::now()-media_started>std::chrono::milliseconds(200)){show_loading=true;invalidate();}
    if(is_video()){video_frame();if(player.snapshot().playing&&!grid())invalidate();}
    if(decoded.animation&&!loading&&!grid()&&!animation_paused&&!animation_failed&&!gif_busy&&Clock::now()>=gif_deadline) {
        auto animation=decoded.animation;const auto count=animation->frame_count();if(count<2)return;
        std::size_t next=gif_index+1;unsigned play=gif_play;
        if(next>=count){next=0;++play;if(animation->total_plays()!=0&&play>=animation->total_plays())return;}
        gif_busy=true;auto box=mailbox;const auto generation=media_generation,epoch=animation_generation;const auto stop=animation_stop.get_token();
        std::thread([box,animation,next,play,generation,epoch,stop]{auto result=animation->frame(next,stop);box->post([generation,epoch,next,play,result=std::move(result)](Window& w)mutable{if(generation!=w.media_generation||epoch!=w.animation_generation)return;w.gif_busy=false;if(result&&!w.animation_paused){w.gif_index=next;w.gif_play=play;w.presented_frame=result.value;w.bitmap=w.make_bitmap(*w.presented_frame);w.gif_deadline=Clock::now()+std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(w.decoded.animation->delay_seconds(next)));w.invalidate();}else if(result.error&&result.error->kind!=MediaErrorKind::cancelled){w.animation_failed=true;w.message=L"动画后续帧无法读取，保留最后正常画面。";w.invalidate();}});}).detach();
    }
}
void Window::start_seek(PointD p) {
    const auto s=player.snapshot();if(!s.ready||s.duration<=0)return;seeking=true;seek_was_playing=s.playing;seek_original=s.position;player.pause();SetCapture(hwnd);update_seek(p);
}
void Window::update_seek(PointD p,bool final) {
    if(!seeking)return;const auto s=player.snapshot();seek_target=std::clamp((p.x-timeline.x)/std::max(1.,timeline.width),0.,1.)*s.duration;
    if(final||Clock::now()-last_seek>std::chrono::milliseconds(80)){player.seek(seek_target,!final);last_seek=Clock::now();}
    if(final){seeking=false;ReleaseCapture();if(seek_was_playing)player.play();}invalidate();
}
void Window::cancel_seek() {if(!seeking)return;player.seek(seek_original);seeking=false;ReleaseCapture();if(seek_was_playing)player.play();invalidate();}
void Window::cancel_pointer() {panning=false;space_down=false;pressed=0;video_click=false;if(seeking)cancel_seek();volume_drag=false;if(GetCapture()==hwnd)ReleaseCapture();}
void Window::pointer_down(PointD p) {
    last_interaction=Clock::now();logical_edit=nullptr;SetFocus(hwnd);
    for(auto it=hits.rbegin();it!=hits.rend();++it)if(!it->node.range&&it->node.bounds.contains(p)){if(it->node.enabled){pressed=it->node.id;focused=pressed;SetCapture(hwnd);invalidate();}return;}
    if(progress.visible)return;
    if(timeline.contains(p)){focused=60001;start_seek(p);return;}
    if(volume_track.contains(p)){focused=60002;volume_drag=true;SetCapture(hwnd);player.set_volume(std::clamp((p.x-volume_track.x)/volume_track.width,0.,1.));invalidate();return;}
    const auto media=media_bounds();
    if(is_video()&&media.contains(p)){video_click=true;SetCapture(hwnd);return;}
    PointD local{p.x-media.x,p.y-media.y};
    const auto frame=geometry.image_frame();const bool oversized=frame.width>geometry.viewport_size.width+.5||frame.height>geometry.viewport_size.height+.5;
    if(media.contains(p)&&geometry.has_image()&&(space_down||(geometry.mode!=CanvasMode::Fit&&oversized&&frame.contains(local)))){panning=true;last_pointer=p;SetCapture(hwnd);SetCursor(LoadCursorW(nullptr,IDC_SIZEALL));}
}
void Window::pointer_move(PointD p) {
    last_interaction=Clock::now();
    if(seeking){update_seek(p);return;}if(volume_drag){player.set_volume(std::clamp((p.x-volume_track.x)/std::max(1.,volume_track.width),0.,1.));invalidate();return;}
    if(panning){geometry.pan({p.x-last_pointer.x,p.y-last_pointer.y});last_pointer=p;invalidate();return;}
    int next{};for(auto it=hits.rbegin();it!=hits.rend();++it)if(it->node.bounds.contains(p)&&it->node.enabled){next=it->node.id;break;}
    if(next!=hover){hover=next;invalidate();}
    if(is_video())invalidate();
}
void Window::pointer_up(PointD p) {
    if(seeking){update_seek(p,true);return;}if(volume_drag){volume_drag=false;ReleaseCapture();return;}
    if(video_click){video_click=false;ReleaseCapture();if(media_bounds().contains(p))player.toggle();invalidate();return;}
    if(panning){panning=false;ReleaseCapture();return;}
    const int id=pressed;pressed=0;ReleaseCapture();
    std::function<void()> action;for(const auto& hit:hits)if(hit.node.id==id&&hit.node.enabled&&hit.node.bounds.contains(p)){action=hit.action;break;}
    if(action)action();invalidate();
}
void Window::wheel(int delta,bool horizontal,PointD p) {
    if(progress.visible)return;
    if(grid()&&layout.canvas.contains(p)){grid_offset=std::max(0.,grid_offset-delta*.9);invalidate();return;}
    if(duplicates&&layout.canvas.contains(p)){
        const auto media=media_bounds();if(media.contains(p)&&decoded.frame){geometry.zoom(std::exp(std::clamp(delta/120.*.24,-.5,.5)),{p.x-media.x,p.y-media.y});if(delta>0)upgrade_original();invalidate();return;}
        if(layout.compact_duplicates){if(duplicate_depth==0)group_offset=std::max(0.,group_offset-delta*.65);else if(duplicate_depth==1)version_offset=std::max(0.,version_offset-delta*.65);else geometry.zoom(std::exp(std::clamp(delta/120.*.24,-.5,.5)),{p.x-layout.canvas.x,p.y-layout.canvas.y});}
        else if(p.x<244)group_offset=std::max(0.,group_offset-delta*.65);else version_offset=std::max(0.,version_offset-delta*.65);invalidate();return;
    }
    if(layout.thumbnails.contains(p)||horizontal){strip_offset=std::max(0.,strip_offset+(horizontal?delta:-delta)*.8);invalidate();return;}
    if(layout.canvas.contains(p)&&geometry.has_image()){geometry.zoom(std::exp(std::clamp(delta/120.*.24,-.5,.5)),{p.x-layout.canvas.x,p.y-layout.canvas.y});if(delta>0)upgrade_original();invalidate();}
}
bool Window::key(UINT key_code,bool down,bool repeated) {
    // This runs before TranslateMessage for both the canvas and child controls.
    // Return false for text/IME input so RichEdit receives its normal key stream.
    const bool ctrl=(GetKeyState(VK_CONTROL)&0x8000)!=0,shift=(GetKeyState(VK_SHIFT)&0x8000)!=0,alt=(GetKeyState(VK_MENU)&0x8000)!=0;
    if(!down){if(key_code==VK_SPACE){space_down=false;if(panning)cancel_pointer();return !text_editing();}return false;}
    if(ime_composing)return false;
    if(key_code==VK_PROCESSKEY){if(text_editing())return false;key_code=ImmGetVirtualKey(hwnd);if(!key_code||key_code==VK_PROCESSKEY)return false;}
    if(alt)return false;
    if(key_code==VK_ESCAPE){if(seeking)cancel_seek();else if(progress.visible){if(!progress.done)execute(Command::ProgressCancel);else execute(Command::ProgressDone);}else if(show_search)show_search_box(false);else if(show_info)toggle_info();else if(duplicates&&layout.compact_duplicates&&duplicate_depth>0){--duplicate_depth;invalidate();}else if(fullscreen)toggle_fullscreen();else return false;return true;}
    if(ctrl){std::optional<Command> command;switch(key_code){case 'O':command=shift?Command::OpenFolder:Command::Open;break;case 'R':command=shift?Command::Refresh:Command::Reload;break;case 'W':command=Command::Close;break;case 'Z':command=shift?Command::Redo:Command::Undo;break;case 'Y':command=Command::Redo;break;case 'X':command=Command::Cut;break;case 'C':command=Command::Copy;break;case 'V':command=Command::Paste;break;case 'A':command=Command::SelectAll;break;case 'F':command=Command::Search;break;case 'I':command=Command::Information;break;case '0':command=Command::Fit;break;case '1':command=Command::Actual;break;case VK_OEM_PLUS:case VK_ADD:command=Command::ZoomIn;break;case VK_OEM_MINUS:case VK_SUBTRACT:command=Command::ZoomOut;break;case VK_OEM_4:command=Command::RotateLeft;break;case VK_OEM_6:command=Command::RotateRight;break;case VK_BACK:command=Command::Trash;break;case 'P':if(shift)command=Command::Selection;break;case 'E':if(shift)command=Command::Export;break;}if(command){if(!repeated||repeatable_command(*command)||text_editing())execute(*command);return true;}return false;}
    if(text_editing()){if(GetFocus()==search_edit&&key_code==VK_RETURN){navigate_search(shift?-1:1);return true;}return false;}
    if((focused==60001||focused==60002)&&(key_code==VK_LEFT||key_code==VK_RIGHT||key_code==VK_UP||key_code==VK_DOWN||key_code==VK_HOME||key_code==VK_END)) {const auto s=player.snapshot();const bool add=key_code==VK_RIGHT||key_code==VK_UP;if(focused==60001)player.seek(key_code==VK_HOME?0:key_code==VK_END?s.duration:s.position+(add?1:-1));else player.set_volume(key_code==VK_HOME?0:key_code==VK_END?1:s.volume+(add?.05:-.05));last_interaction=Clock::now();invalidate();return true;}
    if(duplicates&&layout.compact_duplicates&&duplicate_depth==1&&(key_code==VK_RETURN||key_code==VK_SPACE)){if(!repeated)execute(Command::DuplicatePreview);return true;}
    if(key_code==VK_F11){if(!repeated)execute(Command::Fullscreen);return true;}
    if(key_code==VK_TAB){std::vector<int> available;for(const auto& h:hits)if(h.node.enabled)available.push_back(h.node.id);if(available.empty())return false;auto it=std::find(available.begin(),available.end(),focused);int i=it==available.end()?-1:static_cast<int>(it-available.begin());i=(i+(shift?-1:1)+static_cast<int>(available.size()))%static_cast<int>(available.size());focused=available[i];SetFocus(hwnd);invalidate();return true;}
    if(grid()) {const auto& entries=selection->picked_photos();const auto g=grid_layout(layout.canvas.width,layout.canvas.height,grid_offset,entries.size());int delta=key_code==VK_LEFT?-1:key_code==VK_RIGHT?1:key_code==VK_UP?-g.columns:key_code==VK_DOWN?g.columns:0;if(delta&&!entries.empty()){grid_focused=static_cast<std::size_t>(std::clamp(static_cast<int>(grid_focused)+delta,0,static_cast<int>(entries.size())-1));double y=16+(grid_focused/g.columns)*(g.cell_height+12);if(y<grid_offset)grid_offset=y;else if(y+g.cell_height>grid_offset+layout.canvas.height)grid_offset=y+g.cell_height-layout.canvas.height;invalidate();return true;}if((key_code==VK_RETURN||key_code==VK_SPACE)&&grid_focused<entries.size()){const auto p=entries[grid_focused].path;selection->set_grid(false);selection->open_photo(p);select_current();return true;}}
    if(key_code==VK_RETURN&&focused){for(const auto& h:hits)if(h.node.id==focused&&h.node.enabled){auto action=h.action;action();return true;}}
    if(key_code==VK_LEFT){execute(Command::Previous);return true;}if(key_code==VK_RIGHT){execute(Command::Next);return true;}
    if(key_code==VK_SPACE){if(is_video()){if(!repeated)player.toggle();}else space_down=true;invalidate();return true;}
    if(key_code==VK_DELETE){if(!repeated)execute(Command::Trash);return true;}
    if(key_code=='P'){if(!repeated)execute(Command::Pick);return true;}if(key_code=='X'){if(!repeated)execute(Command::Skip);return true;}if(key_code=='U'){if(!repeated)execute(Command::Pending);return true;}
    return false;
}

void Window::dispatch_pending() {
    // Release the mailbox lock before invoking UI code: callbacks may enter
    // nested message loops while workers continue posting their results.
    std::deque<std::function<void(Window&)>> work;{std::lock_guard lock(mailbox->mutex);work.swap(mailbox->pending);}
    for(auto& action:work)try{action(*this);}catch(const std::exception& e){message=wide(e.what());invalidate();}
}
// External opens remain queued through modal work and save failures; remove a
// request only after the current session can safely yield its workspace.
void Window::process_open_queue() {if(modal||progress.visible||opening||trashing||open_queue_waiting_for_save||queued_open.empty())return;if(!flush_records()){open_queue_waiting_for_save=true;return;}auto paths=std::move(queued_open.front());queued_open.pop_front();if(!paths.empty())open_inputs(std::move(paths));}
void Window::close() {
    if(closing)return;
    // File operations can have committed partial work. Wait for their completion
    // callbacks to reconcile session state before destroying the window.
    if(progress.visible&&!progress.done){execute(Command::ProgressCancel);close_when_operation_finishes=true;message=L"正在结束当前文件操作，完成后关闭窗口。";return;}
    if(trashing){close_when_file_finishes=true;message=L"正在完成回收站操作，完成后关闭窗口。";return;}
    if(!flush_records())return;
    closing=true;save_window();cancel_workers();player.stop();DestroyWindow(hwnd);
}
LRESULT CALLBACK Window::window_proc(HWND h,UINT m,WPARAM w,LPARAM l) {
    Window* self=reinterpret_cast<Window*>(GetWindowLongPtrW(h,GWLP_USERDATA));
    if(m==WM_NCCREATE){self=static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);self->hwnd=h;SetWindowLongPtrW(h,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));}
    if(!self)return DefWindowProcW(h,m,w,l);
    try{return self->message_handler(m,w,l);}catch(const std::exception& e){self->message=wide(e.what());self->invalidate();return 0;}
}
LRESULT CALLBACK Window::edit_proc(HWND h,UINT m,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR data) {
    auto* self=reinterpret_cast<Window*>(data);
    if(m==WM_IME_STARTCOMPOSITION)self->ime_composing=true;
    if(m==WM_IME_ENDCOMPOSITION){self->ime_composing=false;if(h==self->search_edit)self->search_changed();}
    if(m==WM_SETFOCUS){self->logical_edit=h;self->cancel_pointer();}
    return DefSubclassProc(h,m,w,l);
}
LRESULT Window::message_handler(UINT msg,WPARAM w,LPARAM l) {
    const auto pointer=[&] {return PointD{static_cast<short>(LOWORD(l))*96./dpi,static_cast<short>(HIWORD(l))*96./dpi};};
    switch(msg) {
    case WM_PAINT:{PAINTSTRUCT p{};BeginPaint(hwnd,&p);render();EndPaint(hwnd,&p);return 0;}
    case WM_ERASEBKGND:return 1;
    case WM_SIZE:minimized=w==SIZE_MINIMIZED;if(minimized){for(auto& [key,job]:thumb_jobs)job.request_stop();}else resize_graphics();set_media_visibility();return 0;
    case WM_SHOWWINDOW:set_media_visibility();break;
    case WM_DPICHANGED:{dpi=HIWORD(w);const auto* r=reinterpret_cast<RECT*>(l);SetWindowPos(hwnd,nullptr,r->left,r->top,r->right-r->left,r->bottom-r->top,SWP_NOZORDER|SWP_NOACTIVATE);resize_graphics();return 0;}
    case WM_GETMINMAXINFO:{auto* p=reinterpret_cast<MINMAXINFO*>(l);p->ptMinTrackSize={436,354};return 0;}
    case WM_COMMAND:if(HIWORD(w)==EN_CHANGE&&reinterpret_cast<HWND>(l)==search_edit){search_changed();return 0;}if(l==0){const bool tracking=menu_active;menu_active=true;execute(static_cast<Command>(LOWORD(w)));menu_active=tracking;return 0;}break;
    case WM_INITMENUPOPUP:cancel_pointer();update_menu(reinterpret_cast<HMENU>(w));return 0;
    case WM_ENTERMENULOOP:menu_active=true;if(GetFocus()==search_edit||GetFocus()==info_edit)logical_edit=GetFocus();cancel_pointer();return 0;
    case WM_EXITMENULOOP:menu_active=false;return 0;
    case WM_MEASUREITEM:{auto* measure=reinterpret_cast<MEASUREITEMSTRUCT*>(l);if(measure->CtlType!=ODT_MENU)break;auto* label=reinterpret_cast<MenuLabel*>(measure->itemData);if(!label)break;measure->itemHeight=static_cast<UINT>((label->top?25:30)*dpi/96.);measure->itemWidth=static_cast<UINT>((label->top?72:310)*dpi/96.);return TRUE;}
    case WM_DRAWITEM:{auto* draw=reinterpret_cast<DRAWITEMSTRUCT*>(l);if(draw->CtlType!=ODT_MENU)break;auto* label=reinterpret_cast<MenuLabel*>(draw->itemData);if(!label)break;const bool selected=(draw->itemState&ODS_SELECTED)!=0,disabled=(draw->itemState&(ODS_GRAYED|ODS_DISABLED))!=0;HBRUSH background=CreateSolidBrush(selected?RGB(65,65,65):label->top?RGB(32,32,32):RGB(41,41,41));FillRect(draw->hDC,&draw->rcItem,background);DeleteObject(background);SetBkMode(draw->hDC,TRANSPARENT);SetTextColor(draw->hDC,disabled?RGB(116,116,116):RGB(232,232,232));NONCLIENTMETRICSW metrics{sizeof(metrics)};SystemParametersInfoW(SPI_GETNONCLIENTMETRICS,sizeof(metrics),&metrics,0);HFONT font=CreateFontIndirectW(&metrics.lfMenuFont);auto old=SelectObject(draw->hDC,font);RECT r=draw->rcItem;r.left+=static_cast<LONG>((label->top?10:30)*dpi/96.);r.right-=static_cast<LONG>(12*dpi/96.);auto value=label->text;const auto tab=value.find(L'\t');if(tab==std::wstring::npos)DrawTextW(draw->hDC,value.c_str(),static_cast<int>(value.size()),&r,DT_SINGLELINE|DT_VCENTER);else{const auto shortcut=value.substr(tab+1);value.resize(tab);DrawTextW(draw->hDC,value.c_str(),static_cast<int>(value.size()),&r,DT_SINGLELINE|DT_VCENTER);DrawTextW(draw->hDC,shortcut.c_str(),static_cast<int>(shortcut.size()),&r,DT_SINGLELINE|DT_VCENTER|DT_RIGHT);}if(draw->itemState&ODS_CHECKED){RECT check=draw->rcItem;check.right=check.left+static_cast<LONG>(26*dpi/96.);DrawTextW(draw->hDC,L"✓",1,&check,DT_SINGLELINE|DT_VCENTER|DT_CENTER);}SelectObject(draw->hDC,old);DeleteObject(font);return TRUE;}
    case WM_ACTIVATE:active=LOWORD(w)!=WA_INACTIVE;if(!active)cancel_pointer();return 0;
    case WM_KILLFOCUS:cancel_pointer();return 0;
    case WM_LBUTTONDOWN:pointer_down(pointer());return 0;
    case WM_LBUTTONDBLCLK:if(duplicates&&layout.compact_duplicates&&duplicate_depth==1){for(const auto& hit:hits)if(hit.node.id>=50000&&hit.node.id<51000&&hit.node.bounds.contains(pointer())){execute(Command::DuplicatePreview);return 0;}}pointer_down(pointer());return 0;
    case WM_LBUTTONUP:pointer_up(pointer());return 0;
    case WM_MOUSEMOVE:pointer_move(pointer());return 0;
    case WM_MOUSEWHEEL:case WM_MOUSEHWHEEL:{POINT p{static_cast<short>(LOWORD(l)),static_cast<short>(HIWORD(l))};ScreenToClient(hwnd,&p);wheel(GET_WHEEL_DELTA_WPARAM(w),msg==WM_MOUSEHWHEEL,{p.x*96./dpi,p.y*96./dpi});return 0;}
    case WM_CAPTURECHANGED:if(reinterpret_cast<HWND>(l)!=hwnd){panning=false;pressed=0;volume_drag=false;}return 0;
    case WM_CONTEXTMENU:{POINT p{static_cast<short>(LOWORD(l)),static_cast<short>(HIWORD(l))};if(p.x==-1){GetCursorPos(&p);}context_menu(p);return 0;}
    case WM_DROPFILES:{const auto drop=reinterpret_cast<HDROP>(w);const UINT n=DragQueryFileW(drop,0xFFFFFFFF,nullptr,0);std::vector<fs::path> paths;for(UINT i=0;i<n;++i){const UINT length=DragQueryFileW(drop,i,nullptr,0);std::wstring path(length+1,L'\0');DragQueryFileW(drop,i,path.data(),length+1);path.resize(length);paths.emplace_back(path);}DragFinish(drop);open_inputs(std::move(paths));return 0;}
    case WM_TIMER:if(w==timer_frame)tick();else if(w==timer_search)start_search();else if(w==timer_state){if(selection||duplicates||progress.visible)invalidate();process_open_queue();}return 0;
    case wake_message:dispatch_pending();return 0;
    case video_message:video_frame();invalidate();return 0;
    case WM_CLOSE:close();return 0;
    case WM_DESTROY:KillTimer(hwnd,timer_frame);KillTimer(hwnd,timer_search);KillTimer(hwnd,timer_state);{std::lock_guard lock(mailbox->mutex);mailbox->hwnd=nullptr;mailbox->alive=false;}PostQuitMessage(0);return 0;
    case WM_GETOBJECT:return accessibility_object(hwnd,w,l);
    case WM_MV_ACCESSIBILITY_SNAPSHOT:{auto* snapshot=reinterpret_cast<AccessibilitySnapshot*>(l);if(!snapshot)return 0;snapshot->nodes.clear();snapshot->focused_id=focused;POINT origin{};ClientToScreen(hwnd,&origin);for(const auto& hit:hits){auto node=hit.node;node.bounds={origin.x+node.bounds.x*dpi/96.,origin.y+node.bounds.y*dpi/96.,node.bounds.width*dpi/96.,node.bounds.height*dpi/96.};snapshot->nodes.push_back(std::move(node));}return 1;}
    case WM_MV_ACCESSIBILITY_INVOKE:{std::function<void()> action;for(const auto& hit:hits)if(hit.node.id==static_cast<int>(w)&&hit.node.enabled){action=hit.action;break;}if(action){action();invalidate();UpdateWindow(hwnd);return 1;}return 0;}
    case WM_MV_ACCESSIBILITY_FOCUS:focused=static_cast<int>(w);SetFocus(hwnd);invalidate();UpdateWindow(hwnd);return 1;
    case WM_MV_ACCESSIBILITY_SET_VALUE:{const auto* value=reinterpret_cast<double*>(l);if(!value||!std::isfinite(*value)||progress.visible)return 0;if(w==60001){const auto s=player.snapshot();player.seek(std::clamp(*value,0.,s.duration));}else if(w==60002)player.set_volume(std::clamp(*value,0.,1.));else return 0;last_interaction=Clock::now();invalidate();UpdateWindow(hwnd);return 1;}
    }
    return DefWindowProcW(hwnd,msg,w,l);
}

} // namespace

int run_application(HINSTANCE instance,int show,std::vector<fs::path> inputs) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HRESULT com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX controls{sizeof(controls),ICC_STANDARD_CLASSES|ICC_PROGRESS_CLASS}; InitCommonControlsEx(&controls);
    int result=0;
    try {
        SingleInstanceBroker broker;
        if(!broker.isPrimary()) { if(!broker.forward(inputs)) throw std::runtime_error("无法连接已运行的 MediaView 实例。"); if(SUCCEEDED(com))CoUninitialize(); return 0; }
        Window window(instance);
        if(!window.create(show)) throw std::runtime_error("无法创建 MediaView 窗口。");
        auto box=window.mailbox;
        broker.listen([box](std::vector<fs::path> paths){box->post([paths=std::move(paths)](Window& w) mutable { if(IsIconic(w.hwnd))ShowWindow(w.hwnd,SW_RESTORE); SetForegroundWindow(w.hwnd); w.queued_open.push_back(std::move(paths)); w.process_open_queue(); });});
        if(!inputs.empty()) window.open_inputs(std::move(inputs));
        MSG msg{};
        while(GetMessageW(&msg,nullptr,0,0)>0) {
            if(msg.message==WM_KEYDOWN||msg.message==WM_SYSKEYDOWN||msg.message==WM_KEYUP) {
                if(window.key(static_cast<UINT>(msg.wParam),msg.message!=WM_KEYUP,(msg.lParam&(1ll<<30))!=0)) continue;
            }
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        result=static_cast<int>(msg.wParam);
    } catch(const std::exception& e) { MessageBoxW(nullptr,wide(e.what()).c_str(),L"MediaView",MB_ICONERROR); result=1; }
    if(SUCCEEDED(com)) CoUninitialize();
    return result;
}
} // namespace mv

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int show) {
    int count{}; LPWSTR* argv=CommandLineToArgvW(GetCommandLineW(),&count); std::vector<std::filesystem::path> paths;
    if(argv) { for(int i=1;i<count;++i) if(argv[i][0]!=L'-') paths.emplace_back(argv[i]); LocalFree(argv); }
    return mv::run_application(instance,show,std::move(paths));
}
