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
#include "../firmware/brookesia/components/Remote/features/map/Cruise.inc"
namespace parameterInput {
static HWND window;
static WNDPROC original;
static std::atomic<unsigned> command{};
static lv_obj_t *attached,*selected;
static std::atomic<bool> all{};
static LRESULT CALLBACK handle(HWND h,UINT msg,WPARAM key,LPARAM arg){
    if(msg==WM_CHAR&&(key==1||key==22)){
        if(key==1)all=true;
        command=unsigned(key);
        return 0;
    }
    if(msg==WM_CHAR&&all&&(key==8||key>=32)&&key<128){
        command=unsigned(key);return 0;
    }
    return CallWindowProcW(original,h,msg,key,arg);
}
static void selectAll(lv_obj_t *field){
    if(selected)lv_obj_remove_local_style_prop(selected,LV_STYLE_BG_COLOR,0);
    selected=field;all=field!=nullptr;
    if(field){
        lv_obj_set_style_bg_color(field,lv_color_hex(0x98caff),0);
        lv_label_set_text(cruise::hint,"已全选，粘贴将替换整项");
    }
}
static void replace(lv_obj_t *a,std::string value,bool clear=false){
    using namespace cruise;
    auto first=value.find_first_not_of(" \t\r\n");
    if(!clear&&first==std::string::npos){lv_label_set_text(hint,"剪贴板中没有文字");return;}
    if(!clear)value=value.substr(first,value.find_last_not_of(" \t\r\n")-first+1);
    if(value.size()>lv_textarea_get_max_length(a)||value.find_first_of("\r\n\t")!=std::string::npos){
        lv_label_set_text(hint,"内容过长或包含换行，原值已保留");return;
    }
    selectAll(nullptr);
    lv_keyboard_set_textarea(keyboard,a);
    lv_textarea_set_text(a,value.c_str());
    lv_textarea_set_cursor_pos(a,LV_TEXTAREA_CURSOR_LAST);
    lv_label_set_text(hint,clear?"已清空，点击保存生效":"已粘贴，点击保存生效");
}
static void paste(lv_obj_t *a){
    if(!OpenClipboard(window)){lv_label_set_text(cruise::hint,"剪贴板忙，请重试");return;}
    auto h=GetClipboardData(CF_UNICODETEXT);
    auto p=h?static_cast<const wchar_t*>(GlobalLock(h)):nullptr;
    char buf[1024]{};
    int n=p?WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,p,-1,buf,sizeof buf,nullptr,nullptr):0;
    if(p)GlobalUnlock(h);
    CloseClipboard();
    if(p&&!n){lv_label_set_text(cruise::hint,"内容过长或格式错误");return;}
    replace(a,buf);
    SecureZeroMemory(buf,sizeof buf);
}
static void service(lv_timer_t*){
    using namespace cruise;
    auto key=command.exchange(0);
    if(!keyboard){all=false;return;}
    if(attached!=keyboard){
        attached=keyboard;
        lv_obj_add_event_cb(keyboard,[](lv_event_t*){attached=selected=nullptr;command=0;all=false;},LV_EVENT_DELETE,nullptr);
        // Numeric date pages have two fields and no parameter toolbar.
        const int parameterCount=lv_keyboard_get_mode(keyboard)==LV_KEYBOARD_MODE_NUMBER?0:4;
        for(int i=0;i<parameterCount;i++){
            auto field=fields[i];
            lv_obj_set_width(field,568);
            if(i==0||i==2)lv_textarea_set_password_show_time(field,0);
            lv_obj_add_event_cb(field,[](lv_event_t*){selectAll(nullptr);},LV_EVENT_CLICKED,nullptr);
            cruise::button(cruise::panel,782,9+58*i,102,"粘贴",[](lv_event_t *e){
                paste(fields[(intptr_t)lv_event_get_user_data(e)]);
            },i);
            cruise::button(cruise::panel,894,9+58*i,98,"清空",[](lv_event_t *e){
                replace(fields[(intptr_t)lv_event_get_user_data(e)],"",true);
            },i);
        }
        lv_obj_add_event_cb(keyboard,[](lv_event_t *e){
            auto kb=lv_event_get_target_obj(e);
            auto txt=lv_keyboard_get_button_text(kb,lv_keyboard_get_selected_button(kb));
            if(selected&&txt&&(strlen(txt)==1||!strcmp(txt,LV_SYMBOL_BACKSPACE))){
                auto a=selected;selectAll(nullptr);
                lv_textarea_set_text(a,"");
            }
        },lv_event_code_t(LV_EVENT_VALUE_CHANGED|LV_EVENT_PREPROCESS),nullptr);
    }
    auto a=lv_keyboard_get_textarea(keyboard);
    if(a&&key==1)selectAll(a);
    if(a&&key==22)paste(a);
    if(a&&(key==8||key>=32))replace(a,key==8?"":std::string(1,char(key)),key==8);
}
static void install(lv_display_t *d){
    window=lv_windows_get_display_window_handle(d);
    original=(WNDPROC)SetWindowLongPtrW(window,GWLP_WNDPROC,(LONG_PTR)handle);
    lv_timer_create(service,25,nullptr);
}
}
static void preview(){
    cruise::openMap();
}
// Run only with a new disposable LOCALAPPDATA directory.
static int verifyCruise(){
    using namespace cruise;
    if(desktop::folder().empty()||GetFileAttributesA((desktop::folder()+"\\settings.bin").c_str())!=INVALID_FILE_ATTRIBUTES)return 10;
    CachePressure pressureTest;
    pressureTest.observe(64,false);
    if(!pressureTest.paused())return 142;
    pressureTest.observe(63,false);
    if(!pressureTest.paused())return 143;
    pressureTest.observe(48,true);
    if(!pressureTest.paused())return 144;
    pressureTest.observe(48,false);
    if(pressureTest.paused())return 145;
    pressureTest.written(false);pressureTest.written(false);
    if(pressureTest.blocked)return 146;
    pressureTest.written(true);pressureTest.written(false);
    if(pressureTest.failures!=1)return 147;
    pressureTest.written(false);pressureTest.written(false);
    if(!pressureTest.paused())return 148;
    AutoZoomWriteGuard writeGuard;
    writeGuard.begin(1000);
    writeGuard.observe(true,true,0);
    if(writeGuard.permits(63,false))return 127;
    if(!writeGuard.permits(64,false)||!writeGuard.permits(1,true))return 128;
    writeGuard.observe(false,true,0);
    if(writeGuard.permits(8,false))return 129;
    writeGuard.observe(false,false,0);
    if(!writeGuard.permits(8,false))return 130;
    writeGuard.begin(2000);writeGuard.observe(true,true,2001);
    if(!writeGuard.permits(7,false))return 131;
    AutoZoom zoomTest;
    for(int t=0;t<=180000;t+=1000)
        if(zoomTest.update(t,t%2000?53:57,15)!=14)return 64;
    int previous=14;int64_t switched=-60000;
    for(int t=181000;t<=360000;t+=1000){
        int next=zoomTest.update(t,70,15);
        if(next!=previous){if(t-switched<60000)return 65;switched=t;previous=next;}
    }
    if(previous!=14)return 66;
    AutoZoom lowSpeedTest;
    for(int t=0;t<=180000;t+=1000)lowSpeedTest.update(t,20,14);
    if(lowSpeedTest.update(181000,20,14)!=16)return 141;
    AutoZoom stopTest;
    for(int t=0;t<60000;t+=1000)if(stopTest.update(t,0,15)==17)return 67;
    for(int t=60000;t<=90000;t+=1000)stopTest.update(t,0,15);
    if(stopTest.target!=17)return 68;
    AutoZoom invalidTest;invalidTest.update(0,100,15);
    invalidTest.update(5000,-1,15);
    if(invalidTest.update(6000,60,15)!=14)return 69;
    checkTileUpdates=true;
    if(!put("tileUpdates",&checkTileUpdates,sizeof checkTileUpdates))return 70;
    bool updateSaved=false;
    if(!get("tileUpdates",&updateSaved,sizeof updateSaved)||!updateSaved)return 71;
    checkTileUpdates=false;
    auto priorQuota=quota;
    for(auto &n:quota.calls)n=0;
    quota.calls[0]=8000;quota.calls[1]=1000;
    if(updateBudget()!=1000)return 72;
    quota.calls[2]=1001;
    if(updateBudget()!=0)return 73;
    quota=priorQuota;
    ParkingPause pause;
    Fix parkedFix{36.65,117.12,0,-1,5,1};
    pause.observe(true,parkedFix,123000);
    unsigned ticket=pause.epoch;
    pause.acknowledge(ticket,false,false);
    if(pause.acknowledged)return 121;
    pause.acknowledge(ticket,true,true);
    if(pause.acknowledged)return 122;
    pause.acknowledge(ticket,true,false);
    if(!pause.acknowledged||pause.timeMs!=123000)return 123;
    pause.observe(true,parkedFix,456000);
    if(pause.timeMs!=123000)return 124;
    pause.observe(false,parkedFix,456000);
    pause.acknowledge(ticket,true,false);
    if(pause.acknowledged||pause.parked)return 125;
    pause.observe(true,parkedFix,789000);
    pause.acknowledge(ticket,true,false);
    if(pause.acknowledged)return 126;
    MoveEvidence motion;
    Fix movingFix{36.65,117.12,10,-1,5,1};
    if(motion.observe(0,movingFix))return 132;
    movingFix.lon+=.0003;movingFix.stamp++;
    if(motion.observe(1000,movingFix))return 133;
    movingFix.speed=0;movingFix.stamp++;
    if(motion.observe(2000,movingFix))return 134;
    movingFix.speed=10;
    for(int i=0;i<5;i++){
        movingFix.stamp++;movingFix.lon+=.00005;
        if(motion.observe(3000+i*1000,movingFix))return 135;
    }
    movingFix.stamp++;movingFix.lon+=.00005;
    if(!motion.observe(8000,movingFix))return 136;
    if(motion.observe(12000,movingFix))return 137;
    StopEvidence evidence;
    Fix still{36.65,117.12,0,-1,5,1};
    for(int i=0;i<30;i++){
        still.stamp=1000000LL*(i+1);
        if(evidence.observe(i*1000,still))return 101;
    }
    still.stamp=31000000;
    if(!evidence.observe(30000,still))return 102;
    StopEvidence frozen;still.stamp=1;
    for(int i=0;i<=40;i++)if(frozen.observe(i*1000,still))return 103;
    StopEvidence interrupted;
    for(int i=0;i<20;i++){still.stamp=i+1;interrupted.observe(i*1000,still);}
    if(interrupted.observe(20000,Fix{}))return 104;
    still.stamp=100;
    if(interrupted.observe(22000,still))return 105;
    still.speed=60;still.stamp++;
    if(evidence.observe(31000,still)||evidence.since!=-1)return 106;
    StopEvidence drift;still.speed=0;still.stamp=200;drift.observe(0,still);
    still.lon+=.001;still.stamp++;
    if(drift.observe(30000,still))return 107;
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
    if(!lv_obj_has_flag(toolsLayer,LV_OBJ_FLAG_HIDDEN)||!edgeSwipe(20,80,5)||edgeSwipe(400,80,5))return 31;
    showTools(true);
    updateNotices(now());
    if(lv_obj_has_flag(toast,LV_OBJ_FLAG_HIDDEN)||showing!=Cache)return 32;
    updateNotices(hideToolsAt+1);
    if(!lv_obj_has_flag(toast,LV_OBJ_FLAG_HIDDEN)||!lv_obj_has_flag(toolsLayer,LV_OBJ_FLAG_HIDDEN))return 33;
    Tile secondTile=j.tile;secondTile.x+=256;
    data[0]=987;
    if(!diskTile(secondTile,data.data(),true)||!diskTile(j.tile,copy.data(),false)||copy[0]!=123)return 74;
    bool full=true;
    if(!diskTile(secondTile,data.data(),true,nullptr,nullptr,false)||
       !diskTile(secondTile,copy.data(),false,nullptr,&full)||full||copy[0]!=987)return 75;
    if(!diskTile(secondTile,data.data(),true)||!diskTile(secondTile,copy.data(),false,nullptr,&full)||!full)return 76;
    char cachePath[256];snprintf(cachePath,sizeof cachePath,"%s/P4MAP02/s%d/z%d/g%d/x%d/g%d/y%d.bin",
        desktop::folder().c_str(),secondTile.style,secondTile.z,secondTile.x/256,secondTile.x,secondTile.y/256,secondTile.y);
    FILE *damage=fopen(cachePath,"r+b");if(!damage)return 77;
    fseek(damage,sizeof(TileHeader)+10,SEEK_SET);fputc(254,damage);fclose(damage);
    if(diskTile(secondTile,copy.data(),false))return 78;
    if(!diskTile(j.tile,copy.data(),false)||copy[0]!=123)return 79;
    Tile original=j.tile;
    for(int i=1;i<=260;i++){
        Tile kept=original;kept.x+=i;data[0]=uint16_t(i);
        if(!diskTile(kept,data.data(),true))return 80;
    }
    if(!diskTile(original,copy.data(),false)||copy[0]!=123)return 81;
    snprintf(cachePath,sizeof cachePath,"%s/P4MAP02/s%d/z%d/g%d/x%d/g%d/y%d.bin",
        desktop::folder().c_str(),original.style,original.z,original.x/256,original.x,original.y/256,original.y);
    std::string blockedTemporary=std::string(cachePath)+".tmp";
    if(_mkdir(blockedTemporary.c_str()))return 82;
    if(diskTile(original,data.data(),true)||!diskTile(original,copy.data(),false)||copy[0]!=123)return 83;
    _rmdir(blockedTemporary.c_str());
    Job waiting{};waiting.tile=original;waiting.tile.pixels=data.data();waiting.complete=false;
    deferTileWrite(waiting);
    if(tileWriteCount!=1||busy)return 92;
    waiting.complete=true;data[1]=456;deferTileWrite(waiting);
    if(tileWriteCount!=1||!tileWrites[0].complete||tileWrites[0].tile.pixels[1]!=456)return 93;
    clockKnown=movedThisBoot=true;clockPark=false;lastMapGesture=0;
    for(int i=1;i<64;i++){
        waiting.tile.x=original.x+1000+i;deferTileWrite(waiting);
    }
    if(tileWriteCount!=64||!cacheBatch||!cacheDriving()||busy)return 96;
    // Full queue pressure overrides map loading, then yields again at 6 MiB.
    autoZoomWrites.begin(now());settleUntil=now()+60000;
    for(int i=0;i<16;i++){
        render(false);
        if(!busy||!cacheWriteInFlight)return 153;
        pending.wait();result();
    }
    render(false);
    if(busy||tileWriteCount!=48||cachePressure.paused())return 154;
    autoZoomWrites.loading=false;settleUntil=0;
    lastMapGesture=now();
    if(cacheDriving())return 97;
    caching=false;while(tileWriteCount)drainTileWrite();
    cacheBatch=false;cacheProgress={};cachePressure={};clockKnown=movedThisBoot=false;lastMapGesture=0;
    caching=true;waiting.tile=original;waiting.tile.pixels=data.data();deferTileWrite(waiting);
    waiting.tile.x+=500;deferTileWrite(waiting);
    if(tileWriteCount!=2)return 94;
    if(!drainTileWrite()||!cacheProgress.active)return 98;
    pending.wait();result();
    if(cacheProgress.done!=1||cacheProgress.failed||cacheProgress.micros<=0)return 99;
    if(!drainTileWrite())return 100;
    pending.wait();result();
    if(tileWriteCount||cacheProgress.active||cacheProgress.saved!=2||cacheProgress.failed||cacheBatch)return 95;
    // A failed TF write retains its tile and stops retries after three failures.
    waiting.tile=original;waiting.tile.pixels=data.data();deferTileWrite(waiting);
    if(_mkdir(blockedTemporary.c_str()))return 149;
    for(int attempt=0;attempt<3;attempt++){
        if(!drainTileWrite("内存保护")||!cacheWriteInFlight)return 150;
        pending.wait();result();
        if(tileWriteCount!=1||cacheWriteInFlight||tileWrites[0].tile.pixels[0]!=data[0])return 151;
    }
    if(!cachePressure.blocked||drainTileWrite()||busy)return 152;
    _rmdir(blockedTemporary.c_str());
    caching=false;while(tileWriteCount)drainTileWrite();
    cachePressure={};cacheProgress={};cacheBatch=false;
    caching=false;if(diskTile(j.tile,copy.data(),false))return 18;
    j.success[0]=true;account(j);
    if(blocked[0]||quota.calls[0]!=2)return 19;
    cfg.key[0]=0;
    auto paint=[](){lv_refr_now(lv_display_get_default());};
    auto checkDates=[&](){
        trailDates();
        lv_obj_update_layout(cruise::panel);
        auto width=lv_obj_get_width(fields[0]);
        auto children=lv_obj_get_child_count(cruise::panel);
        parameterInput::service(nullptr);
        bool ok=lv_obj_get_child_count(cruise::panel)==children&&lv_obj_get_width(fields[0])==width;
        paint();
        lv_obj_send_event(fields[1],LV_EVENT_CLICKED,nullptr);
        ok=ok&&lv_keyboard_get_textarea(keyboard)==fields[1];
        dismiss();
        return ok;
    };
    if(!checkDates())return 29;
    settings();paint();more();paint();quotaView();paint();edit();parameterInput::service(nullptr);paint();
    parameterInput::command=1;parameterInput::service(nullptr);
    if(parameterInput::selected!=fields[0])return 26;
    parameterInput::replace(fields[0],"  testKey  ");
    parameterInput::replace(fields[1],"https://example.invalid");
    parameterInput::replace(fields[2],std::string(120,'t'));
    parameterInput::replace(fields[3],"device01");
    parameterInput::replace(fields[3],std::string(49,'X'));
    auto saveButton=lv_obj_get_child(cruise::panel,10);
    lv_obj_send_event(saveButton,LV_EVENT_CLICKED,nullptr);
    if(!get("settings",&c,sizeof c)||strcmp(c.key,"testKey")||strcmp(c.device,"device01")||
       strcmp(c.url,"https://example.invalid")||strlen(c.token)!=120)return 27;
    edit();parameterInput::service(nullptr);
    parameterInput::replace(fields[0],"",true);
    if(*lv_textarea_get_text(fields[0]))return 28;
    dismiss();
    if(!checkDates())return 30;
    for(int i=1;i<=3;i++){details(i);paint();dismiss();}
    drive=rest=0;km=0;clockKnown=clockPark=false;
    movedThisBoot=false;
    advanceDrive(60,true,0);showDrive();paint();
    if(drive||rest||clockKnown||!lv_obj_has_flag(driveCard,LV_OBJ_FLAG_HIDDEN))return 84;
    advanceDrive(60,false,-1);showDrive();paint();
    if(drive||rest||clockKnown||!lv_obj_has_flag(driveCard,LV_OBJ_FLAG_HIDDEN))return 85;
    advanceDrive(1,true,60);advanceDrive(600,true,60);
    if(drive!=600||km<9.99)return 40;
    showDrive();paint();
    if(!movedThisBoot||lv_obj_has_flag(driveCard,LV_OBJ_FLAG_HIDDEN))return 86;
    auto progressClear=[](){
        lv_obj_update_layout(driveCard);
        lv_area_t bar,card;lv_obj_get_coords(progress,&bar);lv_obj_get_coords(driveCard,&card);
        if(bar.y2>=card.y2)return false;
        for(auto text:{driveBox,driveCaption,driveDistance,driveMessage}){
            if(lv_obj_has_flag(text,LV_OBJ_FLAG_HIDDEN))continue;
            lv_area_t bounds;lv_obj_get_coords(text,&bounds);
            if(bounds.y2>=bar.y1)return false;
        }
        return true;
    };
    if(!progressClear())return 139;
    advanceDrive(300,true,0);
    if(drive!=900||rest!=300||!clockPark)return 41;
    showDrive();paint();if(!progressClear())return 140;
    advanceDrive(60,true,60);
    if(drive!=960||rest||clockPark)return 42;
    advanceDrive(30,false,-1);
    if(drive!=990)return 43;
    advanceDrive(1200,true,0);
    if(rest!=1200||drive!=2190)return 44;
    advanceDrive(1,true,8,false,false);
    if(rest!=1201||!clockPark)return 138;
    advanceDrive(5,true,60);
    if(drive||rest||km||!clockKnown||clockPark)return 45;
    advanceDrive(600,true,60);advanceDrive(1200,true,0);
    advanceDrive(179,true,0);showDrive();paint();
    if(rest!=1379||!clockKnown||lv_obj_has_flag(driveCard,LV_OBJ_FLAG_HIDDEN))return 87;
    advanceDrive(1,true,0);showDrive();paint();
    if(clockKnown||clockPark||movedThisBoot||drive||rest||km||!lv_obj_has_flag(driveCard,LV_OBJ_FLAG_HIDDEN))return 88;
    persistDrive();driveLoaded=false;restoreDrive();
    if(clockKnown||drive||rest||km)return 89;
    advanceDrive(300,true,0);showDrive();paint();
    if(clockKnown||drive||rest||!lv_obj_has_flag(driveCard,LV_OBJ_FLAG_HIDDEN))return 90;
    advanceDrive(1,true,60);showDrive();paint();
    if(!clockKnown||drive||rest||km||lv_obj_has_flag(driveCard,LV_OBJ_FLAG_HIDDEN))return 91;
    drive=7201;km=32.4;persistDrive();
    drive=0;km=0;driveLoaded=false;restoreDrive();
    if(drive<7201||km!=32.4)return 46;
    clockKnown=true;clockPark=false;reminder=-1;
    for(int i=0;i<11;i++){
        drive=reminderPoints[i];showDrive();paint();
        if(reminder!=i||lv_obj_has_flag(driveMessage,LV_OBJ_FLAG_HIDDEN)||!progressClear())return 47;
    }
    drive=5100;reminder=1;reminderUntil=0;showDrive();paint();
    if(strcmp(lv_label_get_text(driveBox),"02:35")||lv_obj_get_height(driveCard)!=58)return 48;
    clockPark=true;rest=1;showDrive();paint();
    if(strcmp(lv_label_get_text(driveBox),"19:59")||lv_obj_has_flag(progress,LV_OBJ_FLAG_HIDDEN))return 49;
    cfg.on[4]=true;strcpy(village,"锦山村");render(false);paint();
    auto badge=lv_obj_get_parent(address);
    int narrow=lv_obj_get_width(badge);
    if(lv_obj_get_y(driveCard)+lv_obj_get_height(driveCard)!=516||
       lv_obj_get_style_border_width(badge,LV_PART_MAIN)!=1)return 53;
    if(strcmp(lv_label_get_text(address),"锦山村")||lv_obj_has_flag(badge,LV_OBJ_FLAG_HIDDEN)||narrow>=764)return 50;
    strcpy(village,"山东省济南市锦山村");render(false);paint();
    if(lv_obj_get_width(badge)<=narrow||lv_obj_get_width(badge)>764)return 51;
    strcpy(village,"村界包打不开");render(false);paint();
    if(!lv_obj_has_flag(badge,LV_OBJ_FLAG_HIDDEN))return 52;
    if(lv_obj_get_y(driveCard)+lv_obj_get_height(driveCard)!=574)return 54;
    clockPark=false;reminderUntil=0;showDrive();paint();
    if(lv_obj_get_height(driveCard)!=58||lv_obj_get_y(driveCard)!=516)return 55;
    strcpy(village,"锦山村");render(false);paint();
    if(lv_obj_get_y(driveCard)!=458)return 56;
    if(vehicleColor(-1)!=0x9bacbd||vehicleColor(0)!=0x9bacbd||
       vehicleColor(39.9)!=0x3cdda0||vehicleColor(40)!=0x20caff||
       vehicleColor(79.9)!=0x20caff||vehicleColor(80)!=0xffac45||
       vehicleColor(99.9)!=0xffac45||vehicleColor(100)!=0xff6068)return 57;
    fix.stamp=esp_timer_get_time();
    for(double course:{0.,90.,180.,270.}){
        fix.course=course;render(false);paint();
        if(lv_obj_get_width(mark)!=96||lv_obj_get_height(mark)!=96)return 58;
    }
    if(sizeof(truckPixels)!=8*96*96*4)return 59;
    for(unsigned i=0;i<8;i++){
        fix.course=i*45;updateVehicle();paint();
        if(truckSelected!=int(i)||lv_image_get_src(truckImage)!=&truckFrames[i])return 60;
    }
    if(vehicleDirection(359)!=0||vehicleDirection(22)!=0||vehicleDirection(23)!=1||
       vehicleDirection(-1)!=0||vehicleDirection(180)!=4)return 61;
    showTools(false);
    lv_obj_send_event(menuHandle,LV_EVENT_CLICKED,nullptr);paint();
    if(lv_obj_has_flag(toolsLayer,LV_OBJ_FLAG_HIDDEN)||lv_obj_has_flag(menuHandle,LV_OBJ_FLAG_HIDDEN))return 62;
    lv_obj_send_event(menuHandle,LV_EVENT_CLICKED,nullptr);paint();
    if(!lv_obj_has_flag(toolsLayer,LV_OBJ_FLAG_HIDDEN)||lv_obj_has_flag(menuHandle,LV_OBJ_FLAG_HIDDEN))return 63;
    parkedForMenu=true;updateNotices(now());paint();
    if(lv_obj_has_flag(toolsLayer,LV_OBJ_FLAG_HIDDEN)||hideToolsAt||
       lv_obj_get_x(lv_obj_get_parent(zoom))!=834)return 113;
    updateNotices(now()+10000);paint();
    if(lv_obj_has_flag(toolsLayer,LV_OBJ_FLAG_HIDDEN))return 114;
    showTools(false);updateNotices(now());paint();
    if(!lv_obj_has_flag(toolsLayer,LV_OBJ_FLAG_HIDDEN))return 115;
    parkedForMenu=false;updateNotices(now());paint();
    if(!lv_obj_has_flag(toolsLayer,LV_OBJ_FLAG_HIDDEN)||
       lv_obj_get_x(lv_obj_get_parent(zoom))!=934||
       lv_obj_get_parent(lv_obj_get_parent(zoom))!=root||
       lv_obj_has_flag(lv_obj_get_parent(zoom),LV_OBJ_FLAG_HIDDEN))return 116;
    showTools(true);updateNotices(hideToolsAt+1);paint();
    if(!lv_obj_has_flag(toolsLayer,LV_OBJ_FLAG_HIDDEN))return 117;
    // A paused cache notice has no stale write speed and disappears after 3 seconds.
    cacheProgress={};cacheProgress.active=true;cacheProgress.reason="内存保护";
    cacheProgress.total=64;cacheProgress.saved=8;cacheProgress.micros=1000000;
    cacheWriteInFlight=true;updateNotices(now());paint();
    if(!strstr(lv_label_get_text(toastText),"正在保存"))return 155;
    if(lv_obj_get_width(toastText)>lv_obj_get_content_width(toast))return 156;
    cacheWriteInFlight=false;auto noticeTime=now();updateNotices(noticeTime);paint();
    if(!strstr(lv_label_get_text(toastText),"等待保存")||strstr(lv_label_get_text(toastText),"M/s"))return 157;
    updateNotices(noticeTime+3100);paint();
    if(!lv_obj_has_flag(toast,LV_OBJ_FLAG_HIDDEN))return 158;
    cachePressure.blocked=true;updateNotices(noticeTime+3200);paint();
    if(!strstr(lv_label_get_text(toastText),"保存失败"))return 159;
    cachePressure={};cacheProgress={};
    // Parked cache writes must not get ahead of visible base tiles or labels.
    cfg.on[1]=false;cfg.on[7]=true;follow=false;level=3;centerX=centerY=.5;
    caching=true;clockPark=true;clockKnown=movedThisBoot=true;lastMapGesture=0;
    cacheProgress={};cacheBatch=false;
    for(auto &slot:slots){
        if(slot.view)lv_obj_delete(slot.view);
        free(slot.tile.pixels);slot={};
    }
    Job parkedWrite{};parkedWrite.tile.pixels=data.data();parkedWrite.complete=true;
    for(int i=0;i<7;i++){parkedWrite.tile.x=100+i;deferTileWrite(parkedWrite);}
    settleUntil=now()+60000;render(false);paint();
    if(busy||tileWriteCount!=7)return 109;
    int left=lround(centerX*world(level))-512,top=lround(centerY*world(level))-348,index=0;
    for(int x=left/256;x*256<left+1024;x++)for(int y=top/256;y*256<top+600;y++){
        auto &slot=slots[index++];slot.tile={x,y,level,cfg.style+3*int(options.names),(uint16_t*)ram(131072)};
        if(!slot.tile.pixels)return 110;
        memset(slot.tile.pixels,0,131072);
        slot.img.header.magic=LV_IMAGE_HEADER_MAGIC;slot.img.header.cf=LV_COLOR_FORMAT_RGB565;
        slot.img.header.w=slot.img.header.h=256;slot.img.header.stride=512;
        slot.img.data_size=131072;slot.img.data=(uint8_t*)slot.tile.pixels;slot.labelled=false;
    }
    settleUntil=0;render(false);paint();
    if(busy||tileWriteCount!=7)return 111;
    for(auto &slot:slots)if(slot.tile.pixels)slot.labelled=true;
    render(false);paint();
    if(!busy||tileWriteCount!=6)return 112;
    pending.wait();result();
    caching=false;while(tileWriteCount)drainTileWrite();
    cfg.on[4]=false;
    visible(side,true);paint();closeMap();
    return 0;
}
int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR args,int){
    bool testing=args&&!wcscmp(args,L"--self-test");
    bool drivePreview=args&&!wcscmp(args,L"--drive-preview");
    bool startupPreview=args&&!wcscmp(args,L"--drive-startup-preview");
    if(testing||drivePreview||startupPreview){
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
    parameterInput::install(display);
    lv_windows_acquire_pointer_indev(display);
    lv_windows_acquire_keypad_indev(display);
    build_ui();
    button(lv_screen_active(),788,550,210,"返回巡航",[](lv_event_t*){preview();});
    if(startupPreview){sensors[1].value=0;sensors[1].online=true;}
    preview();
    if(startupPreview){
        cruise::button(cruise::root,740,70,200,"模拟行驶",[](lv_event_t*){sensors[1].value=60;});
        cruise::button(cruise::root,740,128,200,"模拟停车",[](lv_event_t*){sensors[1].value=0;});
    }
    if(drivePreview){
        using namespace cruise;
        lv_timer_delete(timer);timer=nullptr;
        cfg.key[0]=0;options.alerts=true;
        static int state;
        static auto apply=[](){
            using namespace cruise;
            static const int elapsed[]={5100,3600,10800,13200,14400,5100,5100};
            movedThisBoot=true;drive=elapsed[state];clockKnown=true;clockPark=state>=5;
            parkedForMenu=clockPark;updateNotices(now());
            rest=state==6?1200:state==5?1:0;km=68.2;
            reminder=-1;reminderUntil=0;
            cfg.on[4]=true;strcpy(village,"锦山村 / 西环路");render(false);
        };
        apply();
        auto title=cruise::label(root,330,70,"驾驶提醒预览 / 点击下一状态",0x45ebca);
        (void)title;
        cruise::button(root,740,70,200,"下一状态",[](lv_event_t*){
            state=(state+1)%7;apply();
        });
        cruise::button(root,740,128,200,"上一状态",[](lv_event_t*){
            state=(state+6)%7;apply();
        });
        cruise::button(root,740,186,200,"显示/隐藏地址",[](lv_event_t*){
            cruise::cfg.on[4]=!cruise::cfg.on[4];cruise::render(false);
        });
        cruise::button(root,740,244,200,"切换卡车速度",[](lv_event_t*){
            static int index;
            static const double speeds[]={0,20,60,90,110};
            cruise::fix.speed=speeds[index];
            index=(index+1)%5;cruise::render(false);
        });
        cruise::button(root,740,302,200,"切换卡车朝向",[](lv_event_t*){
            cruise::fix.course=fmod(std::max(0.,cruise::fix.course)+45.,360.);
            cruise::render(false);
        });
        lv_timer_create([](lv_timer_t*){cruise::showDrive();cruise::updateVehicle();},100,nullptr);
    }
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(display);
    lv_unlock();
    for(;;)Sleep(std::clamp<uint32_t>(lv_timer_handler(),1,16));
}
