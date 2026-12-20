#include <windows.h>
#include "lvgl.h"
#include <algorithm>
#include <cstdio>
#include <string>
#include <wincrypt.h>
using std::min;
using std::max;

#pragma comment(lib,"crypt32.lib")
extern "C" const lv_font_t *p4_font();
extern "C" const lv_image_dsc_t remote_icon;

namespace {
struct Sensor {
    const char *name,*unit;
    int lo,hi,initial,value;
    bool online=true;
    lv_obj_t *number=nullptr,*bar=nullptr,*slider=nullptr,*reading=nullptr,*toggle=nullptr;
};
Sensor sensors[]={
    {"九轴航向  BNO055","deg",0,359,76,76},
    {"定位速度  GPS","km/h",0,160,60,60},
    {"气压  BMP390","hPa",850,1100,1013,1013},
    {"车内温度  SHT4x","°C",-20,65,24,24},
    {"车外温度  DS18B20","°C",-50,80,8,8},
    {"光照  VEML7700","lx",0,10000,650,650},
    {"电流  INA226","A",-300,300,-38,-38}
};
lv_obj_t *dash,*controls,*logline,*tab,*summary;
bool editing=false;
constexpr unsigned mint=0x55e2c4, ink=0xe8f0fb, muted=0x98b1ce;
auto color(unsigned c){return lv_color_hex(c);}
lv_obj_t *panel(lv_obj_t *parent,int x,int y,int w,int h,unsigned bg){
    auto o=lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o,x,y);lv_obj_set_size(o,w,h);
    lv_obj_set_style_radius(o,16,0);
    lv_obj_set_style_bg_color(o,color(bg),0);
    lv_obj_set_style_bg_opa(o,255,0);
    lv_obj_remove_flag(o,LV_OBJ_FLAG_SCROLLABLE);
    return o;
}
lv_obj_t *label(lv_obj_t *p,int x,int y,const char *text,unsigned c=ink,const lv_font_t *font=nullptr){
    auto l=lv_label_create(p);
    lv_obj_set_style_text_font(l,font?font:p4_font(),0);
    lv_obj_set_style_text_color(l,color(c),0);
    lv_label_set_text(l,text);lv_obj_set_pos(l,x,y);
    return l;
}
lv_obj_t *button(lv_obj_t *p,int x,int y,int w,const char *text,lv_event_cb_t cb,void *arg=nullptr){
    auto b=panel(p,x,y,w,46,0x204666);
    lv_obj_add_flag(b,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b,cb,LV_EVENT_CLICKED,arg);
    auto l=label(b,0,0,text);
    lv_obj_center(l);return l;
}
void change(Sensor &s,bool report){
    char val[48];
    if(!s.online) std::snprintf(val,sizeof val,"--");
    else if(&s==&sensors[6]) std::snprintf(val,sizeof val,"%.2f",s.value/100.0);
    else std::snprintf(val,sizeof val,"%d",s.value);
    lv_label_set_text(s.number,val);
    lv_label_set_text_fmt(s.reading,"%s %s",val,s.unit);
    lv_label_set_text(s.toggle,s.online?"在线":"断开");
    lv_obj_set_style_text_color(s.toggle,color(s.online?mint:0xffb665),0);
    lv_obj_set_style_text_color(s.number,color(s.online?ink:0xffb665),0);
    lv_bar_set_value(s.bar,s.online?s.value:s.lo,LV_ANIM_OFF);
    int n=0;for(auto &v:sensors)n+=v.online;
    lv_label_set_text_fmt(summary,"%d / 7  在线",n);
    if(report)lv_label_set_text_fmt(logline,"模拟  /  %s    %s %s",s.name,s.online?val:"已断开",s.online?s.unit:"");
}
void build_ui(){
    auto root=lv_screen_active();
    lv_obj_set_style_bg_color(root,color(0x081421),0);
    lv_obj_remove_flag(root,LV_OBJ_FLAG_SCROLLABLE);
    auto icon=lv_image_create(root);
    lv_image_set_src(icon,&remote_icon);lv_image_set_scale(icon,110);lv_obj_set_pos(icon,-10,-19);
    label(root,83,23,"P4  /  传感器检测",ink);
    label(root,341,23,"模拟数据",0xffb665);
    summary=label(root,493,23,"",mint);
    tab=button(root,650,14,168,"调节数据",[](lv_event_t*){
        editing=!editing;
        lv_obj_add_flag(editing?dash:controls,LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(editing?controls:dash,LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(tab,editing?"返回仪表":"调节数据");
        lv_label_set_text(logline,editing?"拖动滑块调节数值，点击在线切换连接状态":"已返回仪表");
    });
    button(root,830,14,171,"恢复默认",[](lv_event_t*){
        for(auto &s:sensors){
            s.online=true;s.value=s.initial;
            lv_slider_set_value(s.slider,s.value,LV_ANIM_OFF);change(s,false);
        }
        lv_label_set_text(logline,"已恢复默认模拟数据");
    });
    dash=panel(root,0,74,1024,468,0x081421);
    controls=panel(root,0,74,1024,468,0x081421);
    lv_obj_add_flag(controls,LV_OBJ_FLAG_SCROLLABLE); lv_obj_add_flag(controls,LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_scroll_dir(controls,LV_DIR_VER);
    logline=label(root,24,554,"本地模拟  /  未连接硬件    ·    点击调节数据测试拖动",muted);
    for(int i=0;i<7;i++){
        auto &s=sensors[i];
        const int x=22+(i%4)*248,y=4+(i/4)*228;
        auto card=panel(dash,x,y,236,216,0x12283e);
        label(card,15,18,s.name,muted);
        s.number=label(card,16,77,"",ink,&lv_font_montserrat_32);
        label(card,17,132,s.unit,mint);
        s.bar=lv_bar_create(card);lv_obj_set_pos(s.bar,16,185);lv_obj_set_size(s.bar,204,6);
        lv_bar_set_range(s.bar,s.lo,s.hi);
        lv_obj_set_style_bg_color(s.bar,color(mint),LV_PART_INDICATOR);
        auto row=panel(controls,22,i*82,980,72,0x12283e);
        label(row,16,23,s.name);
        s.reading=label(row,254,23,"",mint);
        s.slider=lv_slider_create(row);lv_obj_set_size(s.slider,384,10);lv_obj_set_pos(s.slider,417,31);
        lv_slider_set_range(s.slider,s.lo,s.hi);lv_slider_set_value(s.slider,s.value,LV_ANIM_OFF);
        lv_obj_add_event_cb(s.slider,[](lv_event_t*e){
            auto &v=*static_cast<Sensor*>(lv_event_get_user_data(e));
            v.value=lv_slider_get_value(v.slider);change(v,true);
        },LV_EVENT_VALUE_CHANGED,&s);
        s.toggle=button(row,845,13,116,"",[](lv_event_t*e){
            auto &v=*static_cast<Sensor*>(lv_event_get_user_data(e));
            v.online=!v.online;change(v,true);
        },&s);
        change(s,false);
    }
    auto note=panel(dash,766,232,236,216,0x103a40);
    label(note,16,18,"中文显示测试",mint);
    label(note,16,74,"山东省 · 济南市");
    label(note,16,111,"鄄城  莒县  崂山");
    label(note,16,170,"1024 x 600",muted);
}
}
#include "../firmware/brookesia/components/Remote/Cruise.inc"
static void preview(){
    cruise::openMap();
    cruise::button(cruise::root,916,528,94,"返回",[](lv_event_t*){
        cruise::closeMap();
    });
}
// Run only with a new disposable LOCALAPPDATA directory.
static int verifyCruise(){
    using namespace cruise;
    if(desktop::folder().empty()||GetFileAttributesA((desktop::folder()+"\\settings.bin").c_str())!=INVALID_FILE_ATTRIBUTES)return 10;
    Sampling test;
    if(!test.due(0,85,358)||test.due(3000,85,1)||!test.due(5000,85,1))return 21;
    if(!test.due(6000,85,20)||!test.due(7000,68,20))return 22;
    if(test.due(8000,0,20)||!test.due(10000,0,20)||test.due(12000,0,21))return 23;
    if(!test.due(13000,35,21)||test.due(15000,35,21)||!test.due(16000,35,21))return 24;
    if(test.due(17000,-1,-1)||!test.due(19000,35,201))return 25;
    cfg.on[6]=true;
    options.interval=60;
    if(!save()||!saveOptions())return 11;
    Config c{};Options o{};
    if(!get("settings",&c,sizeof c)||!get("options",&o,sizeof o)||!c.on[6]||o.interval!=60)return 12;
    strcpy(cfg.key,"test");
    resetQuota();
    Job j{};j.settings=cfg;j.day=quota.day;j.online=true;j.attempt[0]=true;
    account(j);
    if(quota.calls[0]!=1||quota.calls[1]||blocked[0]<=now())return 13;
    auto before=count;
    sampling.lastWrite=now()-3000;
    lastSample=0;sample();
    if(!fix.stamp||count!=before+1)return 14;
    flushTrack();
    Block disk{};
    if(!get("track0",&disk,sizeof disk)||disk.seq!=count)return 15;
    sensors[1].online=false;lastSample=0;sample();
    if(fix.stamp||count!=before+1)return 16;
    caching=true;
    std::vector<uint16_t> data(65536,123),copy(65536,0);
    if(!diskTile(j.tile,data.data(),true)||!diskTile(j.tile,copy.data(),false)||data!=copy)return 17;
    caching=false;if(diskTile(j.tile,copy.data(),false))return 18;
    j.success[0]=true;account(j);
    if(blocked[0]||quota.calls[0]!=2)return 19;
    cfg.key[0]=0;
    auto paint=[](){lv_refr_now(lv_display_get_default());};
    settings();paint();more();paint();quotaView();paint();edit();paint();dismiss();
    for(int i=1;i<=3;i++){details(i);paint();dismiss();}
    visible(side,true);paint();closeMap();
    return 0;
}
int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR args,int){
    bool testing=args&&!wcscmp(args,L"--self-test");
    if(testing){
        char tmp[MAX_PATH]{},dir[MAX_PATH]{};
        if(!GetTempPathA(MAX_PATH,tmp))return 4;
        snprintf(dir,sizeof dir,"%sP4JK-selftest-%lu-%llu",tmp,GetCurrentProcessId(),GetTickCount64());
        if(!CreateDirectoryA(dir,nullptr)||!SetEnvironmentVariableA("LOCALAPPDATA",dir))return 5;
    }

    SetProcessDPIAware();
    lv_init();
    if(testing){
        static uint32_t buffer[1024*600];
        auto screen=lv_display_create(1024,600);
        lv_display_set_buffers(screen,buffer,nullptr,sizeof buffer,LV_DISPLAY_RENDER_MODE_FULL);
        lv_display_set_flush_cb(screen,[](lv_display_t *d,const lv_area_t*,uint8_t*){lv_display_flush_ready(d);});
        lv_display_set_dpi(screen,160);
        preview();
        return verifyCruise();
    }
    auto display=lv_windows_create_display(L"P4JK Pro  |  巡航模拟器",1024,600,100,true,true);
    if(!display)return 1;
    // The Windows backend allocates the frame buffer on its first display timer tick.
    const auto start=GetTickCount64();
    for(;;){
        lv_timer_handler();
        lv_lock();
        if(lv_display_get_buf_active(display)) break;
        lv_unlock();
        if(GetTickCount64()-start>3000){
            MessageBoxW(nullptr,L"显示缓冲区初始化超时",L"P4JK Pro",MB_ICONERROR);
            return 2;
        }
        Sleep(5);
    }
    lv_display_set_dpi(display,160);
    lv_windows_acquire_pointer_indev(display);
    lv_windows_acquire_keypad_indev(display);
    build_ui();
    button(lv_screen_active(),788,550,210,"返回巡航",[](lv_event_t*){preview();});
    preview();
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(display);
    lv_unlock();
    for(;;)Sleep(std::clamp<uint32_t>(lv_timer_handler(),1,16));
}
