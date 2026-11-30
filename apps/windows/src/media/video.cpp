#include "mv/media.hpp"
#include "media_internal.hpp"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mfmediaengine.h>
#include <mferror.h>
#include <d3d11.h>
#include <d3d10.h>
#include <dxgi.h>
#include <wincodec.h>
#include <shlwapi.h>
#include <condition_variable>
#include <semaphore>
#include <chrono>
#include <deque>
#include <cstring>
#include <sstream>

namespace mv {
using namespace detail;
namespace {
constexpr wchar_t feature_pack_help[]=L"https://support.microsoft.com/en-us/windows/experience/platform-variants/media-feature-pack-for-windows-n";
constexpr wchar_t hevc_help[]=L"https://apps.microsoft.com/detail/9NMZLZ57R3T7";
constexpr DWORD first_video_stream=static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
constexpr DWORD all_streams=static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS);
constexpr DWORD media_source=static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE);

struct MfRuntime {
    HMODULE platform{},reader_library{};
    decltype(&MFStartup) startup{};
    decltype(&MFShutdown) shutdown{};
    decltype(&MFCreateAttributes) create_attributes{};
    decltype(&MFCreateMediaType) create_type{};
    decltype(&MFCreateSourceReaderFromURL) create_reader{};
    decltype(&MFCreateDXGIDeviceManager) create_manager{};
    HRESULT status{E_FAIL};
    template<class T>static T entry(HMODULE module,const char* name){return reinterpret_cast<T>(GetProcAddress(module,name));}
    MfRuntime() {
        // Restrict loading to Windows' own directory. No static MF imports: a
        // Windows N machine can still start and use image/file features.
        platform=LoadLibraryExW(L"mfplat.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        reader_library=LoadLibraryExW(L"mfreadwrite.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(!platform||!reader_library){status=HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);return;}
        startup=entry<decltype(startup)>(platform,"MFStartup");shutdown=entry<decltype(shutdown)>(platform,"MFShutdown");
        create_attributes=entry<decltype(create_attributes)>(platform,"MFCreateAttributes");
        create_type=entry<decltype(create_type)>(platform,"MFCreateMediaType");
        create_manager=entry<decltype(create_manager)>(platform,"MFCreateDXGIDeviceManager");
        create_reader=entry<decltype(create_reader)>(reader_library,"MFCreateSourceReaderFromURL");
        if(!startup||!shutdown||!create_attributes||!create_type||!create_reader||!create_manager){status=HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);return;}
        status=startup(MF_VERSION,MFSTARTUP_FULL);
    }
    ~MfRuntime(){if(SUCCEEDED(status)&&shutdown)shutdown();if(reader_library)FreeLibrary(reader_library);if(platform)FreeLibrary(platform);}
    static MfRuntime& get(){static MfRuntime runtime;return runtime;}
    void require(){if(FAILED(status))fail(MediaErrorKind::media_feature_pack_missing,status,L"Windows 媒体组件不可用。Windows N 请在“可选功能”安装 Media Feature Pack，并重启电脑后再试。",feature_pack_help,true);}
};
MediaError video_error(HRESULT hr,std::wstring codec={}) {
    if(hr==HRESULT_FROM_WIN32(ERROR_CANCELLED)||hr==E_ABORT)return {MediaErrorKind::cancelled,hr,L"操作已取消。"};
    if(hr==DXGI_ERROR_DEVICE_REMOVED||hr==DXGI_ERROR_DEVICE_RESET||hr==MF_E_DXGI_DEVICE_NOT_INITIALIZED)
        return {MediaErrorKind::device_lost,hr,L"图形设备已重置，正在恢复视频。",{},true};
    if(hr==MF_E_TOPO_CODEC_NOT_FOUND||hr==MF_E_INVALIDMEDIATYPE||hr==MF_E_TOPO_CANNOT_CONNECT) {
        if(codec==L"HEVC")return {MediaErrorKind::codec_missing,hr,L"系统没有可用的 HEVC 解码器。请安装或更新 HEVC Video Extensions，并确认扩展许可证有效。",hevc_help,true};
        return {MediaErrorKind::codec_missing,hr,L"系统没有可用的此视频或音频解码器，或不支持文件使用的编码规格。",{},true};
    }
    if(hr==MF_E_UNSUPPORTED_BYTESTREAM_TYPE||hr==MF_E_UNSUPPORTED_SCHEME)return {MediaErrorKind::unsupported_format,hr,L"系统不支持此媒体容器或编码。"};
    if(hr==E_OUTOFMEMORY)return {MediaErrorKind::out_of_memory,hr,L"内存不足，无法载入视频。"};
    if(hr==E_ACCESSDENIED)return {MediaErrorKind::access_denied,hr,L"无法访问视频文件。"};
    return {MediaErrorKind::corrupt_file,hr,L"无法解码视频，文件可能损坏，或其编码规格不受系统支持。"};
}
void video_check(HRESULT hr,const std::wstring& codec={}){if(FAILED(hr))throw Failure{video_error(hr,codec)};}
std::pair<unsigned,unsigned> packed_size(IMFAttributes* attrs,const GUID& key) {
    UINT64 packed{};if(FAILED(attrs->GetUINT64(key,&packed)))return {};
    return {static_cast<unsigned>(packed>>32),static_cast<unsigned>(packed)};
}
void set_size(IMFAttributes* attrs,const GUID& key,unsigned first,unsigned second){check(attrs->SetUINT64(key,(static_cast<UINT64>(first)<<32)|second));}
std::wstring codec_name(const GUID& subtype) {
    if(subtype==MFVideoFormat_H264)return L"H.264";
    if(subtype==MFVideoFormat_HEVC||subtype==MFVideoFormat_HEVC_ES)return L"HEVC";
    if(subtype==MFVideoFormat_VP90)return L"VP9";
    if(subtype==MFVideoFormat_AV1)return L"AV1";
    if(subtype==MFVideoFormat_WMV3)return L"WMV3";
    if(subtype==MFVideoFormat_MJPG)return L"MJPEG";
    wchar_t text[40]{};StringFromGUID2(subtype,text,40);return text;
}
struct ReaderState {
    std::mutex mutex;std::condition_variable_any changed;
    bool completed{},flushed{};HRESULT status{S_OK};DWORD flags{};LONGLONG timestamp{};ComPtr<IMFSample> sample;
};
class ReaderCallback final:public IMFSourceReaderCallback {
    std::atomic<ULONG> refs_{1};std::shared_ptr<ReaderState> state_;
public:
    explicit ReaderCallback(std::shared_ptr<ReaderState> state):state_(std::move(state)){}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** object)override {
        if(!object)return E_POINTER;*object=nullptr;
        if(id==__uuidof(IUnknown)||id==__uuidof(IMFSourceReaderCallback)){*object=static_cast<IMFSourceReaderCallback*>(this);AddRef();return S_OK;}return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef()override{return ++refs_;}
    ULONG STDMETHODCALLTYPE Release()override{const auto refs=--refs_;if(!refs)delete this;return refs;}
    HRESULT STDMETHODCALLTYPE OnReadSample(HRESULT status,DWORD,DWORD flags,LONGLONG timestamp,IMFSample* sample)override {
        {std::lock_guard lock(state_->mutex);state_->status=status;state_->flags=flags;state_->timestamp=timestamp;state_->sample=sample;state_->completed=true;}
        state_->changed.notify_all();return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnFlush(DWORD)override{{std::lock_guard lock(state_->mutex);state_->flushed=true;}state_->changed.notify_all();return S_OK;}
    HRESULT STDMETHODCALLTYPE OnEvent(DWORD,IMFMediaEvent*)override{return S_OK;}
};
class ReaderSession {
public:
    ComPtr<IMFSourceReader> reader;std::shared_ptr<ReaderState> state=std::make_shared<ReaderState>();std::wstring codec;
    explicit ReaderSession(const std::filesystem::path& path,bool pixels,std::stop_token stop) {
        cancelled(stop);require_file(path);auto& runtime=MfRuntime::get();runtime.require();
        ComPtr<IMFAttributes> attrs;check(runtime.create_attributes(&attrs,5));
        ComPtr<ReaderCallback> callback;callback.Attach(new ReaderCallback(state));
        check(attrs->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK,callback.Get()));
        if(pixels)check(attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING,TRUE));
        video_check(runtime.create_reader(path.c_str(),attrs.Get(),&reader));
        cancelled(stop);video_check(reader->SetStreamSelection(all_streams,FALSE));
        video_check(reader->SetStreamSelection(first_video_stream,TRUE));
        ComPtr<IMFMediaType> type;video_check(reader->GetNativeMediaType(first_video_stream,0,&type));
        GUID subtype{};if(SUCCEEDED(type->GetGUID(MF_MT_SUBTYPE,&subtype)))codec=codec_name(subtype);
    }
    ~ReaderSession(){if(reader)reader->Flush(all_streams);}
    struct Read {ComPtr<IMFSample> sample;DWORD flags{};LONGLONG timestamp{};};
    Read next(std::stop_token stop) {
        cancelled(stop);
        {std::lock_guard lock(state->mutex);state->completed=false;state->flushed=false;state->sample.Reset();state->status=S_OK;}
        video_check(reader->ReadSample(first_video_stream,0,nullptr,nullptr,nullptr,nullptr),codec);
        std::stop_callback cancel(stop,[this]{reader->Flush(all_streams);state->changed.notify_all();});
        std::unique_lock lock(state->mutex);
        const bool ready=state->changed.wait_for(lock,stop,std::chrono::seconds(30),[&]{return state->completed||state->flushed;});
        cancelled(stop);
        if(!ready) {lock.unlock();reader->Flush(all_streams);fail(MediaErrorKind::decode_failed,HRESULT_FROM_WIN32(WAIT_TIMEOUT),L"视频解码超时。");}
        video_check(state->status,codec);return {state->sample,state->flags,state->timestamp};
    }
};
std::counting_semaphore<2> reader_slots{2};
struct ReaderSlot {
    explicit ReaderSlot(std::stop_token stop){while(!reader_slots.try_acquire_for(std::chrono::milliseconds(10)))cancelled(stop);if(stop.stop_requested()){reader_slots.release();cancelled(stop);}}
    ~ReaderSlot(){reader_slots.release();}
};
VideoMetadata read_metadata(ReaderSession& session,const std::filesystem::path& path) {
    ComPtr<IMFMediaType> type;video_check(session.reader->GetNativeMediaType(first_video_stream,0,&type),session.codec);
    VideoMetadata meta;meta.path=path;meta.codec=session.codec;
    const auto [w,h]=packed_size(type.Get(),MF_MT_FRAME_SIZE);meta.encoded_width=w;meta.encoded_height=h;
    pixel_bytes(w,h);meta.width=w;meta.height=h;
    UINT rotation{};if(SUCCEEDED(type->GetUINT32(MF_MT_VIDEO_ROTATION,&rotation)))meta.rotation=rotation%360;
    const auto [par_n,par_d]=packed_size(type.Get(),MF_MT_PIXEL_ASPECT_RATIO);
    if(par_n&&par_d&&par_n!=par_d){const auto display=std::round(static_cast<double>(w)*par_n/par_d);if(display>0&&display<=100000)meta.width=static_cast<unsigned>(display);}
    if(meta.rotation==90||meta.rotation==270)std::swap(meta.width,meta.height);
    const auto [rate_n,rate_d]=packed_size(type.Get(),MF_MT_FRAME_RATE);if(rate_d)meta.frame_rate=static_cast<double>(rate_n)/rate_d;
    PROPVARIANT duration{};
    if(SUCCEEDED(session.reader->GetPresentationAttribute(media_source,MF_PD_DURATION,&duration))) {
        if(duration.vt==VT_UI8)meta.duration_seconds=duration.uhVal.QuadPart/10000000.0;
        else if(duration.vt==VT_I8)meta.duration_seconds=duration.hVal.QuadPart/10000000.0;
    }
    PropVariantClear(&duration);
    if(!std::isfinite(meta.duration_seconds)||meta.duration_seconds<=0)fail(MediaErrorKind::invalid_metadata,E_FAIL,L"无法载入视频：尺寸或时长无效。");
    std::error_code ec;meta.file_size=std::filesystem::file_size(path,ec);if(ec)meta.file_size=0;
    auto format=extension(path);if(!format.empty())format.erase(0,1);std::transform(format.begin(),format.end(),format.begin(),towupper);
    meta.properties={{L"文件",path.filename().wstring()},{L"格式",format},{L"尺寸",std::to_wstring(meta.width)+L" × "+std::to_wstring(meta.height)},
                     {L"时长",format_duration(meta.duration_seconds)},{L"大小",format_bytes(meta.file_size)},{L"编码",meta.codec}};
    return meta;
}
std::shared_ptr<const Frame> copy_sample(IMFSourceReader* reader,IMFSample* sample,LONGLONG timestamp,std::stop_token stop) {
    ComPtr<IMFMediaType> type;video_check(reader->GetCurrentMediaType(first_video_stream,&type));
    const auto [width,height]=packed_size(type.Get(),MF_MT_FRAME_SIZE);
    auto frame=std::make_shared<Frame>();frame->width=width;frame->height=height;frame->stride=width*4;
    frame->bgra.resize(pixel_bytes(width,height));frame->timestamp_seconds=timestamp/10000000.0;
    ComPtr<IMFMediaBuffer> buffer;video_check(sample->ConvertToContiguousBuffer(&buffer));
    ComPtr<IMF2DBuffer> two_d;
    BYTE* pixels{};LONG stride{};DWORD maximum{},length{};bool locked_2d=false;
    if(SUCCEEDED(buffer.As(&two_d))&&SUCCEEDED(two_d->Lock2D(&pixels,&stride)))locked_2d=true;
    else {
        video_check(buffer->Lock(&pixels,&maximum,&length));UINT32 stored_stride{};
        stride=SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE,&stored_stride))?static_cast<LONG>(stored_stride):static_cast<LONG>(width*4);
        if(static_cast<std::uint64_t>(std::abs(static_cast<std::int64_t>(stride)))*height>length){buffer->Unlock();fail(MediaErrorKind::corrupt_file,E_FAIL,L"视频帧数据不完整。");}
        if(stride<0)pixels+=static_cast<std::size_t>(height-1)*static_cast<std::size_t>(-stride);
    }
    try {
        if(std::abs(static_cast<std::int64_t>(stride))<static_cast<std::int64_t>(width)*4)fail(MediaErrorKind::corrupt_file,E_FAIL,L"视频帧行宽无效。");
        for(unsigned y=0;y<height;++y){cancelled(stop);auto* out=frame->bgra.data()+static_cast<std::size_t>(y)*frame->stride;
            std::memcpy(out,pixels+static_cast<std::ptrdiff_t>(y)*stride,frame->stride);for(unsigned x=0;x<width;++x)out[x*4+3]=255;}
    } catch(...){if(locked_2d)two_d->Unlock2D();else buffer->Unlock();throw;}
    if(locked_2d)two_d->Unlock2D();else buffer->Unlock();return frame;
}
} // namespace

MediaCapabilities media_capabilities() {
    MediaCapabilities capability;
    try {Apartment apartment;auto& runtime=MfRuntime::get();runtime.require();capability.media_foundation=true;
        ComPtr<IMFMediaEngineClassFactory> factory;auto hr=CoCreateInstance(CLSID_MFMediaEngineClassFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory));
        capability.media_engine=SUCCEEDED(hr);if(FAILED(hr))capability.error=MediaError{MediaErrorKind::media_feature_pack_missing,hr,L"Windows Media Engine 不可用。请检查系统媒体组件。",feature_pack_help,true};
    }catch(const Failure& e){capability.error=e.error;}
    return capability;
}
MediaResult<VideoMetadata> read_video_metadata(const std::filesystem::path& path,std::stop_token stop) {
    return result<VideoMetadata>([&]{Apartment apartment;ReaderSlot slot(stop);ReaderSession reader(path,false,stop);auto meta=read_metadata(reader,path);cancelled(stop);return meta;});
}
MediaResult<std::shared_ptr<const Frame>> extract_video_frame(const std::filesystem::path& path,double position,unsigned maximum,std::stop_token stop) {
    return result<std::shared_ptr<const Frame>>([&] {
        Apartment apartment;ReaderSlot slot(stop);ReaderSession reader(path,true,stop);auto meta=read_metadata(reader,path);
        maximum=std::clamp(maximum,1u,16384u);const auto [display_w,display_h]=fit(meta.width,meta.height,maximum);
        ComPtr<IMFMediaType> output;check(MfRuntime::get().create_type(&output));check(output->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video));
        check(output->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_RGB32));
        set_size(output.Get(),MF_MT_PIXEL_ASPECT_RATIO,1,1);check(output->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive));
        // The basic RGB converter leaves rotation to the application. Advanced
        // video processing applies the container matrix on some systems even
        // when output rotation is zero, leading to a second, incorrect rotation.
        video_check(reader.reader->SetCurrentMediaType(first_video_stream,nullptr,output.Get()),meta.codec);
        position=std::isfinite(position)?std::clamp(position,0.0,std::max(0.0,meta.duration_seconds-0.000001)):0;
        const auto target=static_cast<LONGLONG>(std::llround(position*10000000));
        if(target>0){PROPVARIANT seek{};seek.vt=VT_I8;seek.hVal.QuadPart=target;video_check(reader.reader->SetCurrentPosition(GUID_NULL,seek),meta.codec);}
        ComPtr<IMFSample> chosen_sample;LONGLONG chosen_time{};bool reached_target=false;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(60);
        // A Source Reader seek lands at/before a keyframe. Decode forward until
        // the first presentation timestamp at/after target, including VFR files.
        for(unsigned samples=0;samples<1000000;++samples) {
            cancelled(stop);auto next=reader.next(stop);
            if(next.flags&MF_SOURCE_READERF_ERROR)fail(MediaErrorKind::decode_failed,E_FAIL,L"视频解码器返回错误。");
            if(next.sample){chosen_sample=next.sample;chosen_time=next.timestamp;if(next.timestamp>=target){reached_target=true;break;}}
            if(next.flags&MF_SOURCE_READERF_ENDOFSTREAM){reached_target=true;break;}
            if(std::chrono::steady_clock::now()>deadline)fail(MediaErrorKind::decode_failed,HRESULT_FROM_WIN32(WAIT_TIMEOUT),L"定位视频目标画面超时。");
        }
        if(!chosen_sample)fail(MediaErrorKind::corrupt_file,E_FAIL,L"视频中没有可解码的画面。");
        if(!reached_target)fail(MediaErrorKind::decode_failed,E_FAIL,L"视频目标时间超出可解码范围。");
        std::shared_ptr<const Frame> chosen=copy_sample(reader.reader.Get(),chosen_sample.Get(),chosen_time,stop);
        if(meta.rotation==90)chosen=orient_frame(*chosen,8,stop);
        else if(meta.rotation==180)chosen=orient_frame(*chosen,3,stop);
        else if(meta.rotation==270)chosen=orient_frame(*chosen,6,stop);
        if(chosen->width!=display_w||chosen->height!=display_h){auto resized=resize_frame(*chosen,display_w,display_h,true,stop);if(!resized)throw Failure{*resized.error};chosen=resized.value;}
        cancelled(stop);return chosen;
    });
}

namespace {
struct PlayerState {
    struct Event {DWORD id{};DWORD_PTR first{};DWORD second{};};
    std::mutex mutex;PlaybackSnapshot snapshot;std::function<void()> notify;std::deque<Event> events;
    std::uint64_t epoch{};bool dirty{},dead{};
};
class EngineCallback final:public IMFMediaEngineNotify {
    std::atomic<ULONG> refs_{1};std::weak_ptr<PlayerState> state_;std::uint64_t epoch_;
public:
    EngineCallback(const std::shared_ptr<PlayerState>& state,std::uint64_t epoch):state_(state),epoch_(epoch){}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** object)override {
        if(!object)return E_POINTER;*object=nullptr;if(id==__uuidof(IUnknown)||id==__uuidof(IMFMediaEngineNotify)){*object=static_cast<IMFMediaEngineNotify*>(this);AddRef();return S_OK;}return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef()override{return ++refs_;}
    ULONG STDMETHODCALLTYPE Release()override{const auto refs=--refs_;if(!refs)delete this;return refs;}
    HRESULT STDMETHODCALLTYPE EventNotify(DWORD event,DWORD_PTR first,DWORD second)override {
        if(event==MF_MEDIA_ENGINE_EVENT_NOTIFYSTABLESTATE){SetEvent(reinterpret_cast<HANDLE>(first));return S_OK;}
        const auto state=state_.lock();if(!state)return S_OK;std::function<void()> notify;
        {std::lock_guard lock(state->mutex);if(state->dead||state->epoch!=epoch_)return S_OK;
            // Time events are redundant; bound the queue even if the UI sleeps.
            if(event==MF_MEDIA_ENGINE_EVENT_TIMEUPDATE){if(!state->events.empty()&&state->events.back().id==event)return S_OK;}
            if(state->events.size()>512)state->events.pop_front();state->events.push_back({event,first,second});notify=state->notify;
            if(event==MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY||event==MF_MEDIA_ENGINE_EVENT_SEEKED)state->dirty=true;
        }
        if(notify)notify();return S_OK;
    }
};
std::wstring file_url(const std::filesystem::path& path) {
    const auto full=std::filesystem::absolute(path).wstring();DWORD count=static_cast<DWORD>(full.size()*3+64);std::wstring url(count,L'\0');
    auto hr=UrlCreateFromPathW(full.c_str(),url.data(),&count,0);if(FAILED(hr))return full;url.resize(count);return url;
}
bool hardware_video_device(ID3D11Device* device) {
    if(!device || !(device->GetCreationFlags() & D3D11_CREATE_DEVICE_VIDEO_SUPPORT))return false;
    ComPtr<IDXGIDevice> dxgi_device;ComPtr<IDXGIAdapter> adapter;ComPtr<IDXGIAdapter1> adapter1;DXGI_ADAPTER_DESC1 desc{};
    if(SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi_device)))&&SUCCEEDED(dxgi_device->GetAdapter(&adapter))&&
       SUCCEEDED(adapter.As(&adapter1))&&SUCCEEDED(adapter1->GetDesc1(&desc))&&(desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE))return false;
    return true;
}
} // namespace

struct VideoPlayer::Impl {
    std::shared_ptr<PlayerState> state=std::make_shared<PlayerState>();ComPtr<ID3D11Device> device;ComPtr<IMFDXGIDeviceManager> manager;
    ComPtr<IMFMediaEngine> engine;ComPtr<IMFMediaEngineEx> engine_ex;ComPtr<IWICImagingFactory> wic;ComPtr<IWICBitmap> software_bitmap;
    UINT manager_token{};bool resume_visible{},want_play{},replay_pending{},software_transfer{};std::optional<double> restore_position;
    unsigned software_width{},software_height{};std::vector<std::uint8_t> software_pixels;
    std::chrono::steady_clock::time_point opened_at{};
    void wake(){std::function<void()> notify;{std::lock_guard lock(state->mutex);notify=state->notify;}if(notify)notify();}
    void set_error(MediaError error){std::lock_guard lock(state->mutex);state->snapshot.error=std::move(error);state->snapshot.ready=false;state->snapshot.playing=false;}
    void destroy_engine() {
        // Shutdown may deliver late callbacks. Retire their epoch first so they
        // cannot mutate the snapshot or queue events for a replacement engine.
        {std::lock_guard lock(state->mutex);++state->epoch;state->events.clear();state->dirty=false;}
        if(engine){engine->Shutdown();engine_ex.Reset();engine.Reset();}
        manager.Reset();software_bitmap.Reset();software_pixels.clear();software_width=software_height=0;
    }
    HRESULT create_engine(bool use_device) {
        auto& runtime=MfRuntime::get();runtime.require();ComPtr<IMFMediaEngineClassFactory> factory;
        auto hr=CoCreateInstance(CLSID_MFMediaEngineClassFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory));if(FAILED(hr))return hr;
        ComPtr<IMFAttributes> attrs;hr=runtime.create_attributes(&attrs,5);if(FAILED(hr))return hr;
        std::uint64_t epoch{};{std::lock_guard lock(state->mutex);epoch=state->epoch;}
        ComPtr<EngineCallback> callback;callback.Attach(new EngineCallback(state,epoch));
        if(FAILED(hr=attrs->SetUnknown(MF_MEDIA_ENGINE_CALLBACK,callback.Get())))return hr;
        if(FAILED(hr=attrs->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT,DXGI_FORMAT_B8G8R8A8_UNORM)))return hr;
        software_transfer=!use_device;
        if(use_device&&device) {
            ComPtr<ID3D10Multithread> threading;if(SUCCEEDED(device.As(&threading)))threading->SetMultithreadProtected(TRUE);
            if(FAILED(hr=runtime.create_manager(&manager_token,&manager)))return hr;
            if(FAILED(hr=manager->ResetDevice(device.Get(),manager_token)))return hr;
            if(FAILED(hr=attrs->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER,manager.Get())))return hr;
        }
        hr=factory->CreateInstance(0,attrs.Get(),&engine);if(FAILED(hr))return hr;
        engine.As(&engine_ex);engine->SetAutoPlay(FALSE);engine->SetPreload(MF_MEDIA_ENGINE_PRELOAD_AUTOMATIC);return S_OK;
    }
    void pump() {
        if(!engine)return;
        // MF calls may synchronously invoke our callback. Drain under the lock,
        // then call the engine without it to avoid reentering the same mutex.
        std::deque<PlayerState::Event> events;{std::lock_guard lock(state->mutex);events.swap(state->events);}
        bool metadata=false,seeked=false,canplay=false;
        for(const auto& event:events) {
            switch(event.id) {
            case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA:case MF_MEDIA_ENGINE_EVENT_DURATIONCHANGE:case MF_MEDIA_ENGINE_EVENT_FORMATCHANGE:metadata=true;break;
            case MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY:{std::lock_guard lock(state->mutex);state->snapshot.first_frame_ready=true;state->snapshot.ready=true;state->dirty=true;break;}
            case MF_MEDIA_ENGINE_EVENT_CANPLAY:canplay=true;break;
            case MF_MEDIA_ENGINE_EVENT_SEEKED:seeked=true;{std::lock_guard lock(state->mutex);state->dirty=true;state->snapshot.seeking=false;}break;
            case MF_MEDIA_ENGINE_EVENT_SEEKING:{std::lock_guard lock(state->mutex);state->snapshot.seeking=true;}break;
            case MF_MEDIA_ENGINE_EVENT_ENDED:{std::lock_guard lock(state->mutex);state->snapshot.ended=true;state->snapshot.playing=false;want_play=false;resume_visible=false;}break;
            case MF_MEDIA_ENGINE_EVENT_RESOURCELOST:set_error(video_error(DXGI_ERROR_DEVICE_REMOVED));break;
            case MF_MEDIA_ENGINE_EVENT_ERROR: {
                ComPtr<IMFMediaError> error;HRESULT code=static_cast<HRESULT>(event.second);
                if(SUCCEEDED(engine->GetError(&error))&&error)code=error->GetExtendedErrorCode();
                if(SUCCEEDED(code))code=E_FAIL;set_error(video_error(code));break;
            }
            case MF_MEDIA_ENGINE_EVENT_STREAMRENDERINGERROR:{
                auto error=video_error(static_cast<HRESULT>(event.first));error.message=L"某条音频或视频流无法解码，播放可能不完整。 "+error.message;
                std::lock_guard lock(state->mutex);state->snapshot.error=std::move(error);break;
            }
            default:break;
            }
        }
        if(metadata||canplay) {
            DWORD width{},height{};engine->GetNativeVideoSize(&width,&height);const auto duration=engine->GetDuration();
            const bool has_video=engine->HasVideo()!=FALSE;
            std::lock_guard lock(state->mutex);state->snapshot.width=width;state->snapshot.height=height;
            if(std::isfinite(duration)&&duration>=0)state->snapshot.duration=duration;
            if(canplay&&has_video&&!state->snapshot.error)state->snapshot.ready=true;
            if(metadata&&!has_video)state->snapshot.error=MediaError{MediaErrorKind::invalid_metadata,E_FAIL,L"文件中没有视频画面。"};
        }
        if(canplay&&restore_position) {
            const auto position=*restore_position;restore_position.reset();
            if(engine_ex)engine_ex->SetCurrentTimeEx(position,MF_MEDIA_ENGINE_SEEK_MODE_NORMAL);else engine->SetCurrentTime(position);
            replay_pending=want_play;
        } else if((canplay&&want_play&&!restore_position)||(seeked&&replay_pending)) {
            bool visible;{std::lock_guard lock(state->mutex);visible=state->snapshot.visible;}
            replay_pending=false;if(visible)engine->Play();
        }
        const auto position=engine->GetCurrentTime();const auto paused=engine->IsPaused();const auto seeking=engine->IsSeeking()!=FALSE;
        {std::lock_guard lock(state->mutex);if(std::isfinite(position)&&position>=0)state->snapshot.position=position;
            state->snapshot.playing=!paused&&!state->snapshot.ended;state->snapshot.seeking=seeking;
            if(!state->snapshot.first_frame_ready&&!state->snapshot.error&&std::chrono::steady_clock::now()-opened_at>std::chrono::seconds(20)) {
                state->snapshot.error=MediaError{MediaErrorKind::decode_failed,HRESULT_FROM_WIN32(WAIT_TIMEOUT),L"视频首帧载入超时，请检查系统解码器或重新载入。",{},true};state->snapshot.ready=false;
            }}
    }
    HRESULT cpu_transfer(IUnknown* destination,const RECT& target) {
        ComPtr<IDXGISurface> surface;auto hr=destination->QueryInterface(IID_PPV_ARGS(&surface));if(FAILED(hr))return hr;
        DXGI_SURFACE_DESC desc{};if(FAILED(hr=surface->GetDesc(&desc)))return hr;
        if(!wic){hr=CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&wic));if(FAILED(hr))return hr;}
        if(!software_bitmap||software_width!=desc.Width||software_height!=desc.Height) {
            software_bitmap.Reset();hr=wic->CreateBitmap(desc.Width,desc.Height,GUID_WICPixelFormat32bppBGRA,WICBitmapCacheOnLoad,&software_bitmap);if(FAILED(hr))return hr;
            software_width=desc.Width;software_height=desc.Height;software_pixels.resize(pixel_bytes(desc.Width,desc.Height));
        }
        MFVideoNormalizedRect source{0,0,1,1};MFARGB background{0,0,0,255};
        hr=engine->TransferVideoFrame(software_bitmap.Get(),&source,&target,&background);if(FAILED(hr))return hr;
        hr=software_bitmap->CopyPixels(nullptr,desc.Width*4,static_cast<UINT>(software_pixels.size()),software_pixels.data());if(FAILED(hr))return hr;
        ComPtr<ID3D11Texture2D> texture;hr=destination->QueryInterface(IID_PPV_ARGS(&texture));if(FAILED(hr))return hr;
        ComPtr<ID3D11Device> texture_device;texture->GetDevice(&texture_device);ComPtr<ID3D11DeviceContext> context;texture_device->GetImmediateContext(&context);
        context->UpdateSubresource(texture.Get(),0,nullptr,software_pixels.data(),desc.Width*4,0);return S_OK;
    }
};
VideoPlayer::VideoPlayer():impl_(std::make_unique<Impl>()){}
VideoPlayer::~VideoPlayer(){if(impl_){{std::lock_guard lock(impl_->state->mutex);impl_->state->dead=true;impl_->state->notify={};}impl_->destroy_engine();}}
std::optional<MediaError> VideoPlayer::initialize(ID3D11Device* device,std::function<void()> notify) {
    impl_->device=device;{std::lock_guard lock(impl_->state->mutex);impl_->state->notify=std::move(notify);}
    const auto cap=media_capabilities();return cap.error;
}
std::optional<MediaError> VideoPlayer::open(const std::filesystem::path& path,std::uint64_t generation,bool autoplay) {
    try {
        impl_->destroy_engine();PlaybackSnapshot before;{std::lock_guard lock(impl_->state->mutex);before=impl_->state->snapshot;
            impl_->state->snapshot={};auto& state=impl_->state->snapshot;state.path=path;state.generation=generation;state.visible=before.visible;state.volume=before.volume;state.muted=before.muted;}
        require_file(path);impl_->opened_at=std::chrono::steady_clock::now();
        impl_->want_play=autoplay;impl_->resume_visible=false;impl_->replay_pending=false;impl_->restore_position.reset();
        auto hr=impl_->create_engine(hardware_video_device(impl_->device.Get()));
        if(FAILED(hr)&&impl_->device){impl_->destroy_engine();hr=impl_->create_engine(false);}video_check(hr);
        impl_->engine->SetVolume(before.volume);impl_->engine->SetMuted(before.muted);
        const auto url=file_url(path);const auto source=SysAllocStringLen(url.data(),static_cast<UINT>(url.size()));if(!source)throw std::bad_alloc();
        hr=impl_->engine->SetSource(source);SysFreeString(source);video_check(hr);video_check(impl_->engine->Load());impl_->wake();return {};
    }catch(const Failure& e){impl_->set_error(e.error);impl_->wake();return e.error;}
    catch(const std::exception&){MediaError error{MediaErrorKind::decode_failed,E_FAIL,L"无法载入视频。"};impl_->set_error(error);impl_->wake();return error;}
}
void VideoPlayer::stop() {
    impl_->destroy_engine();impl_->want_play=impl_->resume_visible=impl_->replay_pending=false;impl_->restore_position.reset();
    {std::lock_guard lock(impl_->state->mutex);const auto volume=impl_->state->snapshot.volume;const auto muted=impl_->state->snapshot.muted;const auto visible=impl_->state->snapshot.visible;
        const auto generation=impl_->state->snapshot.generation+1;impl_->state->snapshot={};impl_->state->snapshot.generation=generation;impl_->state->snapshot.volume=volume;impl_->state->snapshot.muted=muted;impl_->state->snapshot.visible=visible;}
    impl_->wake();
}
void VideoPlayer::play() {
    impl_->pump();auto state=snapshot();if(!impl_->engine||!state.ready||!state.visible)return;impl_->want_play=true;
    if(state.ended){impl_->replay_pending=true;seek(0);}else {const auto hr=impl_->engine->Play();if(FAILED(hr))impl_->set_error(video_error(hr));}impl_->wake();
}
void VideoPlayer::pause(){impl_->want_play=false;impl_->resume_visible=false;impl_->replay_pending=false;if(impl_->engine)impl_->engine->Pause();impl_->pump();impl_->wake();}
void VideoPlayer::toggle(){impl_->pump();if(snapshot().playing)pause();else play();}
void VideoPlayer::seek(double seconds,bool approximate) {
    impl_->pump();auto state=snapshot();if(!impl_->engine||!state.ready||!std::isfinite(seconds))return;
    seconds=std::clamp(seconds,0.0,state.duration);
    auto hr=impl_->engine_ex?impl_->engine_ex->SetCurrentTimeEx(seconds,approximate?MF_MEDIA_ENGINE_SEEK_MODE_APPROXIMATE:MF_MEDIA_ENGINE_SEEK_MODE_NORMAL):impl_->engine->SetCurrentTime(seconds);
    if(FAILED(hr))impl_->set_error(video_error(hr));else {std::lock_guard lock(impl_->state->mutex);impl_->state->snapshot.ended=false;impl_->state->snapshot.seeking=true;}
    impl_->wake();
}
void VideoPlayer::set_volume(double volume){if(!std::isfinite(volume))return;volume=std::clamp(volume,0.0,1.0);if(impl_->engine)impl_->engine->SetVolume(volume);{std::lock_guard lock(impl_->state->mutex);impl_->state->snapshot.volume=volume;}impl_->wake();}
void VideoPlayer::set_muted(bool muted){if(impl_->engine)impl_->engine->SetMuted(muted);{std::lock_guard lock(impl_->state->mutex);impl_->state->snapshot.muted=muted;}impl_->wake();}
void VideoPlayer::set_visible(bool visible) {
    impl_->pump();const auto state=snapshot();if(state.visible==visible)return;
    if(!visible){impl_->resume_visible=impl_->want_play||state.playing;impl_->want_play=impl_->resume_visible;if(impl_->engine)impl_->engine->Pause();}
    {std::lock_guard lock(impl_->state->mutex);impl_->state->snapshot.visible=visible;}
    if(visible&&impl_->resume_visible&&state.ready&&impl_->engine){impl_->resume_visible=false;impl_->engine->Play();}impl_->pump();impl_->wake();
}
PlaybackSnapshot VideoPlayer::snapshot()const{std::lock_guard lock(impl_->state->mutex);return impl_->state->snapshot;}
bool VideoPlayer::on_video_tick() {
    impl_->pump();if(!impl_->engine)return false;LONGLONG timestamp{};auto hr=impl_->engine->OnVideoStreamTick(&timestamp);
    std::lock_guard lock(impl_->state->mutex);if(hr==S_OK)impl_->state->dirty=true;
    return impl_->state->dirty&&impl_->state->snapshot.first_frame_ready;
}
HRESULT VideoPlayer::transfer_current_frame(IUnknown* surface,const RECT& destination) {
    if(!surface)return E_POINTER;if(!impl_->engine)return MF_E_NOT_INITIALIZED;
    MFVideoNormalizedRect source{0,0,1,1};MFARGB background{0,0,0,255};HRESULT hr{};
    try {hr=impl_->software_transfer?impl_->cpu_transfer(surface,destination):impl_->engine->TransferVideoFrame(surface,&source,&destination,&background);}
    catch(const Failure& e){hr=e.error.code;}catch(const std::bad_alloc&){hr=E_OUTOFMEMORY;}
    if(SUCCEEDED(hr)){std::lock_guard lock(impl_->state->mutex);impl_->state->dirty=false;}
    else if(hr==DXGI_ERROR_DEVICE_REMOVED||hr==DXGI_ERROR_DEVICE_RESET)impl_->set_error(video_error(hr));
    return hr;
}
std::optional<MediaError> VideoPlayer::reset_device(ID3D11Device* device) {
    impl_->pump();const auto state=snapshot();impl_->device=device;
    if(state.path.empty()){impl_->destroy_engine();return {};}
    // RESOURCELOST clears the observable playing flag before device recovery.
    // Preserve user intent separately from the decoder's temporary state.
    const bool resume=impl_->want_play||state.playing||impl_->resume_visible;
    auto error=open(state.path,state.generation,resume);
    if(!error){impl_->restore_position=state.position;impl_->want_play=resume;impl_->resume_visible=resume&&!state.visible;}return error;
}
} // namespace mv
