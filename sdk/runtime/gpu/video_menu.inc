// Called on the render thread under UiLock. Pad polling is on the guest thread.
#include "core/input.h"
#include <atomic>
#include <algorithm>
#include <cmath>
namespace app {
namespace video {
enum Action : unsigned { Up=1,Down=2,Left=4,Right=8,Accept=16,Back=32 };
static std::atomic<bool> request{}, active{}, release{}, displayFailed{};
static std::atomic<unsigned> held{}, presses{};
static unsigned vendor;
static bool supportedVRR;
static Settings draft, saved;
static int row;
static double deadline;
static std::string message;
static std::vector<Mode> modes;
static std::vector<std::string> engines;
static std::vector<std::string> aaModes;
static unsigned sampleMask;

// Use the same hardware fallback in the renderer and the menu.
static unsigned RasterSamples(const Settings& s) {
    if(s.upscaler!="off")return 1;
    if(s.anti_aliasing=="msaa8" && (sampleMask&8))return 8;
    // An unsupported count falls back to the next lower one.
    const bool four=s.anti_aliasing=="msaa8" || s.anti_aliasing=="msaa4";
    if(four && (sampleMask&4))return 4;
    if((four || s.anti_aliasing=="msaa2") && (sampleMask&2))return 2;
    return 1;
}

static std::string AaName(const Settings& s) {
    if(s.upscaler!="off")return "Managed by upscaler";
    if(s.anti_aliasing=="smaa")return "SMAA 1x";
    unsigned n=RasterSamples(s);
    if(n>1)return "MSAA "+std::to_string(n)+"x";
    return "Off";
}

static void Options() {
    modes.clear();
    auto desktop=Desktop();
    MONITORINFOEXW mon{};
    mon.cbSize=sizeof(mon);
    GetMonitorInfoW(MonitorFromWindow((HWND)Window(),MONITOR_DEFAULTTOPRIMARY),&mon);
    DEVMODEW dm{};
    dm.dmSize=sizeof(dm);
    for (DWORD i=0;EnumDisplaySettingsW(mon.szDevice,i,&dm);++i) {
        unsigned w=dm.dmPelsWidth,h=dm.dmPelsHeight;
        if (dm.dmBitsPerPel!=32 || w<960 || h<540 || w>desktop.width || h>desktop.height ||
            (dm.dmDisplayFlags & DM_INTERLACED) || (w*9!=h*16 && w*3!=h*4 && w*10!=h*16 &&
            (w!=desktop.width || h!=desktop.height))) continue;
        modes.push_back({w,h});
    }
    modes.push_back(desktop);
    std::sort(modes.begin(),modes.end(),[](Mode a,Mode b){return a.width!=b.width?a.width<b.width:a.height<b.height;});
    modes.erase(std::unique(modes.begin(),modes.end(),[](Mode a,Mode b){return a.width==b.width&&a.height==b.height;}),modes.end());
    modes.insert(modes.begin(),{});
    engines={"off"};
    aaModes={"off","smaa"};
    for(unsigned n:{2u,4u,8u})if(sampleMask&n)aaModes.push_back("msaa"+std::to_string(n));
    auto has=[](const char* name){std::error_code ec;return std::filesystem::is_regular_file(ExeDir()/name,ec);};
    if (vendor==0x10de && has("nvngx_dlss.dll")) engines.push_back("dlss");
    if (has("amd_fidelityfx_loader_dx12.dll") && has("amd_fidelityfx_upscaler_dx12.dll")) engines.push_back("fsr");
    if (has("libxess.dll")) engines.push_back("xess");
}
static void Apply(const Settings& s) {
    Settings& g=Get();
    bool resize=g.display_mode!=s.display_mode || g.width!=s.width || g.height!=s.height;
    if(resize){g.display_mode=s.display_mode; g.width=s.width; g.height=s.height;}
    std::atomic_ref<bool>(g.interp).store(s.interp); g.vsync=s.vsync; g.vrr=s.vrr;
    g.anti_aliasing=s.anti_aliasing;
    g.aniso=s.aniso; g.render_percent=s.render_percent;
    g.upscaler=s.upscaler; g.upscaler_mode=s.upscaler_mode; g.upscaler_sharpness=s.upscaler_sharpness;
    if (resize) ApplyDisplay();
    LOGR("Display: %ux%u, scale %u, interpolation %d, vsync %d, VRR %d, AF %u, %s %s",
        s.width,s.height,s.render_percent,s.interp,s.vsync,s.vrr,s.aniso,s.upscaler.c_str(),s.upscaler_mode.c_str());
}
static void Close() {
    deadline=0; release=true; active=false;
}
template<class T> static T Cycle(const std::vector<T>& list,T item,int step) {
    auto pos=std::find(list.begin(),list.end(),item);
    if (pos==list.end()) return step>0?list.front():list.back();
    return list[(int(pos-list.begin())+step+int(list.size()))%int(list.size())];
}
// The menu lists only what has an effect with the other choices made.
enum Row { ModeRow,Resolution,Frames,SyncRow,AntiAlias,Upscale,Quality,Sharpness,Scale,Filter,Test,Count };
static bool Visible(int i){
    if(i==AntiAlias||i==Scale)return draft.upscaler=="off";
    if(i==Quality)return draft.upscaler!="off";
    if(i==Sharpness)return draft.upscaler=="fsr";
    return true;
}
static void Change(int d) {
    auto& s=draft;
    switch(row){
    case ModeRow:s.display_mode=DisplayMode((int(s.display_mode)+3+d)%3);break;
    case Resolution:{
        int n=int(modes.size()),i=0;
        for(int j=0;j<n;j++)if(modes[j].width==s.width&&modes[j].height==s.height)i=j;
        auto m=modes[(i+n+d)%n];s.width=m.width;s.height=m.height;break;}
    case Frames:s.interp=!s.interp;break;
    case SyncRow:{
        std::vector<Sync> all{Sync::VSync,Sync::Off};
        if(supportedVRR || s.vrr)all.insert(all.begin()+1,Sync::Variable);
        Sync next=Cycle(all,SyncOf(s),d);
        s.vrr=next==Sync::Variable;
        // VSync is what remains if VRR is later turned off in the file.
        s.vsync=next!=Sync::Off;
        break;
    }
    case AntiAlias:{
        unsigned n=RasterSamples(s);
        std::string current=n>1 ? "msaa"+std::to_string(n) : s.anti_aliasing=="smaa" ? "smaa" : "off";
        s.anti_aliasing=Cycle(aaModes,current,d);
        break;
    }
    case Upscale:
        s.upscaler=Cycle(engines,s.upscaler,d);
        if(s.upscaler=="dlss" && s.upscaler_mode=="native")s.upscaler_mode="quality";
        break;
    case Quality:
        if(s.upscaler=="dlss")s.upscaler_mode=Cycle<std::string>({"quality","balanced","performance"},s.upscaler_mode,d);
        else s.upscaler_mode=Cycle<std::string>({"native","quality","balanced","performance"},s.upscaler_mode,d);
        break;
    case Sharpness:s.upscaler_sharpness=std::clamp(int(s.upscaler_sharpness)+10*d,0,100);break;
    case Scale:s.render_percent=Cycle<unsigned>({50,66,75,85,100,125,150},s.render_percent,d);break;
    case Filter:s.aniso=Cycle<unsigned>({0,2,4,8,16},s.aniso,d);break;
    }
}
static void Draw(double now) {
    auto& s=draft;
    const char* names[]={"Display mode","Resolution","Frame rate","Screen sync",
        "Anti-aliasing","Upscaler","Upscaler quality","FSR sharpness","Render scale","Texture filtering","Apply & Save"};
    const double hz=RefreshHz();
    const Sync sync=SyncOf(s);
    const std::string screen=std::to_string(std::lround(hz))+" Hz";
    std::string tips[]={"Borderless uses the desktop. Windowed opens a resizable window.",
        "Borderless mode fits the resolution to your desktop. Render scale still applies.",
        "Smooth draws a picture for each refresh of your screen. The game's speed stays the same.",
        sync==Sync::VSync?"No tearing. Frame rate sets how many pictures are made, VSync when they appear.":
        sync==Sync::Variable?"Your screen waits for each picture. Turn it on in the monitor and graphics driver first.":
        "Lowest delay, but the picture can tear.",
        (sampleMask&4)?"Try MSAA 4x for smoother edges or SMAA 1x for lower GPU load.":"Choose SMAA 1x for a lightweight smoothing filter.",
        "Draws fewer pixels and rebuilds the rest. It also smooths edges.",
        "Native keeps full resolution. Other modes reduce GPU load.",
        "Adjust the sharpening pass for FSR.",
        "Higher is sharper, lower is faster.",
        "Sharpens surfaces viewed at an angle, especially the pitch.",
        "Preview your changes, then confirm within 15 seconds to save."};
    // 60 pictures cannot be spread evenly over a screen that is not a multiple of 60 Hz.
    if(!s.interp && s.fps_cap==60 && sync==Sync::VSync && hz>0 && !Multiple(hz))
        tips[Frames]=tips[SyncRow]="60 FPS does not divide evenly into "+screen+" with VSync, so motion looks uneven. Choose Smooth or G-SYNC / FreeSync.";
    auto cap=[](std::string v){if(!v.empty())v[0]=char(std::toupper((unsigned char)v[0]));return v;};
    std::string vals[]={
        s.display_mode==DisplayMode::Fullscreen?"Fullscreen":s.display_mode==DisplayMode::Borderless?"Borderless":"Windowed",
        s.width&&s.height?std::to_string(s.width)+" x "+std::to_string(s.height):"Desktop",
        s.interp?"Smooth ("+std::to_string(PictureRate(Interpolated(sync,hz),hz))+" FPS)":s.fps_cap==60?"Original (60 FPS)":"Original",
        sync==Sync::VSync?"VSync":sync==Sync::Variable?"G-SYNC / FreeSync":"Off",
        AaName(s),
        s.upscaler=="fsr"?"AMD FSR":s.upscaler=="dlss"?"NVIDIA DLSS":s.upscaler=="xess"?"Intel XeSS":"Off",
        cap(s.upscaler_mode),std::to_string(s.upscaler_sharpness)+"%",
        std::to_string(s.render_percent)+"%",s.aniso?std::to_string(s.aniso)+"x":"Game default",""};
    auto* dl=ImGui::GetForegroundDrawList();
    auto size=ImGui::GetIO().DisplaySize;
    float k=std::min(size.x/980.f,size.y/740.f);
    if(k<=0)return;
    constexpr float kPanel=675;  // up to nine rows
    float x=(size.x-900*k)/2, y=(size.y-kPanel*k)/2;
    auto at=[&](float a,float b){return ImVec2(x+k*a,y+k*b);};
    auto box=[&](float a,float b,float w,float h,ImU32 c){dl->AddRectFilled(at(a,b),at(a+w,b+h),c);};
    constexpr auto ink=IM_COL32(22,24,23,255), white=IM_COL32(255,254,247,255),gold=IM_COL32(255,201,36,255);
    auto label=[&](float a,float b,float h,ImU32 c,std::string t,bool right=false){
        auto* f=ImGui::GetFont();auto pt=at(a,b);
        if(right)pt.x-=f->CalcTextSizeA(k*h,10000,0,t.c_str()).x;
        dl->AddText(f,k*h,pt,c,t.c_str());
    };
    auto button=[&](float cx,float cy,bool accept){
        auto center=at(cx,cy);
        dl->AddCircleFilled(at(cx,cy+1),20*k,IM_COL32(0,0,0,215));
        // Offset concentric highlights give the face a rounded, glossy edge.
        for(int i=0;i<=18;++i){
            float t=i/18.f;
            auto face=accept?IM_COL32(2+int(45*t),95+int(142*t),12+int(46*t),255)
                            :IM_COL32(140+int(115*t),10+int(60*t),9+int(47*t),255);
            dl->AddCircleFilled(at(cx-2*t,cy-5*t),(17-9*t)*k,face);
        }
        const char* glyph=accept?"A":"B";
        auto* font=ImGui::GetFont();
        auto extent=font->CalcTextSizeA(27*k,10000,0,glyph);
        dl->AddText(font,27*k,{center.x-extent.x/2,center.y-extent.y/2},white,glyph);
    };
    auto prompts=[&](float left,float cy,const char* yes,const char* no){
        button(left+20,cy,true);
        label(left+49,cy-13,25,white,yes);
        button(left+170,cy,false);
        label(left+199,cy-13,25,white,no);
    };
    dl->AddRectFilled({0,0},size,IM_COL32(8,11,14,182));
    box(0,0,900,kPanel,IM_COL32(243,241,231,252));box(0,0,900,92,ink);box(0,0,10,92,gold);
    label(36,20,46,white,"DISPLAY & GRAPHICS");label(862,34,22,gold,"REMADE",true);
    int shown=0;
    for(int i=0;i<Count;i++){
        if(!Visible(i))continue;
        const bool apart=i==Test || (i>=AntiAlias && !Visible(i-1) ? i==Upscale : i==AntiAlias);
        float v=107+(i==Test?8:shown++)*47+(i>=AntiAlias?12:0)+(i==Test?12:0);
        bool sel=i==row;
        if(sel){box(18,v,864,46,ink);box(18,v,8,46,gold);}
        else if(apart)box(36,v-6,828,1,0x55333333);
        auto color=sel?white:ink;
        label(42,v+8,31,color,names[i]);
        if(i==Test)label(855,v+11,24,sel?gold:ink,"Confirm on next screen",true);
        else label(855,v+9,29,sel?gold:color,sel?"<   "+vals[i]+"   >":vals[i],true);
    }
    // Keep contextual help separate from the selectable Apply & Save row.
    const bool status = !message.empty();
    const char* note = status ? message.c_str() : tips[row].c_str();
    box(0,559,900,54,IM_COL32(232,230,219,255));
    box(0,559,900,1,0x55333333);
    box(36,572,84,28,status ? ink : gold);
    const char* badge=status?"STATUS":"NOTES";
    label(78-ImGui::GetFont()->CalcTextSizeA(18*k,10000,0,badge).x/(2*k),
          577,18,status ? white : ink,badge);
    const float wrap=726*k;
    auto* font=ImGui::GetFont();
    float height=font->CalcTextSizeA(21*k,10000,wrap,note).y;
    dl->AddText(font,21*k,at(138,586-height/(2*k)),status ? IM_COL32(155,40,18,255) : ink,
                note,nullptr,wrap);
    box(0,613,900,62,ink);
    prompts(36,644,"Select","Cancel");
    if(deadline){
        box(0,0,900,kPanel,IM_COL32(0,0,0,170));box(68,224,764,228,ink);box(68,224,764,6,gold);
        label(105,254,43,white,"Save these settings?");
        label(105,323,27,gold,"Reverting in "+std::to_string(int(ceil(deadline-now)))+" seconds");
        prompts(105,399,"Save","Revert");
    }
}
static void Frame(bool& failed,std::string& key,bool tearing){
    double now=GetTickCount64()/1000.;
    if(request.exchange(false)&&!active){
        supportedVRR=tearing;
        draft=saved=Get();row=0;deadline=0;message.clear();Options();
        // A opened the row. Wait for its release before treating A as an edit.
        presses=0;held=Accept;release=false;active=true;
        LOGR("Display: opened with %u upscaler choices",unsigned(engines.size()));
    }
    if(!active)return;
    auto reset=[&](const Settings& s){
        if(failed){failed=false;key.clear();}
        Apply(s);
    };
    unsigned keys=presses.exchange(0);
    if(ImGui::IsKeyPressed(ImGuiKey_Escape,false))keys|=Back;
    if(!Get().keyboard || Get().keyboard_port!=1){
        if(ImGui::IsKeyPressed(ImGuiKey_Enter,false))keys|=Accept;
        if(ImGui::IsKeyPressed(ImGuiKey_UpArrow))keys|=Up;
        if(ImGui::IsKeyPressed(ImGuiKey_DownArrow))keys|=Down;
        if(ImGui::IsKeyPressed(ImGuiKey_LeftArrow))keys|=Left;
        if(ImGui::IsKeyPressed(ImGuiKey_RightArrow))keys|=Right;
    }
    if(deadline){
        if(failed || displayFailed || now>=deadline || (keys&Back)){
            message=displayFailed?"Fullscreen mode unavailable. Changes reverted.":failed?"Graphics mode unavailable. Changes reverted.":"Previous settings restored.";
            reset(saved);deadline=0;
        }else if((keys&Accept) && deadline-now<14.65){
            if(SaveVideo()){LOGR("Display: settings saved");Close();return;}
            reset(saved);deadline=0;message="Could not save settings.toml. Changes reverted.";
        }
    }else if(keys&Back){Close();return;}
    else if(keys){
        message.clear();
        if(keys&(Up|Down)){
            do{row=(row+Count+((keys&Up)?-1:1))%Count;}while(!Visible(row));
        }else if(row==Test){
            if(keys&Accept){
                displayFailed=false;reset(draft);deadline=now+15;
            }
        }else if(keys&(Left|Right|Accept))Change((keys&Left)?-1:1);
    }
    Draw(now);
}
} // namespace video
void VideoDisplayFailed(){video::displayFailed=true;}
void OpenVideo(){video::request=true;}
bool VideoPad(int port,input::Pad& p) {
    using namespace video;
    if(!active && !release)return false;
    if(port==0){
        unsigned m=p.buttons&15;
        if(p.lx<-16000)m|=Left;
        if(p.lx>16000)m|=Right;
        if(p.ly>16000)m|=Up;
        if(p.ly<-16000)m|=Down;
        if(p.analog[0]>50)m|=Accept;
        if(p.analog[1]>50 || (p.buttons&48))m|=Back;
        unsigned old=held.exchange(m);
        if(active) presses.fetch_or(m&~old);
        else if(!m) release=false;
    }
    bool connected=p.connected;p={};p.connected=connected;
    return true;
}
} // namespace app
