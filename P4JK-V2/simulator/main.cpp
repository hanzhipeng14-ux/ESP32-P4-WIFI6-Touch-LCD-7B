#include "lvgl.h"
#include "gesture.hpp"
#include "launcher.hpp"
#include "v2_settings.hpp"
#include "v2_storage.hpp"
#include "v2_file_server.hpp"
#include "settings_pixels.h"
#include "v2_statusbar.hpp"
#include "v2_app.hpp"
#include "wifi_page.hpp"
#include <windows.h>
#include <cstdio>
#include <ctime>
namespace v2 { extern const std::tm *test_time; }
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>

extern "C" {
uint8_t backdrop[1024*600*3];
uint8_t sim_pixels[30607];
uint8_t tf_pixels[TF_GLYPH_BYTES];
}

namespace {
constexpr int W=1024,H=600;
uint8_t frame[H][W*3];
alignas(64) uint8_t buffer[W*3*50];
lv_point_t pointer{};
bool down;
HWND window;
BITMAPINFO bitmap{};
uint32_t ticks;

void flush(lv_display_t *d,const lv_area_t *area,uint8_t *data)
{
    const int bytes=lv_area_get_width(area)*3;
    for (int y=area->y1;y<=area->y2;++y,data+=bytes)
        std::memcpy(frame[y]+3*area->x1,data,bytes);
    if (window) {
        RECT r{area->x1,area->y1,area->x2+1,area->y2+1};
        InvalidateRect(window,&r,FALSE);
    }
    lv_display_flush_ready(d);
}

void read_pointer(lv_indev_t *,lv_indev_data_t *data)
{
    v2::gesture::contact(down ? 1 : 0,false);
    data->point=pointer;
    data->state=down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

LRESULT CALLBACK process(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        auto dc=BeginPaint(hwnd,&paint);
        SetDIBitsToDevice(dc,0,0,W,H,0,0,0,H,frame,&bitmap,DIB_RGB_COLORS);
        EndPaint(hwnd,&paint);
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_MOUSEMOVE:
        pointer={short(LOWORD(lp)),short(HIWORD(lp))};
        if (msg==WM_LBUTTONDOWN) { SetCapture(hwnd); down=true; }
        if (msg==WM_LBUTTONUP) { down=false; ReleaseCapture(); }
        if (msg!=WM_MOUSEMOVE) lv_indev_read(lv_indev_get_next(nullptr));
        return 0;
    case WM_CAPTURECHANGED: down=false; return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}

void run_window()
{
    SetProcessDPIAware();
    WNDCLASSW wc{};
    wc.hInstance=GetModuleHandleW(nullptr);
    wc.lpfnWndProc=process;
    wc.lpszClassName=L"P4Simulator";
    wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
    if (!RegisterClassW(&wc)) throw std::runtime_error("Window registration failed");
    DWORD style=WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r{0,0,W,H};
    AdjustWindowRect(&r,style,FALSE);
    window=CreateWindowW(wc.lpszClassName,L"P4  1024 × 600   |   LVGL   |   模拟数据 · 无硬件连接",
        style,CW_USEDEFAULT,CW_USEDEFAULT,r.right-r.left,r.bottom-r.top,
        nullptr,nullptr,wc.hInstance,nullptr);
    if (!window) throw std::runtime_error("Window creation failed");
    ShowWindow(window,SW_SHOW);
    MSG m{};
    for (;;) {
        while (PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) {
            if (m.message==WM_QUIT) return;
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        v2::storage::complete();
        ticks=GetTickCount();
        lv_timer_handler();
        Sleep(5);
    }
}

void advance(unsigned ms)
{
    for (unsigned i=0;i<ms;i+=5) { ticks+=5; lv_timer_handler(); }
}
void tap(int x,int y)
{
    pointer={x,y}; down=true; advance(90); down=false; advance(160);
}
void swipe(bool hold)
{
    pointer={810,584}; down=true; advance(80);
    pointer.y=450; advance(hold?550:80);
    down=false; advance(180);
}
void check(bool ok,const char *message)
{
    if (!ok) throw std::runtime_error(message);
}
void snapshot(const char *file)
{
    std::ofstream out(file,std::ios::binary);
    BITMAPFILEHEADER header{0x4d42,DWORD(54+sizeof(frame)),0,0,54};
    out.write(reinterpret_cast<char *>(&header),14);
    out.write(reinterpret_cast<char *>(&bitmap.bmiHeader),40);
    out.write(reinterpret_cast<char *>(frame),sizeof(frame));
    out.close();
    check(bool(out),"Snapshot failed");
}
void verify()
{
    using namespace v2;
    advance(450);
    check(desktop_scene()==4,"Home");
    snapshot("home.bmp");
    check(statusbar::visible(),"Status missing");
    statusbar::hide();
    check(!statusbar::visible(),"Fullscreen");
    statusbar::show();
    check(statusbar::visible(),"Restore status");
    std::tm clock{};
    test_time=&clock;
    advance(300);
    snapshot("unsynced.bmp");
    clock.tm_year=126;
    clock.tm_mon=11;
    clock.tm_mday=29;
    clock.tm_wday=2;
    clock.tm_hour=11;
    clock.tm_min=59;
    clock.tm_sec=59;
    advance(300);
    snapshot("before.bmp");
    clock.tm_hour=12;
    clock.tm_min=clock.tm_sec=0;
    advance(300);
    snapshot("noon.bmp");
    test_time=nullptr;
    advance(300);
    auto sample=events().read();
    sample.cpu[0]=1000;
    sample.cpu[1]=810;
    sample.memory.internal.usage.total=0;
    auto radio=wifi::view(0);
    radio.ip[0]='1';
    radio.signal=-52;
    statusbar::draw(sample,radio,604,&clock);
    lv_refr_now(lv_display_get_default());
    snapshot("limits.bmp");
    tap(620,190); check(desktop_scene()==5,"Settings");
    snapshot("settings.bmp");
    check(settings::mounted() && !settings::sharing(),"TF demo default");
    tap(716,382);
    for (int i=0;i<300 && files::view().phase==files::Phase::Waiting;i++) Sleep(10);
    advance(350);
    check(settings::sharing() && files::view().phase==files::Phase::Listening,"Loopback sharing");
    check(storage::request(storage::Action::Eject)==ESP_ERR_INVALID_STATE,"File service holds TF");
    snapshot("tf-share.bmp");
    tap(730,528);
    check(settings::sharing() && storage::view().state==storage::State::Ready,"Service stays active");
    tap(716,382);
    for (int i=0;i<300 && files::view().active();i++) Sleep(10);
    advance(350);
    check(!settings::sharing(),"Maintenance requires service off");
    const auto finish_tf=[]() { storage::complete(); advance(350); };
    tap(419,528);
    check(storage::view().state==storage::State::Reading,"TF refresh queued");
    check(storage::request(storage::Action::Eject)==ESP_ERR_INVALID_STATE,"TF busy protects eject");
    finish_tf();
    check(storage::view().available==20600000000ULL,"TF 64-bit capacity");
    tap(638,528); finish_tf();
    check(!settings::mounted() && !settings::sharing(),"TF unload");
    snapshot("tf-off.bmp");
    storage::simulate(false);
    tap(638,528); finish_tf();
    check(storage::view().state==storage::State::MountFailed,"TF missing");
    snapshot("tf-missing.bmp");
    storage::simulate(true,false);
    tap(638,528); finish_tf();
    check(storage::view().state==storage::State::ReadFailed && !storage::view().total,"TF read error");
    snapshot("tf-error.bmp");
    storage::simulate(true,true,true);
    tap(688,142); finish_tf();
    check(storage::view().state==storage::State::Ready && !storage::view().available,"TF full");
    snapshot("tf-full.bmp");
    storage::simulate(true);
    tap(638,528); finish_tf();
    tap(638,528); finish_tf();
    check(settings::mounted(),"TF reload");
    const auto old=storage::view();
    check(old.indexed && old.files[0]==2450 && old.bytes[0]==6200000000ULL,"Directory counters");
    check(storage::request(storage::Action::Format)==ESP_ERR_INVALID_ARG,"No unconfirmed format");
    tap(551,528); snapshot("tf-clean-prompt.bmp");
    tap(580,406);
    check(storage::view().revision==old.revision,"Cancel cleanup");
    tap(551,528); tap(800,407);
    check(storage::view().state==storage::State::Cleaning,"Clean queued");
    finish_tf();
    check(storage::view().removed==2 && storage::view().files[4]==510 &&
          storage::view().files[0]==old.files[0] && storage::view().available==20700000000ULL,"Only temp files");
    snapshot("tf-clean.bmp");
    check(storage::confirm(storage::Action::Format,old.revision,1)==ESP_ERR_INVALID_STATE,"Stale consent");
    tap(730,528); snapshot("tf-format-prompt.bmp");
    tap(800,407);
    check(storage::view().state==storage::State::Ready,"Short press rejected");
    pointer={800,407}; down=true; advance(1600);
    snapshot("tf-hold.bmp");
    pointer.x=653; advance(120); pointer.x=800; advance(1800);
    down=false; advance(150);
    check(storage::view().state==storage::State::Ready,"Move out cancels hold");
    tap(580,407);
    tap(730,528);
    pointer={800,407}; down=true; advance(2900);
    check(storage::view().state==storage::State::Ready,"No early format");
    advance(260); down=false; advance(120);
    check(storage::view().state==storage::State::Formatting,"Hold starts format");
    check(storage::view().step==storage::FormatStep::FormatAndMount,"Format stage");
    snapshot("tf-formatting.bmp");
    check(storage::request(storage::Action::Refresh)==ESP_ERR_INVALID_STATE,"Format exclusive");
    finish_tf();
    const auto empty=storage::view();
    check(empty.state==storage::State::Ready && empty.last==storage::Action::Format &&
          empty.step==storage::FormatStep::Scan && empty.indexed && empty.available==empty.total && !empty.files[0] && !empty.files[4],"Fresh volume");
    snapshot("tf-formatted.bmp");
    tap(708,84); check(desktop_scene()==4,"Settings back");
    tap(620,190);
    swipe(false); check(desktop_scene()==4,"Settings gesture");
    tap(620,190);
    tap(565,85); check(wifi_visible(),"Settings WiFi");
    snapshot("wireless.bmp");
    tap(765,445);
    check(wifi::view(0).manual,"Retry keeps WiFi");
    swipe(false); check(!wifi_visible() && desktop_scene()==4,"Leave WiFi");
    check(wifi::view(0).ip[0]!=0,"WiFi after Home");
    tap(860,190); check(desktop_scene()==1,"Monitor");
    advance(300);
    snapshot("diagnostics.bmp");
    swipe(false); check(desktop_scene()==4,"Leave monitor");
    tap(615,416); check(wifi_visible(),"WiFi");
    swipe(false);
    tap(870,405); const auto id=app::foreground();
    check(id!=0,"Launch test");
    snapshot("app.bmp");
    tap(841,22);
    check(wifi_visible() && !app::foreground(),"App to status WiFi");
    swipe(false);
    swipe(true);
    tap(875,228); check(app::foreground()==id,"Resume after status WiFi");
    swipe(true); check(desktop_scene()==2 && !app::foreground(),"Manager");
    snapshot("manager.bmp");
    tap(875,228); check(app::foreground()==id,"Restore");
    swipe(false); check(!app::foreground(),"Suspend");
    swipe(true); tap(870,375);
    check(!app::list(nullptr,0) && desktop_scene()==4,"End all");
    for (int x : {65,190,315,450,600,750}) {
        tap(x,22); check(desktop_scene()==1,"Status");
        swipe(false); check(desktop_scene()==4,"Return");
    }
    tap(841,22); check(wifi_visible(),"Status WiFi");
    swipe(false); check(!wifi_visible() && desktop_scene()==4,"WiFi return");
}
}

int main(int argc,char **argv)
try {
    using namespace v2;
    auto dir=std::filesystem::absolute(argv[0]).parent_path();
    auto load=[&](const char *name,auto &bytes) {
        std::ifstream in(dir/name,std::ios::binary);
        in.read(reinterpret_cast<char *>(bytes),sizeof(bytes));
        check(in.good() && in.peek()==EOF,name);
    };
    load("gemini.bgr",backdrop);
    load("faces.a4",sim_pixels);
    load("settings.a4",tf_pixels);
    bitmap.bmiHeader={40,W,-H,1,24,BI_RGB};
    lv_init();
    lv_tick_set_cb([]() -> uint32_t { return ticks; });
    auto *d=lv_display_create(W,H);
    lv_display_set_color_format(d,LV_COLOR_FORMAT_RGB888);
    lv_display_set_buffers(d,buffer,nullptr,sizeof(buffer),LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d,flush);
    auto *in=lv_indev_create();
    lv_indev_set_type(in,LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(in,read_pointer);
    Resources owner;
    check(start_panel(owner)==ESP_OK && start_page(owner)==ESP_OK,"Start");
    check(storage::start(owner)==ESP_OK,"TF start");
    storage::complete();
    check(files::start(owner)==ESP_OK,"File service start");
    if (argc==2 && !std::strcmp(argv[1],"--serve-test")) {
        check(files::enable(true,0)==ESP_OK,"Loopback start");
        for (int i=0;i<300 && files::view().phase==files::Phase::Waiting;i++) Sleep(10);
        const bool ready=files::view().phase==files::Phase::Listening;
        if (ready) {
            std::puts("READY 127.0.0.1");
            std::fflush(stdout);
            std::getchar();
        }
        files::stop();
        storage::stop();
        return ready ? 0 : 1;
    }
    const bool test=argc==2 && !std::strcmp(argv[1],"--verify");
    if (test) verify(); else { std::filesystem::current_path(dir); run_window(); }
    check(files::stop()==ESP_OK,"File service stop");
    check(storage::stop()==ESP_OK && storage::view().state==storage::State::Offline,"TF stop");
    check(owner.drain()==ESP_OK && !owner.count() && !statusbar::visible(),"Shutdown");
    if (test) std::puts("PASS P4 simulator");
    return 0;
} catch (const std::exception &err) {
    v2::files::stop();
    std::fprintf(stderr,"FAIL: %s\n",err.what());
    return 1;
}
