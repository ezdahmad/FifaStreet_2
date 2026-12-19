// Standalone harness. Link settings.cpp and the four ImGui core objects.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <imgui.h>
#include <fstream>
#include "app/app.h"
#include "core/log.h"
#include "gpu/video_menu.inc"
#undef NDEBUG
#include <cassert>
void logx::Write(Level, const char*, ...) {}
namespace app {
const GameInfo kGame={.settings="video-menu-test.toml"};
std::filesystem::path ExeDir(){return std::filesystem::temp_directory_path()/("fs2-test-"+std::to_string(GetCurrentProcessId()));}
void* Window(){return nullptr;}
void ApplyDisplay(){}
std::recursive_mutex& UiLock(){static std::recursive_mutex m;return m;}
}
int main(){
    using namespace app;
    using namespace app::video;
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
    hit(Down);hit(Down);hit(Right);assert(draft.interp&&!Get().interp);
    hit(Down);hit(Down);hit(Right);assert(!Enabled(Sync));hit(Up);assert(row==Frames);
    hit(Up);hit(Up);hit(Up);assert(row==Test);
    hit(Accept);assert(Get().interp&&deadline);deadline=1;frame();assert(!deadline&&!Get().interp);
    hit(Accept);fail=true;frame();assert(!deadline&&!Get().interp&&!fail);
    hit(Accept);hit(Back);assert(!deadline&&!Get().interp);
    hit(Accept);VideoDisplayFailed();frame();assert(!deadline&&!Get().interp);
    hit(Accept);hit(Accept);assert(active);deadline-=1;hit(Accept);assert(Get().interp&&!active);
    Get()={};Load();assert(Get().interp&&Get().buttons[8]=="y");
    std::ifstream stream(file);std::string text((std::istreambuf_iterator<char>(stream)),{});stream.close();
    assert(text.find("custom = 73")!=std::string::npos);
    std::ofstream(file)<<"bad toml";assert(!SaveVideo()&&std::filesystem::file_size(file)==8);
    std::filesystem::remove(file);std::filesystem::remove(dir);
    ImGui::DestroyContext();puts("Navigation, timeout, failure, cancel, save, reload and custom settings passed");
}
