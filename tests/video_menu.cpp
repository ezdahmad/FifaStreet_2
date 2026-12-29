// Standalone harness. Link settings.cpp and the four ImGui core objects.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <imgui.h>
#include <fstream>
#include "app/app.h"
#include "core/log.h"
#include "gpu/raster_size.h"
#include "gpu/video_menu.inc"
#undef NDEBUG
#include <cassert>
void logx::Write(Level, const char*, ...) {}
namespace app {
const GameInfo kGame={.settings="video-menu-test.toml"};
std::filesystem::path ExeDir(){return std::filesystem::temp_directory_path()/("fs2-test-"+std::to_string(GetCurrentProcessId()));}
void* Window(){return nullptr;}
void ApplyDisplay(){}
uint32_t RefreshRate(){return 60;}
double RefreshHz(){return 60;}
std::recursive_mutex& UiLock(){static std::recursive_mutex m;return m;}
}
int main(){
    auto checkSize = [](gpu::RasterSize size, unsigned w, unsigned h) {
        assert(size.w == w && size.h == h);
    };
    checkSize(gpu::RasterDimensions(640, 480, 4.5f, true), 3840, 2160);
    checkSize(gpu::RasterDimensions(640, 480, 5.625f, true), 4800, 2700);
    checkSize(gpu::RasterDimensions(640, 480, 6.75f, true), 5760, 3240);
    checkSize(gpu::RasterDimensions(640, 480, 1.5f, false), 960, 720);
    checkSize(gpu::RasterDimensions(640, 480, 1.5f, true), 1280, 720);
    checkSize(gpu::RasterDimensions(256, 256, 1.5f, false), 384, 384);
    assert(gpu::GlowScale(6.75f) == 3.375f && gpu::GlowScale(4.5f) == 2.25f && gpu::GlowScale(2.25f) == 2.25f);
    for (float scale = 0.5f; scale < 20; scale += 0.125f) {
        // console pixels at the right edge no host pixel's centre is covered in
        const auto strip = [](float s) { return std::round(0.53125f * s) / s; };
        const float glow = gpu::GlowScale(scale);
        assert(glow == scale || (glow >= 2 && glow <= 4 && glow < scale));
        assert(std::fabs(strip(glow) - strip(scale)) < 1e-5f);
    }
    using namespace app;
    using namespace app::video;
    // An oversized setting from another display must not overwrite the saved mode.
    auto desktop=Desktop();
    assert(desktop.width && desktop.height);
    Get().width=desktop.width*2;
    Get().height=desktop.height*2;
    assert(Output().width==desktop.width && Output().height==desktop.height);
    Get().render_percent=150;
    assert(RenderScale(desktop.height)==1.5f);
    Get().display_mode=DisplayMode::Windowed;
    assert(Output().width==desktop.width*2);
    Get().display_mode=DisplayMode::Fullscreen;
    assert(Output().height==desktop.height*2);
    Get().display_mode=DisplayMode::Borderless;
    Get().height=desktop.height;
    assert(Output().width==desktop.width && Output().height==(desktop.height+1)/2);
    Get().width=640; Get().height=480;
    assert(Output().width==640 && Output().height==480);
    Get()={};
    auto dir=ExeDir();
    if(!std::filesystem::create_directory(dir))return 2;
    auto file=dir/kGame.settings;
    std::ofstream(file)<<"custom = 73\n[buttons]\na='y'\n";
    ImGui::CreateContext();
    auto& io=ImGui::GetIO();io.DisplaySize={1920,1080};io.IniFilename=nullptr;
    io.Fonts->AddFontDefault();io.Fonts->Build();
    bool fail=false;std::string key;
    auto frame=[&](){ImGui::NewFrame(); Frame(fail,key,true);ImGui::Render();};
    auto hit=[&](unsigned code){
        input::Pad p{true};p.buttons=code&15;p.analog[0]=(code==Accept)*255;p.analog[1]=(code==Back)*255;
        VideoPad(0,p);assert(!p.buttons&&!p.analog[0]&&!p.analog[1]);frame();
        p={true};VideoPad(0,p);frame();
    };
    OpenVideo();frame();assert(active&&row==ModeRow);
    hit(Accept);assert(draft.display_mode==saved.display_mode);
    // Simulate a GPU with 2x and 4x support. Don't expose unsupported 8x.
    assert(draft.anti_aliasing=="msaa4" && AaName(draft)=="Off" && RasterSamples(draft)==1);
    sampleMask=2;
    assert(AaName(draft)=="MSAA 2x" && RasterSamples(draft)==2);
    sampleMask=2|4;
    assert(AaName(draft)=="MSAA 4x" && RasterSamples(draft)==4);
    Options();
    engines={"off","dlss","fsr","xess"};
    assert((aaModes==std::vector<std::string>{"off","smaa","msaa2","msaa4"}));
    row=AntiAlias;
    hit(Left);assert(AaName(draft)=="MSAA 2x");
    hit(Left);assert(AaName(draft)=="SMAA 1x");
    hit(Right);assert(AaName(draft)=="MSAA 2x");
    hit(Right);assert(AaName(draft)=="MSAA 4x");
    hit(Right);assert(AaName(draft)=="Off"&&!Visible(Quality)&&Visible(Scale));
    row=Upscale;hit(Right);assert(draft.upscaler=="dlss"&&draft.upscaler_mode=="quality"&&!Visible(AntiAlias)&&!Visible(Scale)&&!Visible(Sharpness));
    row=Quality;hit(Left);assert(draft.upscaler_mode=="performance");
    row=Upscale;hit(Left);assert(Visible(AntiAlias)&&draft.upscaler=="off");
    row=AntiAlias;hit(Right);assert(draft.anti_aliasing=="smaa");
    row=ModeRow;
    hit(Down);hit(Down);hit(Right);assert(draft.interp&&!Get().interp);
    // One row for VSync, VRR and off.
    hit(Down);assert(row==SyncRow&&SyncOf(draft)==Sync::VSync);
    hit(Right);assert(SyncOf(draft)==Sync::Variable);hit(Right);assert(SyncOf(draft)==Sync::Off&&!draft.vsync&&!draft.vrr);
    hit(Right);assert(SyncOf(draft)==Sync::VSync&&draft.vsync);
    supportedVRR=false;hit(Right);assert(SyncOf(draft)==Sync::Off);hit(Right);supportedVRR=true;
    hit(Up);hit(Up);hit(Up);hit(Up);assert(row==Test);
    hit(Accept);assert(Get().interp&&deadline);deadline=1;frame();assert(!deadline&&!Get().interp);
    hit(Accept);fail=true;frame();assert(!deadline&&!Get().interp&&!fail);
    hit(Accept);hit(Back);assert(!deadline&&!Get().interp);
    hit(Accept);VideoDisplayFailed();frame();assert(!deadline&&!Get().interp);
    hit(Accept);hit(Accept);assert(active);deadline-=1;hit(Accept);assert(Get().interp&&!active);
    Get()={};Load();assert(Get().anti_aliasing=="smaa"&&Get().interp&&Get().buttons[8]=="y");
    std::ifstream stream(file);std::string text((std::istreambuf_iterator<char>(stream)),{});stream.close();
    assert(text.find("custom = 73")!=std::string::npos);
    std::ofstream(file)<<"upscaler='dlss'\nupscaler_mode='native'\n";
    Get()={};Load();assert(Get().upscaler=="off"&&AaName(Get())=="MSAA 4x");
    std::ofstream(file)<<"upscaler='dlss'\nupscaler_mode='quality'\n";
    Get()={};Load();assert(Get().upscaler=="dlss"&&Get().upscaler_mode=="quality");
    std::ofstream(file)<<"anti_aliasing='off'\n";
    Get()={};Load();assert(AaName(Get())=="Off");
    std::ofstream(file)<<"upscaler='FSR3'\nupscaler_mode='ultra'\nanti_aliasing='x'\nrender_percent=0\nanisotropic_filtering=99\n";
    Get()={};Load();assert(Get().upscaler=="off"&&Get().upscaler_mode=="native"&&AaName(Get())=="MSAA 4x");
    assert(Get().render_percent==50&&Get().aniso==16);
    sampleMask=2|4|8;
    for(unsigned n:{2u,8u}){
        std::ofstream(file)<<"anti_aliasing='msaa"<<n<<"'\n";
        Get()={};Load();assert(RasterSamples(Get())==n);
    }
    // Get() still holds msaa8. Fall back one step at a time.
    sampleMask=2|4;assert(RasterSamples(Get())==4);
    sampleMask=2;assert(RasterSamples(Get())==2);
    sampleMask=0;assert(RasterSamples(Get())==1);
    // A broken line costs only itself. It is told once, and the file as it was is kept.
    const auto broken=dir/"video-menu-test.broken.toml";
    std::ofstream(file,std::ios::binary)<<"bad toml\nvolume=70\n";
    Get()={};const std::wstring told=Load();
    assert(Get().volume==70&&told.find(L"Line 1: bad toml")!=told.npos&&told.find(L"video-menu-test.broken.toml")!=told.npos);
    assert(std::filesystem::file_size(broken)==19&&Load().empty()&&Get().volume==70);
    std::ofstream(file,std::ios::binary)<<"bad toml";
    assert(SaveVideo()&&std::filesystem::file_size(broken)==8&&Load().empty());
    // One that can't be read is never written over.
    HANDLE locked=CreateFileW(file.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,0,nullptr);
    assert(locked!=INVALID_HANDLE_VALUE&&!SaveVideo()&&Load().empty());CloseHandle(locked);
    assert(SaveVideo());
    std::filesystem::remove(file);std::filesystem::remove(broken);std::filesystem::remove(dir);
    ImGui::DestroyContext();puts("Navigation, timeout, failure, cancel, save, reload and custom settings passed");
}
