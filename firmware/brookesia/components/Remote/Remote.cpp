#include "input.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "systems/phone/esp_brookesia_phone_app.hpp"
#include "esp_lib_utils.h"
#include "esp_timer.h"
#include <cstring>
#include <cstdio>
#include <algorithm>
#include <memory>
#include <atomic>

extern "C" const lv_font_t *p4_font();
LV_IMG_DECLARE(remote_icon);
namespace {
struct Move {int x,y,down; bool absolute; int wheel=0;};
struct Key {char text[97];};
QueueHandle_t moves, keys;
std::atomic<bool> release_now{false};
lv_obj_t *cursor;
int speed=100;
bool masked=false;
lv_indev_t *physical;
const char *normal="abcdefghijklmnopqrstuvwxyz1234567890\n\033\b\t -=[]\\#;'`,./";
const char *shifted="ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()\n\033\b\t _+{}|~:\"~<>?";
}

extern "C" bool post_touch(int x,int y,int down) {
    Move m{x,y,down,true};
    if (moves && xQueueSend(moves,&m,0)) return true;
    release_now=true;
    return false;
}
extern "C" bool post_text(const char *s) {
    if (!keys || !s || strlen(s)>96) return false;
    Key k{};
    strcpy(k.text,s);
    return xQueueSend(keys,&k,0);
}
extern "C" void input_release() { release_now=true; }

extern "C" void hid_input(bool mouse,const uint8_t *p,size_t len) {
    if (!moves) return;
    if (mouse && len>=3) {
        Move m{(int8_t)p[1],(int8_t)p[2],p[0]&1,false,len>3?(int8_t)p[3]:0};
        if (!xQueueSend(moves,&m,0)) release_now=true;
    } else if (!mouse && len>=8) {
        static portMUX_TYPE guard=portMUX_INITIALIZER_UNLOCKED;
        static uint8_t last[6];
        uint8_t before[6];
        portENTER_CRITICAL(&guard);
        memcpy(before,last,6);
        memcpy(last,p+2,6);
        portEXIT_CRITICAL(&guard);
        for (int i=2;i<8;i++) {
            uint8_t code=p[i];
            if (code<4 || code>56 || memchr(before,code,6)) continue;
            char s[2]={((p[0]&0x22)?shifted:normal)[code-4],0};
            post_text(s);
        }
    }
}

static lv_obj_t *field(lv_obj_t *o) {
    if (!o || lv_obj_has_flag(o,LV_OBJ_FLAG_HIDDEN)) return nullptr;
    if (lv_obj_check_type(o,&lv_keyboard_class)) return lv_keyboard_get_textarea(o);
    if (lv_obj_check_type(o,&lv_textarea_class) && lv_obj_has_state(o,LV_STATE_FOCUSED)) return o;
    for (int i=(int)lv_obj_get_child_count(o)-1;i>=0;--i)
        if (auto a=field(lv_obj_get_child(o,i))) return a;
    return nullptr;
}

static lv_indev_read_cb_t panel_read;
static void read_pointer(lv_indev_t *dev,lv_indev_data_t *d) {
    static int x=512,y=300;
    static bool down=false,phone=false;
    static int64_t updated=0;
    // Brookesia polls the original touch device. Keep one owner until release.
    static bool panel_down=false;
    if (panel_read && !masked && !down && (panel_down || !uxQueueMessagesWaiting(moves))) {
        panel_read(dev,d);
        if (panel_down || d->state==LV_INDEV_STATE_PRESSED) {
            panel_down=d->state==LV_INDEV_STATE_PRESSED;
            lv_obj_add_flag(cursor,LV_OBJ_FLAG_HIDDEN);
            return;
        }
    }
    Move m;
    if (release_now.exchange(false)) { xQueueReset(moves); down=false; }
    if (xQueueReceive(moves,&m,0)) {
        phone=m.absolute;
        x=std::clamp(phone?m.x:x+(m.x*speed+(m.x>0?50:-50))/100,0,1023);
        y=std::clamp(phone?m.y:y+(m.y*speed+(m.y>0?50:-50))/100,0,599);
        down=m.down;
        updated=esp_timer_get_time();
        if (m.wheel) {
            lv_point_t pt{x,y};
            auto o=lv_indev_search_obj(lv_screen_active(),&pt);
            while (o) {
                if (lv_obj_has_flag(o,LV_OBJ_FLAG_SCROLLABLE) &&
                    (lv_obj_get_scroll_top(o)>0 || lv_obj_get_scroll_bottom(o)>0)) {
                    lv_obj_scroll_by(o,0,std::clamp(m.wheel,-4,4)*42,LV_ANIM_OFF);
                    break;
                }
                o=lv_obj_get_parent(o);
            }
        }
        if (phone) lv_obj_add_flag(cursor,LV_OBJ_FLAG_HIDDEN);
        else {
            lv_obj_set_pos(cursor,x,y);
            lv_obj_remove_flag(cursor,LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (phone && esp_timer_get_time()-updated>1500000) down=false;
    d->point.x=x; d->point.y=y;
    d->state=down?LV_INDEV_STATE_PRESSED:LV_INDEV_STATE_RELEASED;
    // Let the desktop gesture timer see a held press before processing a queued release.
    Move next{};
    d->continue_reading=xQueuePeek(moves,&next,0) && (!down || next.down);
}
namespace cruise { static void start(); }
extern "C" void remote_start() {
    cruise::start();
    moves=xQueueCreate(128,sizeof(Move));
    keys=xQueueCreate(8,sizeof(Key));
    if (!moves || !keys) return;
    for (auto i=lv_indev_get_next(nullptr);i;i=lv_indev_get_next(i))
        if (lv_indev_get_type(i)==LV_INDEV_TYPE_POINTER) { physical=i; break; }
    auto in=physical ? physical : lv_indev_create();
    if (!in) return;
    if (physical) panel_read=lv_indev_get_read_cb(physical);
    else lv_indev_set_type(in,LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(in,read_pointer);
    cursor=lv_obj_create(lv_layer_sys());
    lv_obj_remove_style_all(cursor);
    lv_obj_set_size(cursor,18,18);
    lv_obj_set_style_radius(cursor,9,0);
    lv_obj_set_style_bg_color(cursor,lv_color_hex(0x008aff),0);
    lv_obj_set_style_bg_opa(cursor,255,0);
    lv_obj_set_style_border_color(cursor,lv_color_white(),0);
    lv_obj_set_style_border_width(cursor,3,0);
    lv_obj_remove_flag(cursor,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(cursor,LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(cursor,LV_OBJ_FLAG_SCROLLABLE);
    lv_timer_create([](lv_timer_t *){
        Key k;
        if (masked && usb_count()<=0 && physical) {masked=false;}
        if (xQueueReceive(keys,&k,0)) {
            auto a=field(lv_layer_top());
            if (!a) a=field(lv_screen_active());
            if (a && lv_obj_check_type(a,&lv_textarea_class)) {
                if (!strcmp(k.text,"\b")) lv_textarea_delete_char(a);
                else if (!strcmp(k.text,"\n")) lv_obj_send_event(a,LV_EVENT_READY,nullptr);
                else if (k.text[0]>=32 || (unsigned char)k.text[0]>=128) lv_textarea_add_text(a,k.text);
            }
        }
        mirror_tick();
    },25,nullptr);
    usb_start();
}

#include "SensorCheck.inc"
namespace esp_brookesia::apps {
class Remote final: public systems::phone::App {
    lv_obj_t *overlay=nullptr,*values[7]{},*hint=nullptr,*p0Back=nullptr,*p0Emphasis=nullptr;
    lv_obj_t *gpsOverlay=nullptr,*gpsCoord=nullptr,*gpsState=nullptr,*gpsSys[5]{},*gpsReply=nullptr;
    void stopDetection(){
        if(!diagnostics::tracking)diagnostics::wanted=false;
        diagnostics::enableWire=false;
        diagnostics::calibrating=false;
        if(overlay&&lv_obj_is_valid(overlay))lv_obj_delete(overlay);
        overlay=p0Back=p0Emphasis=gpsOverlay=gpsCoord=gpsState=gpsReply=nullptr;
        for(auto &s:gpsSys)s=nullptr;
    }
    void closeGps(){
        if(gpsOverlay&&lv_obj_is_valid(gpsOverlay))lv_obj_delete(gpsOverlay);
        gpsOverlay=gpsCoord=gpsState=gpsReply=nullptr;
        for(auto &s:gpsSys)s=nullptr;
    }
    void refreshGps(const diagnostics::Snapshot &data,bool fresh){
        const auto &g=data.gps;
        char buf[256];
        if(!fresh){
            lv_label_set_text(gpsCoord,"等待传感器数据…");
            lv_label_set_text(gpsState,"传感器快照超时，等待重新采样");
            for(auto s:gpsSys)if(s)lv_label_set_text(s,"--");
            lv_label_set_text(gpsReply,g.lastReply[0]?g.lastReply:"暂无应答");
            return;
        }
        const bool located=g.ggaUsed>0&&(data.fix.lat!=0||data.fix.lon!=0);
        char course[24],hdop[16];
        if(data.fix.course>=0&&data.fix.speed>3)snprintf(course,sizeof course,"%.0f°",data.fix.course);
        else snprintf(course,sizeof course,"--");
        snprintf(buf,sizeof buf,"%s   航向 %s",data.row[1],course);
        lv_label_set_text(gpsCoord,buf);
        if(g.hdop>=0)snprintf(hdop,sizeof hdop,"%.1f",g.hdop);
        else snprintf(hdop,sizeof hdop,"--");
        snprintf(buf,sizeof buf,"%s  ·  使用星 %d  ·  HDOP %s  ·  定位质量 %d  ·  波特 %d  ·  %s",
            located?"已定位":"未定位",int(g.ggaUsed),hdop,int(g.ggaQuality),g.baud,
            g.gsvSeen?"GSV 正常":"未收到 GSV");
        lv_label_set_text(gpsState,buf);
        for(int i=0;i<5;i++){
            if(!gpsSys[i])continue;
            if(!g.gsvSeen)lv_label_set_text(gpsSys[i],"未收到 GSV");
            else{snprintf(buf,sizeof buf,"可见 %02d     参与 %02d",int(g.visible[i]),int(g.used[i]));lv_label_set_text(gpsSys[i],buf);}
        }
        lv_label_set_text(gpsReply,g.lastReply[0]?g.lastReply:"暂无应答");
    }
    void openGps(){
        if(gpsOverlay||!overlay)return;
        auto previous=page;
        gpsOverlay=page=lv_obj_create(overlay);
        lv_obj_remove_style_all(gpsOverlay);
        lv_obj_set_size(gpsOverlay,lv_pct(100),lv_pct(100));
        lv_obj_set_style_bg_opa(gpsOverlay,255,0);
        lv_obj_set_style_bg_color(gpsOverlay,lv_color_hex(0x081421),0);
        label(26,14,"GPS 详情   LC76G");
        button(846,10,148,"返回检测",[](lv_event_t *e){static_cast<Remote*>(lv_event_get_user_data(e))->closeGps();});
        gpsCoord=label(26,68,"--");
        lv_obj_set_width(gpsCoord,976);
        gpsState=label(26,100,"--");
        lv_obj_set_width(gpsState,976);
        label(26,140,"分系统卫星（来自 GSV）");
        const char* names[]={"GPS","GLONASS","BeiDou","Galileo","QZSS"};
        for(int i=0;i<5;i++){
            label(48,172+i*34,names[i]);
            gpsSys[i]=label(240,172+i*34,"--");
            lv_obj_set_width(gpsSys[i],500);
        }
        label(26,352,"模块设置（TX=GPIO30，经 RX 线发送 $PAIR 指令）");
        button(24,388,158,"波特9600",[](lv_event_t *){diagnostics::gpsCommand("PAIR864,0,0,9600");});
        button(186,388,158,"波特115200",[](lv_event_t *){diagnostics::gpsCommand("PAIR864,0,0,115200");});
        button(348,388,158,"1Hz",[](lv_event_t *){diagnostics::gpsCommand("PAIR050,1000");});
        button(510,388,158,"5Hz",[](lv_event_t *){diagnostics::gpsCommand("PAIR050,200");});
        button(672,388,158,"10Hz",[](lv_event_t *){diagnostics::gpsCommand("PAIR050,100");});
        button(834,388,158,"查版本",[](lv_event_t *){diagnostics::gpsCommand("PQTMVERNO");});
        button(24,448,158,"星系全开",[](lv_event_t *){diagnostics::gpsCommand("PAIR066,1,1,1,1,1,0");});
        button(186,448,158,"常用四系统",[](lv_event_t *){diagnostics::gpsCommand("PAIR066,1,1,1,1,0,0");});
        button(348,448,158,"热启",[](lv_event_t *){diagnostics::gpsCommand("PAIR004");});
        button(510,448,158,"温启",[](lv_event_t *){diagnostics::gpsCommand("PAIR005");});
        button(672,448,158,"冷启",[](lv_event_t *){diagnostics::gpsCommand("PAIR006");});
        gpsReply=label(26,516,"暂无应答");
        lv_obj_set_width(gpsReply,976);
        page=previous;
        refresh();
    }
    void detect(){
        if(overlay)return;
        auto original=page;
        overlay=page=lv_obj_create(original);
        lv_obj_remove_style_all(page);
        lv_obj_set_size(page,lv_pct(100),lv_pct(100));
        lv_obj_set_style_bg_opa(page,255,0);
        lv_obj_set_style_bg_color(page,lv_color_hex(0x081421),0);
        label(26,24,"硬件检测中心");
        button(365,10,142,"重新检测",[](lv_event_t*){
            diagnostics::detecting=true;
            diagnostics::retry=true;
            if(!diagnostics::running)diagnostics::start();
        });
        button(520,10,138,"九轴校准",[](lv_event_t*){diagnostics::calibrating=!diagnostics::calibrating;});
        button(672,10,160,"启用探头",[](lv_event_t*){diagnostics::enableWire=true;});
        button(846,10,148,"返回",[](lv_event_t*e){static_cast<Remote*>(lv_event_get_user_data(e))->stopDetection();});
        const char* titles[]={"九轴姿态   BNO055","GPS   LC76G / 9600","气压   BMP390 / 388","车内温湿度   SHT4x","车外温度   DS18B20","环境光   VEML7700","电压与电流   INA226"};
        const int xs[]={24,516,24,24,354,24,684};
        const int ys[]={80,80,178,336,336,414,336};
        const int widths[]={476,476,976,314,314,976,314};
        const int heights[]={90,90,150,76,76,148,76};
        for(int i=0;i<7;i++){
            int x=xs[i],y=ys[i],cardWidth=widths[i],cardHeight=heights[i];
            auto card=lv_obj_create(page);
            lv_obj_remove_style_all(card);
            lv_obj_set_pos(card,x,y);lv_obj_set_size(card,cardWidth,cardHeight);
            lv_obj_set_style_bg_color(card,lv_color_hex(0x12283e),0);
            lv_obj_set_style_bg_opa(card,255,0);lv_obj_set_style_radius(card,16,0);
            lv_obj_remove_flag(card,LV_OBJ_FLAG_SCROLLABLE);
            auto name=label(x+18,y+12,titles[i]);
            lv_obj_set_width(name,cardWidth-36);
            if(i==1){
                lv_obj_set_width(name,320);
                button(x+cardWidth-122,y+18,104,"详情",[](lv_event_t *e){static_cast<Remote*>(lv_event_get_user_data(e))->openGps();});
            }
            if(i==2){
                lv_obj_set_width(name,150);
                p0Back=label(x+185,y+10,"P0 1013.25 hPa · 待GNSS");
                // A one-pixel overprint gives the calibrated baseline a bold appearance.
                p0Emphasis=label(x+186,y+10,"P0 1013.25 hPa · 待GNSS");
                lv_obj_set_width(p0Back,cardWidth-220);
                lv_obj_set_width(p0Emphasis,cardWidth-220);
                lv_obj_set_style_text_color(p0Back,lv_color_hex(0xffd166),0);
                lv_obj_set_style_text_color(p0Emphasis,lv_color_hex(0xffd166),0);
            }
            int valueY=y+(i==2?40:i==5?44:i>=3?42:52);
            values[i]=label(x+18,valueY,"检测中");
            lv_obj_set_width(values[i],cardWidth-(i==1?140:36));
            if(i==5)lv_obj_set_height(values[i],104);
            if(i==2){
                lv_obj_set_height(values[i],54);
                lv_label_set_long_mode(values[i],LV_LABEL_LONG_MODE_WRAP);
            }
            lv_obj_set_style_text_color(values[i],lv_color_hex(0x55e2c4),0);
        }
        hint=label(42,272,"");
        lv_obj_set_width(hint,940);
        lv_obj_set_height(hint,52);
        lv_label_set_long_mode(hint,LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_color(hint,lv_color_hex(0xffc574),0);
        page=original;
        diagnostics::Snapshot blank{};
        for(auto &v:blank.row)strcpy(v,"--");
        portENTER_CRITICAL(&diagnostics::guard);
        diagnostics::latest=blank;
        portEXIT_CRITICAL(&diagnostics::guard);
        diagnostics::start();
        refresh();
    }
    lv_obj_t *page=nullptr,*info=nullptr,*ble=nullptr,*usb=nullptr;
    lv_timer_t *timer=nullptr;
    lv_obj_t *label(int x,int y,const char *s) {
        auto o=lv_label_create(page);
        lv_obj_set_style_text_font(o,p4_font(),0);
        lv_obj_set_style_text_color(o,lv_color_hex(0xe4f4ff),0);
        lv_obj_set_width(o,665);
        lv_label_set_long_mode(o,LV_LABEL_LONG_MODE_CLIP);
        lv_label_set_text(o,s);
        lv_obj_set_pos(o,x,y);
        return o;
    }
    void button(int x,int y,int w,const char *s,lv_event_cb_t cb) {
        auto o=lv_button_create(page);
        lv_obj_set_size(o,w,54); lv_obj_set_pos(o,x,y);
        lv_obj_set_style_radius(o,16,0);
        lv_obj_set_style_bg_color(o,lv_color_hex(0x155bcd),0);
        lv_obj_add_event_cb(o,cb,LV_EVENT_CLICKED,this);
        auto l=lv_label_create(o); lv_label_set_text(l,s);
        lv_obj_set_style_text_font(l,p4_font(),0);
        lv_obj_center(l);
    }
    void refresh() {
        if(overlay){
            diagnostics::Snapshot data;
            portENTER_CRITICAL(&diagnostics::guard);
            data=diagnostics::latest;
            portEXIT_CRITICAL(&diagnostics::guard);
            const bool fresh=data.stamp&&esp_timer_get_time()-data.stamp<3500000;
            if(gpsOverlay){
                if(diagnostics::detecting)lv_label_set_text(gpsState,"正在重新检测…");
                else refreshGps(data,fresh);
                return;
            }
            for(int i=0;i<7;i++){
                const char *text=fresh?data.row[i]:"--";
                if(i==2&&fresh){
                    const char *separator=strchr(data.row[2],'\n');
                    if(separator){
                        char baseline[64];
                        size_t length=std::min(size_t(separator-data.row[2]),sizeof(baseline)-1);
                        memcpy(baseline,data.row[2],length);
                        baseline[length]=0;
                        lv_label_set_text(p0Back,baseline);
                        lv_label_set_text(p0Emphasis,baseline);
                        text=separator+1;
                    }
                }
                lv_label_set_text(values[i],text);
            }
            if(diagnostics::detecting)lv_label_set_text(values[0],"正在重新检测");
            lv_label_set_text(hint,diagnostics::detecting?"正在检测九轴地址及其他已连接传感器":
                !diagnostics::running?"采样停止，请点重新检测":
                diagnostics::calibrating?"停车后缓慢转动模块，分别静置六面\n各项最高 3 级，再点校准返回":
                fresh?data.detail:"传感器数据超时 · 等待重新采样");
            return;
        }
        char buf[256];
        mirror_info(buf,sizeof(buf)); lv_label_set_text(info,buf);
        ble_info(buf,sizeof(buf)); lv_label_set_text(ble,buf);
        snprintf(buf,sizeof(buf),"USB 设备 %d    指针 %d%%    触屏 %s",usb_count(),speed,masked?"已关闭":"已开启");
        lv_label_set_text(usb,usb_count()<0?"USB 主机不可用":buf);
    }
public:
    Remote():App("Remote",&remote_icon,true,false,false) {}
    bool init() override {return true;}
    bool deinit() override {return close();}
    bool pause() override {stopDetection();if(timer) lv_timer_pause(timer); return true;}
    bool resume() override {if(timer) lv_timer_resume(timer); return true;}
    bool back() override {return notifyCoreClosed();}
    bool close() override {
        stopDetection();
        if(timer) lv_timer_delete(timer);
        timer=nullptr;
        if(page && lv_obj_is_valid(page)) lv_obj_delete(page);
        page=nullptr;
        return true;
    }
    bool run() override {
        close();
        page=lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(page);
        lv_obj_set_size(page,lv_pct(100),lv_pct(100));
        lv_obj_set_style_bg_color(page,lv_color_hex(0x07172d),0);
        lv_obj_set_style_bg_grad_color(page,lv_color_hex(0x102f58),0);
        lv_obj_set_style_bg_grad_dir(page,LV_GRAD_DIR_HOR,0);
        lv_obj_set_style_bg_opa(page,255,0);
        label(44,30,"远程控制");
        button(598,20,210,"硬件检测",[](lv_event_t *e){static_cast<Remote*>(lv_event_get_user_data(e))->detect();});
        button(830,20,148,"返回桌面",[](lv_event_t *e){static_cast<Remote*>(lv_event_get_user_data(e))->back();});
        label(44,103,"01    屏幕镜像");
        info=label(44,142,"");
        button(733,123,245,"开启 / 停止",[](lv_event_t *){mirror_toggle();});
        label(44,234,"02    低功耗蓝牙");
        ble=label(44,268,"");
        button(733,233,245,"扫描设备",[](lv_event_t *){ble_scan();});
        button(733,303,110,"1",[](lv_event_t *){ble_choose(0);});
        button(861,303,117,"2",[](lv_event_t *){ble_choose(1);});
        label(44,407,"03    USB 与鼠标");
        usb=label(44,450,"");
        button(733,400,245,"鼠标速度",[](lv_event_t *){speed=speed==100?150:speed==150?75:100;});
        button(733,470,245,"触屏开关",[](lv_event_t *){
            if (physical && (masked || usb_count()>0)) {
                masked=!masked;
            }
        });
        refresh();
        timer=lv_timer_create([](lv_timer_t *t){static_cast<Remote*>(lv_timer_get_user_data(t))->refresh();},500,this);
        return true;
    }
};
ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR(systems::base::App, Remote, "Remote", []()
{
    return std::make_shared<Remote>();
})
}
#include "features/map/Cruise.inc"
