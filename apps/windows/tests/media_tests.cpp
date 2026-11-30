#include "mv/media.hpp"
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <iostream>
#include <thread>
#include <chrono>
#include <atomic>
#include <cstring>

using namespace mv;
using Microsoft::WRL::ComPtr;
namespace {
int passed{},failed{};
void require(bool condition,const char* message){if(!condition)throw std::runtime_error(message);}
std::filesystem::path fixture(const wchar_t* name){return std::filesystem::path(MV_FIXTURES_DIR)/name;}
template<class F>void test(const char* name,F body){try{body();++passed;std::cout<<"PASS "<<name<<std::endl;}catch(const std::exception& e){++failed;std::cerr<<"FAIL "<<name<<": "<<e.what()<<std::endl;}}
template<class T>T success(MediaResult<T> result){if(!result){std::wcerr<<L"Media error 0x"<<std::hex<<result.error->code<<std::dec<<L": "<<result.error->message<<std::endl;throw std::runtime_error("media operation failed");}return std::move(result.value);}
void pump_wait(VideoPlayer& player,const std::function<bool(const PlaybackSnapshot&)>& predicate,int timeout_ms=15000) {
    const auto end=std::chrono::steady_clock::now()+std::chrono::milliseconds(timeout_ms);
    while(std::chrono::steady_clock::now()<end){
        MSG message{};while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){TranslateMessage(&message);DispatchMessageW(&message);}
        (void)player.on_video_tick();auto state=player.snapshot();if(predicate(state))return;
        if(state.error){std::wcerr<<L"Playback error 0x"<<std::hex<<state.error->code<<std::dec<<L": "<<state.error->message<<std::endl;throw std::runtime_error("playback failed");}
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    throw std::runtime_error("playback condition timed out");
}
}
int main(){
    const auto com=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    test("WIC formats and bounded thumbnails",[]{ImageDecoder decoder;for(auto name:{L"generated/quadrants.png",L"generated/quadrants.jpg",L"generated/quadrants.tiff",L"generated/sixteen-bit.tiff"}){
        auto image=success(decoder.decode(fixture(name)));require(image.frame->valid(),"valid pixels");require(image.metadata.width==160&&image.metadata.height==96,"source dimensions");require(image.quality==PreviewQuality::full,"full quality");
        auto scaled=success(decoder.decode(fixture(name),40));require(std::max(scaled.frame->width,scaled.frame->height)==40,"bounded pixels");require(scaled.quality==PreviewQuality::scaled&&scaled.metadata.full_source_quality,"scaled full source");}});
    test("EXIF eight orientations and metadata",[]{ImageDecoder decoder;for(unsigned orientation=1;orientation<=8;++orientation){auto path=fixture((L"generated/orientation-"+std::to_wstring(orientation)+L".jpg").c_str());
        auto image=success(decoder.decode(path));auto info=success(decoder.metadata(path));const auto w=orientation>=5?96u:160u,h=orientation>=5?160u:96u;
        require(image.frame->width==w&&image.frame->height==h,"oriented pixels");require(info.width==w&&info.height==h&&info.orientation==orientation,"oriented metadata");}});
    test("EXIF pixel transforms are applied once",[]{ImageDecoder decoder;const auto original=success(decoder.decode(fixture(L"generated/orientation-1.jpg"))).frame;
        for(unsigned orientation=2;orientation<=8;++orientation){const auto frame=success(decoder.decode(fixture((L"generated/orientation-"+std::to_wstring(orientation)+L".jpg").c_str()))).frame;
            for(const auto point:{std::pair{20u,20u},std::pair{130u,20u},std::pair{20u,70u},std::pair{130u,70u}}){auto [x,y]=point;unsigned dx=x,dy=y;
                switch(orientation){case 2:dx=original->width-1-x;break;case 3:dx=original->width-1-x;dy=original->height-1-y;break;case 4:dy=original->height-1-y;break;
                case 5:dx=y;dy=x;break;case 6:dx=original->height-1-y;dy=x;break;case 7:dx=original->height-1-y;dy=original->width-1-x;break;case 8:dx=y;dy=original->width-1-x;break;}
                for(unsigned c=0;c<3;++c)require(std::abs(int(original->bgra[y*original->stride+x*4+c])-int(frame->bgra[dy*frame->stride+dx*4+c]))<5,"EXIF transformed pixel");}}});
    test("premultiplied pixels and straight duplicate input",[]{ImageDecoder decoder;auto image=success(decoder.decode(fixture(L"generated/transparent.png")));require(image.frame->premultiplied,"display alpha");
        auto scaled=success(resize_frame(*image.frame,32,32,false));require(scaled->valid()&&!scaled->premultiplied,"straight duplicate pixels");
        for(std::size_t p=0;p<image.frame->bgra.size();p+=4)for(unsigned c=0;c<3;++c)require(image.frame->bgra[p+c]<=image.frame->bgra[p+3],"premultiplied channels");});
    test("GIF disposal transparency random access",[]{ImageDecoder decoder;auto image=success(decoder.decode(fixture(L"disposal.gif")));auto animation=image.animation;require(animation&&animation->frame_count()==4,"four frames");require(animation->total_plays()==0,"infinite loops");
        const std::uint32_t r=0xffff0000,b=0xff0000ff,g=0xff00ff00,c=0;const std::uint32_t expected[4][12]={{r,c,c,c,r,c,c,c,r,c,c,c},{r,b,b,c,r,b,b,c,r,c,c,c},{g,c,c,c,g,c,c,c,g,c,c,c},{r,c,c,c,r,c,c,c,r,c,c,b}};
        for(auto index:{0u,1u,2u,3u,0u,3u,1u,2u}){auto frame=success(animation->frame(index));require(frame->bgra.size()==sizeof(expected[index]),"GIF byte count");require(std::memcmp(frame->bgra.data(),expected[index],sizeof(expected[index]))==0,"GIF composition");}
        require(animation->delay_seconds(3)==.1,"default GIF delay");});
    test("GIF finite plays and damaged tails",[]{ImageDecoder decoder;auto once=success(decoder.decode(fixture(L"once.gif")));require(!once.animation||once.animation->total_plays()==1,"once");
        auto finite=success(decoder.decode(fixture(L"finite-loop.gif")));require(finite.animation&&finite.animation->total_plays()==2,"repeat count");
        for(auto name:{L"damaged-frame.gif",L"damaged-second.gif"}){auto image=success(decoder.decode(fixture(name)));require(image.frame&&image.animation,"valid first frame");auto bad=image.animation->frame(image.animation->frame_count()-1);require(!bad&&bad.error->kind==MediaErrorKind::corrupt_file,"damaged tail classification");require(success(image.animation->frame(0))->valid(),"recover first frame");}});
    test("cancellation missing files and RAW quality",[]{ImageDecoder decoder;std::stop_source stop;stop.request_stop();auto cancelled=decoder.decode(fixture(L"generated/quadrants.jpg"),0,stop.get_token());require(!cancelled&&cancelled.error->kind==MediaErrorKind::cancelled,"cancelled decode");
        auto missing=decoder.decode(fixture(L"missing.png"));require(!missing&&missing.error->kind==MediaErrorKind::file_missing,"missing file");auto raw=decoder.decode(fixture(L"linear.dng"));
        if(raw)require(raw.value.metadata.full_source_quality||raw.value.quality==PreviewQuality::unverified||raw.value.quality==PreviewQuality::embedded_preview,"RAW quality honest");
        else require(raw.error->kind==MediaErrorKind::raw_codec_missing||raw.error->kind==MediaErrorKind::corrupt_file,"RAW codec classification");});
    test("image cache invalidation and independent thumbnail result",[]{ImageDecoder decoder;const auto path=fixture(L"generated/quadrants.png");auto first=success(decoder.decode(path));auto cached=success(decoder.decode(path));require(first.frame==cached.frame,"main cache hit");
        auto thumb=success(decoder.thumbnail(path,24));require(thumb->width==24,"thumbnail size");require(success(decoder.decode(path)).frame==first.frame,"thumbnail retains main cache");decoder.invalidate(path);require(success(decoder.decode(path)).frame!=first.frame,"invalidated cache");});
    const auto capability=media_capabilities();
    if(capability.media_foundation){
        test("MF metadata seek pixels and rotation",[]{for(auto name:{L"generated/h264-audio.mp4",L"generated/rotated.mov"}){auto path=fixture(name);auto metadata=success(read_video_metadata(path));
            const bool rotated=path.extension()==L".mov";require(metadata.width==(rotated?96u:160u)&&metadata.height==(rotated?160u:96u),"video metadata size");require(metadata.duration_seconds>1.9&&metadata.duration_seconds<2.1,"video duration");
            for(double position:{0.0,.2,.6,1.4,1.8}){auto frame=success(extract_video_frame(path,position,160));require(frame->width==metadata.width&&frame->height==metadata.height,"video frame orientation");require(frame->timestamp_seconds>=position-.00001,"decode forward to target");}}});
        test("MF errors cancellation and installed HEVC capability",[]{for(auto name:{L"generated/audio-only.mp4",L"generated/damaged.mp4"})require(!read_video_metadata(fixture(name)),"bad video rejected");
            std::stop_source stop;stop.request_stop();auto cancelled=extract_video_frame(fixture(L"generated/h264-audio.mp4"),1,160,stop.get_token());require(!cancelled&&cancelled.error->kind==MediaErrorKind::cancelled,"cancelled video");
            auto hevc=extract_video_frame(fixture(L"generated/hevc.mp4"),.3,160);if(!hevc){require(hevc.error->kind==MediaErrorKind::codec_missing||hevc.error->kind==MediaErrorKind::unsupported_format,"HEVC missing capability classified");std::cout<<"INFO HEVC system extension unavailable"<<std::endl;}else require(hevc.value->valid(),"HEVC pixels");});
        test("MF rotation transforms the same encoded frame once",[]{auto original=success(extract_video_frame(fixture(L"generated/h264-audio.mp4"),.5,160));auto rotated=success(extract_video_frame(fixture(L"generated/rotated.mov"),.5,160));auto meta=success(read_video_metadata(fixture(L"generated/rotated.mov")));
            double error{};std::size_t count{};for(unsigned y=4;y<original->height-4;y+=7)for(unsigned x=4;x<original->width-4;x+=7){unsigned dx{},dy{};if(meta.rotation==90){dx=y;dy=original->width-1-x;}else{dx=original->height-1-y;dy=x;}
                for(unsigned c=0;c<3;++c){error+=std::abs(int(original->bgra[y*original->stride+x*4+c])-int(rotated->bgra[dy*rotated->stride+dx*4+c]));++count;}}
            require(error/count<4,"video pixel rotation exactly once");});
    }else test("missing MF is actionable",[&]{require(capability.error&&capability.error->kind==MediaErrorKind::media_feature_pack_missing,"missing framework classification");});
    if(capability.media_engine){
        test("Media Engine paused first frame seek playback and generation",[]{ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;D3D_FEATURE_LEVEL level{};
            auto hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&device,&level,&context);require(SUCCEEDED(hr),"WARP device");
            std::atomic<unsigned> notifications{};VideoPlayer player;require(!player.initialize(device.Get(),[&]{++notifications;}),"initialize engine");require(!player.open(fixture(L"generated/h264-audio.mp4"),41,false),"open engine");
            pump_wait(player,[](const auto& s){return s.ready&&s.first_frame_ready;});require(!player.snapshot().playing&&player.snapshot().generation==41,"paused first frame");
            D3D11_TEXTURE2D_DESC desc{};desc.Width=160;desc.Height=96;desc.MipLevels=1;desc.ArraySize=1;desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;desc.SampleDesc.Count=1;desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
            ComPtr<ID3D11Texture2D> texture;require(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&texture)),"video texture");ComPtr<IDXGISurface> surface;require(SUCCEEDED(texture.As(&surface)),"surface");RECT target{0,0,160,96};require(SUCCEEDED(player.transfer_current_frame(surface.Get(),target)),"paused transfer");
            player.seek(.8);pump_wait(player,[](const auto& s){return !s.seeking&&s.position>=.79;});require(!player.snapshot().playing,"paused seek");require(SUCCEEDED(player.transfer_current_frame(surface.Get(),target)),"seek transfer");
            player.set_muted(true);player.set_volume(.3);player.play();pump_wait(player,[](const auto& s){return s.playing&&s.position>.85;});player.set_visible(false);pump_wait(player,[](const auto& s){return !s.playing;});
            player.set_visible(true);pump_wait(player,[](const auto& s){return s.playing;});
            const auto before_reset=player.snapshot().position;require(!player.reset_device(device.Get()),"playing device reset");pump_wait(player,[&](const auto& s){return s.playing&&!s.seeking&&s.position>=before_reset-.05;});
            player.pause();require(!player.snapshot().playing,"pause");
            require(!player.reset_device(device.Get()),"device reset");pump_wait(player,[](const auto& s){return s.ready&&s.first_frame_ready&&!s.seeking;});require(!player.snapshot().playing,"restore paused intent");
            player.seek(1.8);pump_wait(player,[](const auto& s){return !s.seeking&&s.position>=1.79;});player.play();pump_wait(player,[](const auto& s){return s.ended;});player.play();pump_wait(player,[](const auto& s){return s.playing&&!s.ended&&s.position<.6;});player.pause();
            require(!player.open(fixture(L"generated/rotated.mov"),42,false),"new generation");pump_wait(player,[](const auto& s){return s.generation==42&&s.ready&&s.first_frame_ready;});require(!player.snapshot().playing,"new generation paused");require(player.snapshot().width==96&&player.snapshot().height==160,"playback orientation");
            player.stop();require(player.snapshot().path.empty()&&!player.snapshot().ready,"stop generation");require(notifications>0,"notifications");});
        test("Media Engine hardware frame server when available",[]{ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;
            auto hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT|D3D11_CREATE_DEVICE_VIDEO_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context);
            if(FAILED(hr)){std::cout<<"INFO hardware video device unavailable; WARP path tested"<<std::endl;return;}
            VideoPlayer player;require(!player.initialize(device.Get(),[]{}),"hardware initialization");require(!player.open(fixture(L"generated/h264-audio.mp4"),50,false),"hardware open");pump_wait(player,[](const auto& s){return s.ready&&s.first_frame_ready;});
            D3D11_TEXTURE2D_DESC desc{};desc.Width=160;desc.Height=96;desc.MipLevels=1;desc.ArraySize=1;desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;desc.SampleDesc.Count=1;desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
            ComPtr<ID3D11Texture2D> target;require(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&target)),"hardware texture");ComPtr<IDXGISurface> surface;require(SUCCEEDED(target.As(&surface)),"hardware surface");RECT rectangle{0,0,160,96};require(SUCCEEDED(player.transfer_current_frame(surface.Get(),rectangle)),"hardware frame transfer");
            desc.Usage=D3D11_USAGE_STAGING;desc.BindFlags=0;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Texture2D> staging;require(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&staging)),"readback texture");context->CopyResource(staging.Get(),target.Get());D3D11_MAPPED_SUBRESOURCE mapped{};require(SUCCEEDED(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped)),"readback");
            bool color=false;for(unsigned y=0;y<96&&!color;++y){const auto* row=static_cast<const std::uint8_t*>(mapped.pData)+y*mapped.RowPitch;for(unsigned x=0;x<160;++x)if(row[x*4]>30||row[x*4+1]>30||row[x*4+2]>30){color=true;break;}}context->Unmap(staging.Get(),0);require(color,"decoded pixels in GPU surface");});
    }
    std::cout<<"Media tests: "<<passed<<" passed, "<<failed<<" failed"<<std::endl;
    if(SUCCEEDED(com))CoUninitialize();return failed?1:0;
}
