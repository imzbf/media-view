#include "mv/media.hpp"
#include "media/media_internal.hpp"
#include <wincodec.h>
#include <propvarutil.h>
#include <fstream>
#include <map>
#include <sstream>
#include <iomanip>
#include <cstring>
#include <condition_variable>

namespace mv {
using namespace detail;
namespace {
constexpr wchar_t raw_help[] = L"https://apps.microsoft.com/detail/9NCTDW2W1BH8";
constexpr wchar_t heif_help[] = L"https://apps.microsoft.com/detail/9PMMSR1CGPWG";
constexpr wchar_t webp_help[] = L"https://apps.microsoft.com/detail/9PG2DK419DRG";
constexpr wchar_t av1_help[] = L"https://apps.microsoft.com/detail/9MVZQVXJBQ9V";

ComPtr<IWICImagingFactory> wic_factory() {
    ComPtr<IWICImagingFactory> factory;
    auto hr = CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hr)) hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    check(hr, L"无法初始化 Windows 图像解码器。");
    return factory;
}
void wic_check(HRESULT hr, const std::filesystem::path& path) {
    if (FAILED(hr)) throw Failure{wic_error(hr, path)};
}
struct Variant {
    PROPVARIANT value{};
    ~Variant() { PropVariantClear(&value); }
};
std::optional<unsigned> query_uint(IWICMetadataQueryReader* reader, const wchar_t* key) {
    if (!reader) return {};
    Variant v;
    if (FAILED(reader->GetMetadataByName(key, &v.value))) return {};
    switch (v.value.vt) {
    case VT_UI1: return v.value.bVal;
    case VT_UI2: return v.value.uiVal;
    case VT_UI4: return v.value.ulVal;
    case VT_I2: return static_cast<unsigned>(v.value.iVal);
    case VT_I4: return static_cast<unsigned>(v.value.lVal);
    default: return {};
    }
}
std::wstring query_text(IWICMetadataQueryReader* reader, const wchar_t* key, bool rational = false) {
    if (!reader) return {};
    Variant v;
    if (FAILED(reader->GetMetadataByName(key, &v.value))) return {};
    if (rational && v.value.vt == VT_UI8) {
        auto numerator = static_cast<std::uint32_t>(v.value.uhVal.QuadPart);
        auto denominator = static_cast<std::uint32_t>(v.value.uhVal.QuadPart >> 32);
        if (!denominator) return {};
        std::wostringstream out;
        if (numerator == 1 && denominator > 1) out << L"1/" << denominator;
        else out << std::setprecision(5) << static_cast<double>(numerator) / denominator;
        return out.str();
    }
    if (v.value.vt == VT_LPSTR && v.value.pszVal) {
        const auto size = MultiByteToWideChar(CP_UTF8, 0, v.value.pszVal, -1, nullptr, 0);
        if (size > 1) {
            std::wstring value(static_cast<std::size_t>(size), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, v.value.pszVal, -1, value.data(), size);
            value.resize(static_cast<std::size_t>(size - 1)); return value;
        }
    }
    PWSTR buffer{};
    if (SUCCEEDED(PropVariantToStringAlloc(v.value, &buffer)) && buffer) {
        std::wstring value(buffer); CoTaskMemFree(buffer); return value;
    }
    return {};
}
unsigned orientation_of(IWICBitmapFrameDecode* source) {
    ComPtr<IWICMetadataQueryReader> reader;
    source->GetMetadataQueryReader(&reader);
    for (const auto* q : {L"/app1/ifd/{ushort=274}", L"/ifd/{ushort=274}"}) {
        auto value = query_uint(reader.Get(), q);
        if (value && *value >= 1 && *value <= 8) return *value;
    }
    return 1;
}
std::vector<std::pair<std::wstring,std::wstring>> basic_properties(const std::filesystem::path& path,
                                                               unsigned width, unsigned height) {
    WIN32_FILE_ATTRIBUTE_DATA attrs{};
    GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attrs);
    const auto size = (static_cast<std::uint64_t>(attrs.nFileSizeHigh) << 32) | attrs.nFileSizeLow;
    auto fmt = extension(path); if (!fmt.empty()) fmt.erase(0, 1);
    std::transform(fmt.begin(), fmt.end(), fmt.begin(), towupper);
    std::vector<std::pair<std::wstring,std::wstring>> values{
        {L"文件", path.filename().wstring()}, {L"格式", fmt},
        {L"尺寸", std::to_wstring(width) + L" × " + std::to_wstring(height)}, {L"大小", format_bytes(size)}};
    FILETIME local{}; SYSTEMTIME time{};
    if (FileTimeToLocalFileTime(&attrs.ftLastWriteTime, &local) && FileTimeToSystemTime(&local, &time)) {
        wchar_t text[64]{};
        swprintf_s(text, L"%04u/%02u/%02u %02u:%02u", time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute);
        values.emplace_back(L"修改时间", text);
    }
    return values;
}
ImageMetadata image_metadata(const std::filesystem::path& path, IWICBitmapDecoder* decoder, IWICBitmapFrameDecode* frame) {
    ImageMetadata info; info.path = path; info.raw = is_raw_extension(path); info.format = extension(path);
    if (!info.format.empty()) info.format.erase(0, 1);
    std::transform(info.format.begin(), info.format.end(), info.format.begin(), towupper);
    frame->GetSize(&info.width, &info.height);
    info.orientation = orientation_of(frame);
    if (info.orientation >= 5) std::swap(info.width, info.height);
    UINT count = 1; decoder->GetFrameCount(&count); info.frame_count = count;
    info.animated = extension(path) == L".gif" && count > 1;
    std::error_code ec; info.file_size = std::filesystem::file_size(path, ec);
    if (ec) info.file_size = 0;
    info.properties = basic_properties(path, info.width, info.height);
    ComPtr<IWICMetadataQueryReader> reader; frame->GetMetadataQueryReader(&reader);
    struct ExifField { const wchar_t* label; const wchar_t* tag; bool exif; bool rational; const wchar_t* prefix; const wchar_t* suffix; };
    for (const auto& field : {
        ExifField{L"拍摄时间",L"36867",true,false,L"",L""},
        ExifField{L"相机",L"272",false,false,L"",L""},
        ExifField{L"镜头",L"42036",true,false,L"",L""},
        ExifField{L"焦距",L"37386",true,true,L"",L" mm"},
        ExifField{L"光圈",L"33437",true,true,L"f/",L""},
        ExifField{L"快门",L"33434",true,true,L"",L" s"},
        ExifField{L"ISO",L"34855",true,false,L"",L""}}) {
        for (const auto* root : {L"/app1/ifd/", L"/ifd/"}) {
            auto query = std::wstring(root) + (field.exif ? L"exif/" : L"") + L"{ushort=" + field.tag + L"}";
            auto value = query_text(reader.Get(), query.c_str(), field.rational);
            if (!value.empty()) { info.properties.emplace_back(field.label, std::wstring(field.prefix) + value + field.suffix); break; }
        }
    }
    info.full_source_quality = !info.raw;
    if (info.raw) {
        ComPtr<IWICDevelopRaw> raw;
        // A successful best-quality RAW development request is the proof. A
        // preview with the same reported dimensions is deliberately insufficient.
        if (SUCCEEDED(frame->QueryInterface(IID_PPV_ARGS(&raw))) && SUCCEEDED(raw->SetRenderMode(WICRawRenderModeBestQuality)))
            info.full_source_quality = true;
    }
    return info;
}
std::shared_ptr<const Frame> wic_pixels(IWICImagingFactory* factory, IWICBitmapSource* source,
                                      IWICBitmapFrameDecode* color_source, unsigned maximum, unsigned orientation,
                                      const std::filesystem::path& path, std::stop_token stop) {
    cancelled(stop);
    UINT width{}, height{}; wic_check(source->GetSize(&width, &height), path);
    pixel_bytes(width, height);
    ComPtr<IWICBitmapSource> pipeline(source);
    const auto [small_w, small_h] = fit(width, height, maximum);
    if (small_w != width || small_h != height) {
        ComPtr<IWICBitmapScaler> scaler; check(factory->CreateBitmapScaler(&scaler));
        wic_check(scaler->Initialize(pipeline.Get(), small_w, small_h, WICBitmapInterpolationModeFant), path);
        pipeline = scaler;
    }
    bool color_transformed = false;
    if (color_source) {
        UINT count{};
        if (SUCCEEDED(color_source->GetColorContexts(0, nullptr, &count)) && count > 0 && count < 32) {
            std::vector<ComPtr<IWICColorContext>> contexts(count);
            std::vector<IWICColorContext*> pointers(count);
            bool all = true;
            for (UINT i=0;i<count;++i) { if (FAILED(factory->CreateColorContext(&contexts[i]))) {all=false;break;} pointers[i]=contexts[i].Get(); }
            if (all && SUCCEEDED(color_source->GetColorContexts(count, pointers.data(), &count))) {
                ComPtr<IWICColorContext> srgb; ComPtr<IWICColorTransform> transform;
                if (SUCCEEDED(factory->CreateColorContext(&srgb)) && SUCCEEDED(srgb->InitializeFromExifColorSpace(1)) &&
                    SUCCEEDED(factory->CreateColorTransformer(&transform)) &&
                    SUCCEEDED(transform->Initialize(pipeline.Get(), pointers[0], srgb.Get(), GUID_WICPixelFormat32bppPBGRA))) {
                    pipeline = transform; color_transformed = true;
                }
            }
        }
    }
    if (!color_transformed) {
        ComPtr<IWICFormatConverter> converter; check(factory->CreateFormatConverter(&converter));
        wic_check(converter->Initialize(pipeline.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                      nullptr, 0, WICBitmapPaletteTypeCustom), path);
        pipeline = converter;
    }
    auto frame = std::make_shared<Frame>(); frame->width=small_w; frame->height=small_h; frame->stride=small_w*4;
    frame->bgra.resize(pixel_bytes(small_w, small_h));
    wic_check(pipeline->CopyPixels(nullptr, frame->stride, static_cast<UINT>(frame->bgra.size()), frame->bgra.data()), path);
    cancelled(stop);
    return orientation == 1 ? frame : orient_frame(*frame, orientation, stop);
}

} // namespace

namespace detail {
void require_file(const std::filesystem::path& path) {
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attributes)) {
        const auto error = GetLastError();
        fail(error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? MediaErrorKind::file_missing : MediaErrorKind::access_denied,
             HRESULT_FROM_WIN32(error), L"无法读取文件，文件可能已被移动或访问受限。");
    }
    if (attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) fail(MediaErrorKind::unsupported_format, E_INVALIDARG, L"请选择媒体文件。");
}
std::wstring format_bytes(std::uint64_t size) {
    std::wostringstream out;
    if (size >= 1024*1024) out << std::fixed << std::setprecision(2) << size/(1024.0*1024) << L" MB";
    else if (size >= 1024) out << std::fixed << std::setprecision(2) << size/1024.0 << L" KB";
    else out << size << L" 字节";
    return out.str();
}
std::wstring format_duration(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0) return L"未知";
    const auto total=static_cast<std::uint64_t>(seconds);
    std::wostringstream out;
    if (total >= 3600) out << total/3600 << L":" << std::setw(2) << std::setfill(L'0') << total/60%60;
    else out << total/60;
    out << L":" << std::setw(2) << std::setfill(L'0') << total%60;
    return out.str();
}
std::wstring file_key(const std::filesystem::path& path, unsigned maximum) {
    const auto handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) { require_file(path); fail(MediaErrorKind::access_denied, HRESULT_FROM_WIN32(GetLastError()), L"无法访问文件。"); }
    BY_HANDLE_FILE_INFORMATION info{}; FILE_BASIC_INFO basic{};
    const bool valid = GetFileInformationByHandle(handle, &info) && GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, sizeof(basic));
    CloseHandle(handle);
    if (!valid) fail(MediaErrorKind::access_denied, E_ACCESSDENIED, L"无法读取文件信息。");
    std::wostringstream out;
    out << std::filesystem::absolute(path).lexically_normal().wstring() << L"|" << info.dwVolumeSerialNumber << L":"
        << info.nFileIndexHigh << L":" << info.nFileIndexLow << L"|" << info.nFileSizeHigh << L":" << info.nFileSizeLow
        << L"|" << basic.LastWriteTime.QuadPart << L"|" << basic.ChangeTime.QuadPart << L"|" << maximum;
    return out.str();
}
MediaError wic_error(HRESULT hr, const std::filesystem::path& path) {
    const auto ext=extension(path);
    if (hr == WINCODEC_ERR_COMPONENTNOTFOUND || hr == WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT || hr == WINCODEC_ERR_UNSUPPORTEDOPERATION) {
        if (is_raw_extension(path)) return {MediaErrorKind::raw_codec_missing,hr,L"系统尚不能解码此 RAW／相机型号。请安装或更新 Raw Image Extension 后重试。",raw_help,true};
        if (ext==L".heic" || ext==L".heif") return {MediaErrorKind::codec_missing,hr,L"系统缺少可用的 HEIF／HEVC 图像解码器。请安装 HEIF Image Extensions；部分照片还需要 HEVC Video Extensions。",heif_help,true};
        if (ext==L".webp") return {MediaErrorKind::codec_missing,hr,L"系统缺少可用的 WebP 解码器。请安装 Webp Image Extensions 后重试。",webp_help,true};
        if (ext==L".avif") return {MediaErrorKind::codec_missing,hr,L"系统缺少可用的 AVIF 解码器。请安装支持此格式的系统扩展后重试。",av1_help,true};
        return {MediaErrorKind::unsupported_format,hr,L"系统没有可用的此格式图像解码器。"};
    }
    if (hr==E_OUTOFMEMORY) return {MediaErrorKind::out_of_memory,hr,L"内存不足，无法解码图片。"};
    if (hr==E_ACCESSDENIED) return {MediaErrorKind::access_denied,hr,L"无法访问图片。"};
    return {MediaErrorKind::corrupt_file,hr,L"无法解码图片，文件可能损坏或编码不受系统支持。"};
}
std::shared_ptr<const Frame> orient_frame(const Frame& input, unsigned orientation, std::stop_token stop) {
    if (!input.valid()) fail(MediaErrorKind::invalid_metadata,E_INVALIDARG,L"图片像素无效。");
    auto output=std::make_shared<Frame>();
    const bool swap=orientation>=5 && orientation<=8;
    output->width=swap?input.height:input.width; output->height=swap?input.width:input.height;
    output->stride=output->width*4;output->premultiplied=input.premultiplied;output->timestamp_seconds=input.timestamp_seconds;
    output->bgra.resize(pixel_bytes(output->width,output->height));
    for (unsigned y=0;y<input.height;++y) {
        cancelled(stop);
        for(unsigned x=0;x<input.width;++x) {
            unsigned dx=x,dy=y;
            switch(orientation) {
            case 2:dx=input.width-1-x;break;
            case 3:dx=input.width-1-x;dy=input.height-1-y;break;
            case 4:dy=input.height-1-y;break;
            case 5:dx=y;dy=x;break;
            case 6:dx=input.height-1-y;dy=x;break;
            case 7:dx=input.height-1-y;dy=input.width-1-x;break;
            case 8:dx=y;dy=input.width-1-x;break;
            default:break;
            }
            std::memcpy(output->bgra.data()+static_cast<std::size_t>(dy)*output->stride+dx*4,
                        input.bgra.data()+static_cast<std::size_t>(y)*input.stride+x*4,4);
        }
    }
    return output;
}
} // namespace detail

bool Frame::valid() const noexcept {
    return width && height && stride >= static_cast<std::uint64_t>(width)*4 &&
        bgra.size() >= static_cast<std::uint64_t>(stride)*height;
}
bool is_raw_extension(const std::filesystem::path& path) {
    const auto ext=extension(path);
    for(const auto* raw:{L".3fr",L".ari",L".arw",L".bay",L".cr2",L".cr3",L".crw",L".dcr",L".dng",L".erf",L".fff",L".iiq",L".k25",L".kdc",L".mef",L".mos",L".mrw",L".nef",L".nrw",L".orf",L".pef",L".raf",L".raw",L".rw2",L".rwl",L".sr2",L".srf",L".srw",L".x3f"})
        if(ext==raw)return true;
    return false;
}
MediaResult<std::shared_ptr<const Frame>> resize_frame(const Frame& source,unsigned width,unsigned height,bool premultiplied,std::stop_token stop) {
    return result<std::shared_ptr<const Frame>>([&] {
        if(!source.valid()) fail(MediaErrorKind::invalid_metadata,E_INVALIDARG,L"图片像素无效。");
        auto out=std::make_shared<Frame>();out->width=width;out->height=height;out->stride=width*4;out->premultiplied=premultiplied;
        out->timestamp_seconds=source.timestamp_seconds;out->bgra.resize(pixel_bytes(width,height));
        const auto sample=[&](unsigned x,unsigned y,unsigned c) {
            const auto* p=source.bgra.data()+static_cast<std::size_t>(y)*source.stride+x*4;
            if(c==3)return static_cast<double>(p[c]);
            // Interpolate premultiplied values to avoid transparent-edge halos.
            return source.premultiplied ? static_cast<double>(p[c]) : p[c]*p[3]/255.0;
        };
        for(unsigned y=0;y<height;++y) {
            cancelled(stop);
            const auto sy=std::clamp((y+0.5)*source.height/height-0.5,0.0,static_cast<double>(source.height-1));
            const auto y0=static_cast<unsigned>(sy),y1=std::min(y0+1,source.height-1);const auto fy=sy-y0;
            for(unsigned x=0;x<width;++x) {
                const auto sx=std::clamp((x+0.5)*source.width/width-0.5,0.0,static_cast<double>(source.width-1));
                const auto x0=static_cast<unsigned>(sx),x1=std::min(x0+1,source.width-1);const auto fx=sx-x0;
                double rgba[4]{};
                for(unsigned c=0;c<4;++c) rgba[c]=(sample(x0,y0,c)*(1-fx)+sample(x1,y0,c)*fx)*(1-fy)+(sample(x0,y1,c)*(1-fx)+sample(x1,y1,c)*fx)*fy;
                for(unsigned c=0;c<4;++c) {
                    const auto v=(c<3&&!premultiplied)?(rgba[3]>0?rgba[c]*255.0/rgba[3]:0):rgba[c];
                    out->bgra[static_cast<std::size_t>(y)*out->stride+x*4+c]=static_cast<std::uint8_t>(std::clamp(std::lround(v),0l,255l));
                }
            }
        }
        return std::shared_ptr<const Frame>(out);
    });
}

struct GifAnimation::Impl {
    struct Part { unsigned left{},top{},width{},height{},disposal{};std::size_t descriptor{},end{};std::vector<std::uint8_t> control;bool complete{};double delay{.1}; };
    std::filesystem::path path;std::vector<std::uint8_t> bytes,header,canvas,previous;
    std::vector<Part> parts;unsigned width{},height{},maximum{},plays{1};std::ptrdiff_t composed{-1};std::timed_mutex mutex;
    unsigned u16(std::size_t at) const { return bytes.at(at)|(static_cast<unsigned>(bytes.at(at+1))<<8); }
    bool skip(std::size_t& at) {
        while(at<bytes.size()) {auto length=bytes[at++];if(!length)return true;if(length>bytes.size()-at){at=bytes.size();return false;}at+=length;}
        return false;
    }
    void parse(std::stop_token stop) {
        cancelled(stop);require_file(path);
        std::ifstream stream(path,std::ios::binary|std::ios::ate);if(!stream)fail(MediaErrorKind::access_denied,E_ACCESSDENIED,L"无法读取 GIF。");
        const auto length=stream.tellg();if(length<13||length>512ll*1024*1024)fail(MediaErrorKind::corrupt_file,E_FAIL,L"GIF 文件长度无效或过大。");
        bytes.resize(static_cast<std::size_t>(length));stream.seekg(0);stream.read(reinterpret_cast<char*>(bytes.data()),length);
        if(!stream||std::memcmp(bytes.data(),"GIF",3)!=0)fail(MediaErrorKind::corrupt_file,E_FAIL,L"GIF 文件头损坏。");
        width=u16(6);height=u16(8);canvas.resize(pixel_bytes(width,height));
        std::size_t at=13+((bytes[10]&128)?3*(1u<<((bytes[10]&7)+1)):0);
        if(at>bytes.size())fail(MediaErrorKind::corrupt_file,E_FAIL,L"GIF 调色板损坏。");
        header.assign(bytes.begin(),bytes.begin()+at);std::vector<std::uint8_t> control;
        while(at<bytes.size()) {
            cancelled(stop);auto marker=bytes[at++];if(marker==0x3b)break;
            if(marker==0x21) {
                if(at>=bytes.size())break;auto label=bytes[at++];auto start=at;const bool complete=skip(at);
                if(label==0xf9&&at-start>=6&&bytes[start]==4)control.assign(bytes.begin()+start-2,bytes.begin()+at);
                if(label==0xff&&at-start>=17&&bytes[start]==11) {
                    const std::string app(reinterpret_cast<char*>(bytes.data()+start+1),11);
                    if((app=="NETSCAPE2.0"||app=="ANIMEXTS1.0")&&bytes[start+12]>=3&&bytes[start+13]==1) {auto repeats=u16(start+14);plays=repeats?repeats+1:0;}
                }
                if(!complete)break;
            } else if(marker==0x2c) {
                Part p;p.descriptor=at-1;p.control=control;
                if(at+9>bytes.size()){p.width=p.height=1;p.end=bytes.size();parts.push_back(std::move(p));break;}
                p.left=u16(at);p.top=u16(at+2);p.width=u16(at+4);p.height=u16(at+6);auto packed=bytes[at+8];at+=9;
                if(packed&128)at+=3*(1u<<((packed&7)+1));p.complete=at<bytes.size();
                if(p.complete){++at;p.complete=skip(at);}p.end=std::min(at,bytes.size());
                if(control.size()>=8){const auto delay=control[4]|(static_cast<unsigned>(control[5])<<8);p.delay=delay?delay*.01:.1;p.disposal=(control[3]>>2)&7;}
                parts.push_back(std::move(p));control.clear();if(!parts.back().complete)break;
            } else break;
        }
        if(parts.empty())fail(MediaErrorKind::corrupt_file,E_FAIL,L"GIF 没有可显示帧。");
    }
    std::shared_ptr<const Frame> raw_frame(const Part& p,IWICImagingFactory* factory,std::stop_token stop) {
        if(!p.complete||!p.width||!p.height||p.left>=width||p.top>=height||p.end<p.descriptor+10)
            fail(MediaErrorKind::corrupt_file,E_FAIL,L"GIF 后续帧损坏，已停留在最后正常画面。");
        auto raw=header;raw[6]=static_cast<std::uint8_t>(p.width);raw[7]=static_cast<std::uint8_t>(p.width>>8);raw[8]=static_cast<std::uint8_t>(p.height);raw[9]=static_cast<std::uint8_t>(p.height>>8);
        raw.insert(raw.end(),p.control.begin(),p.control.end());const auto descriptor=raw.size();
        raw.insert(raw.end(),bytes.begin()+p.descriptor,bytes.begin()+p.end);std::fill_n(raw.begin()+descriptor+1,4,std::uint8_t{});raw.push_back(0x3b);
        ComPtr<IWICStream> stream;check(factory->CreateStream(&stream));check(stream->InitializeFromMemory(raw.data(),static_cast<DWORD>(raw.size())));
        ComPtr<IWICBitmapDecoder> decoder;wic_check(factory->CreateDecoderFromStream(stream.Get(),nullptr,WICDecodeMetadataCacheOnDemand,&decoder),path);
        ComPtr<IWICBitmapFrameDecode> frame;wic_check(decoder->GetFrame(0,&frame),path);
        return wic_pixels(factory,frame.Get(),nullptr,0,1,path,stop);
    }
    void dispose_previous(const Part& p) {
        if(p.disposal==3&&!previous.empty())canvas=previous;
        else if(p.disposal==2&&p.left<width)for(unsigned y=p.top;y<std::min(height,p.top+p.height);++y)
            std::fill_n(canvas.begin()+static_cast<std::size_t>(y)*width*4+p.left*4,std::min(p.width,width-p.left)*4,std::uint8_t{});
    }
    std::shared_ptr<const Frame> get(std::size_t index,std::stop_token stop) {
        if(index>=parts.size())fail(MediaErrorKind::invalid_metadata,E_INVALIDARG,L"GIF 帧索引无效。");
        std::unique_lock lock(mutex,std::defer_lock);while(!lock.try_lock_for(std::chrono::milliseconds(10)))cancelled(stop);
        cancelled(stop);Apartment apartment;auto factory=wic_factory();
        if(static_cast<std::ptrdiff_t>(index)<composed){std::fill(canvas.begin(),canvas.end(),std::uint8_t{});previous.clear();composed=-1;}
        while(composed<static_cast<std::ptrdiff_t>(index)) {
            cancelled(stop);
            // Decode first: if a damaged tail fails, the last composed canvas is
            // still intact and can be shown or requested again.
            const auto& next=parts[static_cast<std::size_t>(composed+1)];auto raw=raw_frame(next,factory.Get(),stop);
            if(composed>=0)dispose_previous(parts[static_cast<std::size_t>(composed)]);
            if(next.disposal==3)previous=canvas;else previous.clear();
            for(unsigned y=0;y<raw->height&&next.top+y<height;++y) {
                for(unsigned x=0;x<raw->width&&next.left+x<width;++x) {
                    const auto* src=raw->bgra.data()+static_cast<std::size_t>(y)*raw->stride+x*4;
                    if(src[3])std::memcpy(canvas.data()+(static_cast<std::size_t>(next.top+y)*width+next.left+x)*4,src,4);
                }
            }
            ++composed;
        }
        cancelled(stop);auto frame=std::make_shared<Frame>();frame->width=width;frame->height=height;frame->stride=width*4;frame->bgra=canvas;
        const auto [w,h]=fit(width,height,maximum);
        if(w==width&&h==height)return frame;
        auto resized=resize_frame(*frame,w,h,true,stop);if(!resized)throw Failure{*resized.error};return resized.value;
    }
};
GifAnimation::GifAnimation(std::unique_ptr<Impl> impl):impl_(std::move(impl)){}
GifAnimation::~GifAnimation()=default;
std::size_t GifAnimation::frame_count()const noexcept{return impl_->parts.size();}
std::uint32_t GifAnimation::width()const noexcept{return impl_->width;}
std::uint32_t GifAnimation::height()const noexcept{return impl_->height;}
unsigned GifAnimation::total_plays()const noexcept{return impl_->plays;}
double GifAnimation::delay_seconds(std::size_t index)const noexcept{return index<impl_->parts.size()?impl_->parts[index].delay:.1;}
MediaResult<std::shared_ptr<const Frame>> GifAnimation::frame(std::size_t index,std::stop_token stop){return result<std::shared_ptr<const Frame>>([&]{return impl_->get(index,stop);});}

struct ImageDecoder::Impl {
    struct Cached {DecodedImage image;std::uint64_t access{};};
    struct Thumb {std::shared_ptr<const Frame> frame;std::uint64_t access{};};
    // Separate work gates prevent queued thumbnails from serializing foreground
    // requests. The shared mutex protects cache metadata, never codec calls.
    std::mutex mutex;std::timed_mutex foreground,background;std::map<std::wstring,Cached> images;std::map<std::wstring,Thumb> thumbnails;
    std::uint64_t generation{},clock{};
    template<class Map,class Size>void trim(Map& map,std::size_t capacity,std::size_t budget,Size size) {
        std::size_t bytes{};for(auto& [key,value]:map)bytes+=size(value);
        while(!map.empty()&&(map.size()>capacity||bytes>budget)) {
            auto oldest=std::min_element(map.begin(),map.end(),[](const auto& a,const auto& b){return a.second.access<b.second.access;});
            bytes-=size(oldest->second);map.erase(oldest);
        }
    }
};
ImageDecoder::ImageDecoder():impl_(std::make_unique<Impl>()){}
ImageDecoder::~ImageDecoder()=default;
DecodedImage ImageDecoder::decode_source(const std::filesystem::path& path,unsigned maximum,std::stop_token stop,bool animate) {
        cancelled(stop);require_file(path);
        Apartment apartment;auto factory=wic_factory();DecodedImage image;
        if(extension(path)==L".gif") {
            auto gif=std::make_unique<GifAnimation::Impl>();gif->path=path;gif->maximum=maximum;gif->parse(stop);
            auto animation=std::shared_ptr<GifAnimation>(new GifAnimation(std::move(gif)));
            auto first=animation->frame(0,stop);if(!first)throw Failure{*first.error};image.frame=first.value;
            image.metadata.path=path;image.metadata.width=animation->width();image.metadata.height=animation->height();
            image.metadata.format=L"GIF";image.metadata.file_size=std::filesystem::file_size(path);image.metadata.animated=animation->frame_count()>1;
            image.metadata.frame_count=static_cast<unsigned>(animation->frame_count());
            image.metadata.properties=basic_properties(path,image.metadata.width,image.metadata.height);
            if(animate&&image.metadata.animated)image.animation=animation;
        } else {
            ComPtr<IWICBitmapDecoder> decoder;wic_check(factory->CreateDecoderFromFilename(path.c_str(),nullptr,GENERIC_READ,WICDecodeMetadataCacheOnDemand,&decoder),path);
            ComPtr<IWICBitmapFrameDecode> frame;wic_check(decoder->GetFrame(0,&frame),path);image.metadata=image_metadata(path,decoder.Get(),frame.Get());
            try {image.frame=wic_pixels(factory.Get(),frame.Get(),frame.Get(),maximum,image.metadata.orientation,path,stop);}
            catch(const Failure& failure) {
                if(!image.metadata.raw||failure.error.kind==MediaErrorKind::cancelled)throw;
                ComPtr<IWICBitmapSource> preview;
                if(FAILED(decoder->GetPreview(&preview))&&FAILED(frame->GetThumbnail(&preview)))throw;
                image.frame=wic_pixels(factory.Get(),preview.Get(),nullptr,maximum,image.metadata.orientation,path,stop);
                image.quality=PreviewQuality::embedded_preview;image.metadata.full_source_quality=false;
            }
        }
        if(image.quality!=PreviewQuality::embedded_preview) {
            if(!image.metadata.full_source_quality)image.quality=PreviewQuality::unverified;
            else image.quality=image.frame->width==image.metadata.width&&image.frame->height==image.metadata.height?PreviewQuality::full:PreviewQuality::scaled;
        }
        cancelled(stop);
        return image;
}
MediaResult<DecodedImage> ImageDecoder::decode(const std::filesystem::path& path,unsigned maximum,std::stop_token stop,bool animate) {
    return result<DecodedImage>([&] {
        // Capture before waiting: invalidate() also retires queued work. The
        // second file-key check separately rejects source changes during decode.
        cancelled(stop);std::uint64_t generation{};{std::lock_guard lock(impl_->mutex);generation=impl_->generation;}
        std::unique_lock work(impl_->foreground,std::defer_lock);
        while(!work.try_lock_for(std::chrono::milliseconds(10)))cancelled(stop);
        cancelled(stop);require_file(path);
        const auto key=file_key(path,maximum)+(animate?L"|a":L"|s");
        {std::lock_guard lock(impl_->mutex);if(generation!=impl_->generation)fail(MediaErrorKind::cancelled,E_ABORT,L"图片请求已失效。");
            if(auto found=impl_->images.find(key);found!=impl_->images.end()){found->second.access=++impl_->clock;return found->second.image;}}
        auto image=decode_source(path,maximum,stop,animate);
        if(key!=file_key(path,maximum)+(animate?L"|a":L"|s"))fail(MediaErrorKind::cancelled,E_ABORT,L"图片在载入期间已改变，请重新载入。");
        {std::lock_guard lock(impl_->mutex);if(generation!=impl_->generation)fail(MediaErrorKind::cancelled,E_ABORT,L"图片请求已失效。");
            // Animation owns mutable composition history and encoded bytes;
            // retain only still frames in the byte-budgeted image cache.
            if(!image.animation&&image.frame->byte_size()<=256ull*1024*1024) {
                impl_->images[key]={image,++impl_->clock};impl_->trim(impl_->images,6,256ull*1024*1024,[](const auto& item){return item.image.frame->byte_size();});
            }}
        return image;
    });
}
MediaResult<std::shared_ptr<const Frame>> ImageDecoder::thumbnail(const std::filesystem::path& path,unsigned maximum,std::stop_token stop) {
    return result<std::shared_ptr<const Frame>>([&] {
        cancelled(stop);std::uint64_t generation{};{std::lock_guard lock(impl_->mutex);generation=impl_->generation;}
        std::unique_lock work(impl_->background,std::defer_lock);
        while(!work.try_lock_for(std::chrono::milliseconds(10)))cancelled(stop);
        cancelled(stop);const auto key=file_key(path,maximum);
        {std::lock_guard lock(impl_->mutex);if(generation!=impl_->generation)fail(MediaErrorKind::cancelled,E_ABORT,L"缩略图请求已失效。");
            if(auto found=impl_->thumbnails.find(key);found!=impl_->thumbnails.end()){found->second.access=++impl_->clock;return found->second.frame;}}
        auto decoded=decode_source(path,maximum,stop,false);cancelled(stop);
        if(key!=file_key(path,maximum))fail(MediaErrorKind::cancelled,E_ABORT,L"图片在载入期间已改变。");
        {std::lock_guard lock(impl_->mutex);if(generation!=impl_->generation)fail(MediaErrorKind::cancelled,E_ABORT,L"缩略图请求已失效。");
            if(decoded.frame->byte_size()<=32ull*1024*1024) {
                impl_->thumbnails[key]={decoded.frame,++impl_->clock};impl_->trim(impl_->thumbnails,128,32ull*1024*1024,[](const auto& item){return item.frame->byte_size();});
            }}
        return decoded.frame;
    });
}
MediaResult<ImageMetadata> ImageDecoder::metadata(const std::filesystem::path& path,std::stop_token stop) {
    return result<ImageMetadata>([&] {
        cancelled(stop);require_file(path);Apartment apartment;auto factory=wic_factory();
        ComPtr<IWICBitmapDecoder> decoder;wic_check(factory->CreateDecoderFromFilename(path.c_str(),nullptr,GENERIC_READ,WICDecodeMetadataCacheOnDemand,&decoder),path);
        ComPtr<IWICBitmapFrameDecode> frame;wic_check(decoder->GetFrame(0,&frame),path);
        auto info=image_metadata(path,decoder.Get(),frame.Get());cancelled(stop);return info;
    });
}
void ImageDecoder::invalidate(const std::optional<std::filesystem::path>& path) {
    std::lock_guard lock(impl_->mutex);++impl_->generation;
    if(!path){impl_->images.clear();impl_->thumbnails.clear();return;}
    auto prefix=std::filesystem::absolute(*path).lexically_normal().wstring()+L"|";
    std::erase_if(impl_->images,[&](const auto& item){return _wcsnicmp(item.first.c_str(),prefix.c_str(),prefix.size())==0;});
    std::erase_if(impl_->thumbnails,[&](const auto& item){return _wcsnicmp(item.first.c_str(),prefix.c_str(),prefix.size())==0;});
}
} // namespace mv
