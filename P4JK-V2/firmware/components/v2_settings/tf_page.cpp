#ifndef P4_SIM
#include "v2_fonts.hpp"
#include "map_config.hpp"
#include "v2_track.hpp"
#include "v2_rest.hpp"
#include "v2_theme.hpp"
#endif
#include "v2_settings.hpp"
#include "v2_trace.hpp"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "v2_storage.hpp"
#include "v2_file_server.hpp"
#include "../v2_sensors/include/Detection.hpp"
#include <cmath>
#include <new>
#include <initializer_list>
#ifndef P4_SIM
#include "esp_heap_caps.h"
#endif

extern "C" {
LV_FONT_DECLARE(settings_body)
LV_FONT_DECLARE(settings_title)
LV_FONT_DECLARE(settings_number)
LV_FONT_DECLARE(settings_sensor)
}

namespace v2::settings {
namespace {
constexpr uint32_t white=0xf4f8ff, muted=0xa3b6d2, aqua=0x55dfff, dim=0x7c91af;
lv_obj_t *page;
Navigate route;
#ifdef P4_SIM
constexpr bool demo=true;
#else
constexpr bool demo=false;
#endif
using storage::State;
using storage::Action;
storage::View data{};
bool service, refreshed;
files::View server{};
char transfer[112];
void refresh_server()
{
    server=files::view();
    service=server.active();
    const bool sending=server.phase==files::Phase::Upload || server.phase==files::Phase::Download;
    if (sending) {
        const unsigned pct=server.total ? unsigned(server.done*100/server.total) : 0;
        std::snprintf(transfer,sizeof(transfer),"连接 %u    %s  %u%%    %llu KiB/s",
            server.clients,server.phase==files::Phase::Upload ? "上传" : "下载",pct,
            (unsigned long long)(server.speed/1024));
    } else if (server.phase==files::Phase::Failed) {
        std::snprintf(transfer,sizeof(transfer),"服务失败 0x%X，请检查网络和端口",unsigned(server.error));
    } else std::snprintf(transfer,sizeof(transfer),"连接 %u    免密码访问，仅限可信局域网",server.clients);
}
bool dialog, holding;
Action choice;
uint32_t began, progress, revision;
trace::Operation prompt{};
char items[7][96], feedback[112];

void dismiss()
{
    if (dialog) trace::finish(prompt,ESP_ERR_INVALID_STATE);
    holding=dialog=false;
    progress=0;
}
char bus[64], used_text[32], total_text[32], free_text[48], detail[96];

void capacity(char *out,size_t size,uint64_t bytes)
{
    const uint64_t unit=bytes>=1000000000000ULL ? 1000000000000ULL :
                        bytes>=1000000000 ? 1000000000 : 1000000;
    const char *suffix=unit==1000000000000ULL ? "TB" : unit==1000000000 ? "GB" : "MB";
    const auto n=(bytes+unit/20)/(unit/10);
    std::snprintf(out,size,"%u.%u %s",unsigned(n/10),unsigned(n%10),suffix);
}

const char *headline()
{
    if (data.error==ESP_ERR_NO_MEM) return "资源不足";
    if (data.last==Action::Format && data.state==State::ReadFailed) return "格式化或重挂失败";
    switch (data.state) {
    case State::Offline: return "TF 卡已安全卸载";
    case State::Mounting: return "挂载中";
    case State::MountFailed: return "检查卡或文件系统";
    case State::Formatting: return "正在格式化";
    case State::Cleaning: return "正在清理缓存";
    case State::Reading: return "正在刷新";
    case State::ReadFailed: return "容量读取失败";
    case State::Ejecting: return "正在卸载";
    case State::CleanupFailed: return "卸载失败请重启";
    default: return "未就绪";
    }
}

void update()
{
    data=storage::view();
    refresh_server();
    if (dialog && data.revision!=revision) dismiss();
    feedback[0]=0;
    if (data.state!=State::Ready) {
        refreshed=false;
        std::snprintf(detail,sizeof(detail),"错误码 0x%X",unsigned(data.error));
        return;
    }
    const char *const names[]={"/maps  离线地图","/tracks  轨迹日志","/themes  主题壁纸",
                              "/ota  固件升级","/sys  系统文件","/fonts  中文字体","其他"};
    if (data.indexed) for (unsigned i=0;i<7;++i) {
        char amount[24];
        capacity(amount,sizeof(amount),data.bytes[i]);
        std::snprintf(items[i],sizeof(items[i]),"%s   %s   (%u 文件)",names[i],amount,unsigned(data.files[i]));
    }
    if (data.last==Action::Format && data.error!=ESP_OK && data.error!=ESP_ERR_NO_MEM)
        std::snprintf(feedback,sizeof(feedback),"目录或统计异常，请检查");
    else if (data.error!=ESP_OK)
        std::snprintf(feedback,sizeof(feedback),"操作异常 0x%X",unsigned(data.error));
    else if (data.last==Action::Format)
        std::snprintf(feedback,sizeof(feedback),"格式化完成，已用 %u 秒",unsigned(data.elapsed_s));
    else if (data.last==Action::Clean)
        std::snprintf(feedback,sizeof(feedback),"已清理 %u 个临时文件",unsigned(data.removed));
    if (data.khz)
        std::snprintf(bus,sizeof(bus),"已挂载  SDMMC %u-bit  %u.%u MHz",data.width,data.khz/1000,data.khz%1000/100);
    else std::snprintf(bus,sizeof(bus),"已挂载  SDMMC %u-bit",data.width);
    capacity(used_text,sizeof(used_text),data.total-data.available);
    char temp[28];
    capacity(temp,sizeof(temp),data.total);
    std::snprintf(total_text,sizeof(total_text),"/ %s",temp);
    capacity(temp,sizeof(temp),data.available);
    const unsigned pct=unsigned((data.available*1000+data.total/2)/data.total);
    std::snprintf(free_text,sizeof(free_text),"%s  (%u.%u%%)",temp,pct/10,pct%10);
    std::snprintf(detail,sizeof(detail),"已用 %llu B     可用 %llu B",
                  (unsigned long long)(data.total-data.available),(unsigned long long)data.available);
}
constexpr int top=44;
// Keep content coordinates local to the existing 758 px layout.
constexpr int content_dx=-234, nav_dx=780;
constexpr int footer_x[]={584,744,832,920};
constexpr int footer_w[]={150,82,82,88};

// Coordinates relative to the usable area between status and gesture bars.
// All draw strings have static storage. No extra canvas or screenshot buffer.
struct Painter {
    lv_layer_t *layer;
    int dx=0;
    void rect(int x,int y,int w,int h,int radius,uint32_t color,uint32_t border=0,uint32_t end=0)
    {
        lv_area_t area{x+dx,top+y,x+dx+w-1,top+y+h-1};
        lv_draw_rect_dsc_t r;
        lv_draw_rect_dsc_init(&r);
        r.radius=radius;
        r.bg_color=lv_color_hex(color);
        if (border) {
            r.border_width=1;
            r.border_color=lv_color_hex(border);
        }
        if (end) {
            r.bg_grad.dir=LV_GRAD_DIR_VER;
            r.bg_grad.stops_count=2;
            r.bg_grad.stops[0].color=r.bg_color;
            r.bg_grad.stops[1].color=lv_color_hex(end);
            r.bg_grad.stops[0].opa=r.bg_grad.stops[1].opa=LV_OPA_COVER;
            r.bg_grad.stops[0].frac=0;
            r.bg_grad.stops[1].frac=255;
        }
        lv_draw_rect(layer,&r,&area);
    }
    void text(int x,int y,const char *s,uint32_t color=white,const lv_font_t *font=&settings_body,int right=0)
    {
        lv_draw_label_dsc_t l;
        lv_draw_label_dsc_init(&l);
        l.text=s;
#ifndef P4_SIM
        if (font==&settings_body)
            font=fonts::face(fonts::Role::Detail,font);
        else if (font==&settings_title)
            font=fonts::face(fonts::Role::Title,font);
        else if (font==&settings_number)
            font=fonts::face(fonts::Role::Number,font);
#endif
        l.font=font;
        l.color=lv_color_hex(color);
        if (right) l.align=LV_TEXT_ALIGN_RIGHT;
        lv_area_t area{x+dx,top+y,right ? right+dx : dx==content_dx ? 778 : 1023,top+y+font->line_height-1};
        lv_draw_label(layer,&l,&area);
    }
    void action(int x,int y,const char *s,uint32_t color,bool selected=false)
    {
#ifdef P4_SIM
        (void)selected;
        text(x,y,s,color,&settings_title);
#else
        text(x,y,s,color,fonts::face(selected ? fonts::Role::Selected : fonts::Role::Body,&settings_title));
#endif
    }
    void section(int x,int y,const char *s)
    {
#ifdef P4_SIM
        text(x,y,s,white,&settings_title);
#else
        text(x,y,s,white,fonts::face(fonts::Role::Section,&settings_title));
#endif
    }
    void button(int x,int y,const char *s,uint32_t color=white)
    {
#ifdef P4_SIM
        text(x,y,s,color);
#else
        text(x,y,s,color,fonts::face(fonts::Role::Button,&settings_body));
#endif
    }
    void hint(int x,int y,const char *s)
    {
#ifdef P4_SIM
        text(x,y,s,muted);
#else
        text(x,y,s,muted,fonts::face(fonts::Role::Hint,&settings_body));
#endif
    }
    void icon(int x,int y,const char *s,uint32_t color=muted)
    {
        text(x,y,s,color,&lv_font_montserrat_20);
    }
};

#include "sensor_page.inc"
#include "map_page.inc"
#ifdef P4_SIM
constexpr int tripCount=3;
#else
constexpr int tripCount=4;
#endif
constexpr int tripWidth=196/tripCount;
#include "theme_page.inc"

void paint(lv_event_t *e)
{
    Painter p{lv_event_get_layer(e)};
    const bool card=data.state==State::Ready;
    const bool idle=!service && !data.busy() && data.state!=State::CleanupFailed;
    if (dialog) {
        const bool format=choice==Action::Format;
        p.rect(0,0,1024,520,0,0x060f23,0,0x102750);
        p.rect(152,69,820,374,22,0x192942,0x3a5273,0x112039);
        p.icon(191,110,LV_SYMBOL_WARNING,format ? 0xff857e : aqua);
        p.text(231,108,format ? "格式化 TF 卡" : "清理缓存",white,&settings_title);
        p.text(193,165,"已用容量",muted);
        p.text(285,164,used_text);
        p.text(404,164,total_text,muted);
        if (demo) p.text(785,112,"模拟数据",aqua);
        p.text(193,218,format ? "将清除整张 TF 卡上的所有数据，无法撤销。请先备份。" :
            "仅清理 /sys/cache 中的普通 .tmp 临时文件，不清理子目录。",0xffb198);
        p.text(193,257,format ? "格式化期间请勿断电或拔卡。提前松开或移出按钮可停止确认。" :
            "地图、轨迹、字体和升级包将保留。",muted);
        p.rect(496,331,164,65,13,0x2c405e,0x486589);
        p.button(560,353,"取消");
        p.rect(678,331,248,65,13,format ? 0x922e3c : 0x116081,format ? 0xf46870 : aqua);
        p.button(738,352,format ? "长按 3 秒格式化" : "确认清理缓存");
        if (progress) p.rect(689,385,int(progress*226/30),5,2,0xffdf9d);
        return;
    }
    p.rect(0,0,1024,520,0,0x050c22,0,0x102750);
    p.dx=nav_dx;
    p.rect(14,10,216,502,18,0x19263f,0x395278,0x183761);
    p.icon(35,31,LV_SYMBOL_SETTINGS);
    p.text(70,29,"设置中心",white,&settings_title);
    p.rect(15,75,214,1,0,0x354869);
    const char *const tabs[]={"出行设置","","传感器检测","TF 卡管理","WiFi 设置","OTA 升级","主题设置"};
    const char *const icons[]={LV_SYMBOL_TINT,LV_SYMBOL_GPS,LV_SYMBOL_EYE_OPEN,LV_SYMBOL_SD_CARD,
                               LV_SYMBOL_WIFI,LV_SYMBOL_UPLOAD,LV_SYMBOL_IMAGE};
    for (int i=0;i<7;++i) {
        const int y=89+i*53;
        if (i==1) {
            const char *names[]={"天气","地图","轨迹","疲劳"};
            for (int j=0;j<tripCount;j++) {
                bool on=map_tab && travel==j;
                p.rect(24+tripWidth*j,y,tripWidth-2,44,9,on?0x046d80:0x223858,on?aqua:0x344965);
                p.text(29+tripWidth*j,y+9,names[j],on?aqua:white);
            }
            continue;
        }
        const bool selected=i==(map_tab?0:sensor_view?2:theme_view?6:3);
        if (selected) {
            p.rect(14,y,4,45,2,aqua);
            p.rect(25,y,194,45,10,0x184d72,0x48cfff,0x22608b);
        }
        const bool ready_tab=i<=4 || i==6;
        p.icon(38,y+11,icons[i],selected ? aqua : ready_tab ? white : dim);
        p.action(74,y+8,tabs[i],selected || ready_tab ? white : muted,selected);
    }
    p.rect(28,462,188,1,0,0x365077);
    p.icon(38,475,LV_SYMBOL_LIST);
    p.button(74,476,"系统信息");
    p.dx=content_dx;
    p.rect(869,17,139,47,12,0x203553,0x445f81);
    p.icon(885,29,LV_SYMBOL_LEFT,white);
    p.button(907,30,"返回桌面");
    if (map_tab) { paint_map(p); return; }
    if (sensor_view) { paint_sensor(p); return; }
    if (theme_view) { paint_theme(p); return; }
    p.text(252,29,"TF 卡管理",white,&settings_title);
    p.rect(390,25,237,32,9,card ? 0x0a3435 : 0x213047);
    p.rect(400,37,8,8,4,card ? 0x44dd91 : muted);
    p.text(414,31,card ? bus : headline(),
           card ? 0x5be5a1 : muted);
    if (demo) p.text(645,90,"模拟数据",0xffc666);
    p.rect(735,17,124,47,12,0x172b49,0x365071);
    p.icon(750,29,LV_SYMBOL_WIFI,aqua);
    p.button(779,30,"WiFi 设置");

    p.rect(250,76,758,220,16,0x1b2944,0x354a68,0x14223c);
    p.section(270,89,"容量总览");
    if (idle && data.attached()) p.button(880,89,"刷新统计",aqua);
    if (data.error==ESP_ERR_NO_MEM && card) p.text(471,89,"资源不足，请重试",0xffab87);
    if (card) {
        p.text(270,119,used_text,white,&settings_number);
        p.text(451,129,total_text,muted,&settings_title);
        p.text(660,130,"可用容量",muted);
        p.text(739,126,free_text,data.available ? white : 0xff8181,&settings_title);
        if (!data.indexed || !data.available) {
            const int used=int((data.total-data.available)*718/data.total);
            p.rect(270,164,718,17,6,0x35435b);
            if (used) p.rect(270,164,used,17,6,data.available ? 0x428dff : 0xf05255);
            p.text(270,202,detail);
            p.text(270,249,data.available ? "目录统计未完成，请重试" : "存储卡已满",data.available ? muted : 0xff8181);
        } else {
        // File sizes exclude FAT metadata and cluster slack.
        constexpr uint32_t colors[]={0x428dff,0x30c780,0xffc62f,0xb05cf8,0xff8638,0x32d6e3,0xa9b8ce};
        p.rect(270,164,718,17,6,0x35435b);
        const auto used=data.total-data.available;
        const int occupied=int(used*718/data.total);
        if (occupied) p.rect(270,164,occupied,17,3,0x7286a5);
        uint64_t sum=0;
        for (int i=0;i<7;++i) {
            int start=int(sum*718/data.total);
            sum+=data.bytes[i]>used-sum ? used-sum : data.bytes[i];
            int span=int(sum*718/data.total)-start;
            if (span>0) p.rect(270+start,164,span>2 ? span-1 : span,17,2,colors[i]);
            const int x=270+365*(i%2), y=191+24*(i/2);
            p.rect(x,y+5,12,12,3,colors[i]);
            p.text(x+20,y,items[i],0xd3def0);
        }
        }
    } else {
        p.icon(615,141,LV_SYMBOL_SD_CARD);
        p.text(527,181,headline(),white,&settings_title);
        if (data.state==State::Formatting) {
            using storage::FormatStep;
            const char *step="格式化并重新挂载";
            switch (data.step) {
            case FormatStep::Verify: step="校验容量"; break;
            case FormatStep::Directories: step="创建目录"; break;
            case FormatStep::Capacity: step="读取容量"; break;
            case FormatStep::Scan: step="统计文件"; break;
            default: break;
            }
            static char line[96];
            std::snprintf(line,sizeof(line),"%s    已用 %u 分 %02u 秒",step,
                          unsigned(data.elapsed_s/60),unsigned(data.elapsed_s%60));
            p.text(504,215,line,aqua);
            const bool slow=data.elapsed_s>=120;
            p.text(504,248,slow ? "耗时较长，请保持供电，勿拔卡" : "请勿断电或拔卡",slow ? 0xffab87 : muted);
        }
        else if (data.error!=ESP_OK) p.text(520,221,detail,0xffab87);
        else if (!data.busy()) p.hint(516,221,"点击下方重新挂载");
    }
    p.rect(250,310,758,139,16,0x192944,0x364d71,0x1a3258);
    p.section(270,325,"WiFi 文件服务");
    using files::Phase;
    const auto phase=server.phase;
    const char *caption=phase==Phase::Waiting ? "等待网络" : phase==Phase::Closing ? "关闭中" :
        phase==Phase::Failed ? "启动失败" : service ? "已开启" : card ? "已关闭" : "不可用";
    p.text(832,329,caption,service ? 0x59e29a : muted);
    p.rect(923,323,60,32,16,service ? 0x22b76b : 0x415573);
    p.rect(service ? 953 : 927,327,24,24,12,white);
    p.text(270,370,demo ? "本机测试地址" : "局域网上传地址",muted);
    p.text(404,370,server.address[0] ? server.address : service ? "请稍候" : "服务未开启",service ? aqua : muted);
    if (service || phase==Phase::Failed) p.text(270,408,transfer,muted);
    else p.hint(270,408,"文件上传无需密码，仅在可信局域网开启");
    if (service) p.hint(756,370,"关闭服务后可管理存储卡");
    if (sensor_failed) p.text(744,408,"采集未启动，请重试",0xff988c);
    else if (card && feedback[0]) p.text(744,408,feedback,data.error ? 0xff988c : aqua);
    else if (refreshed && card) p.text(850,408,"已刷新统计",aqua);
    const char *const buttons[]={"刷新统计","清理缓存",data.attached() ? "安全卸载" : "重新挂载","格式化"};
    for (int i=0;i<4;++i) {
        const int x=footer_x[i];
        const bool enabled=idle && ((i==0 && data.attached()) || i==2 || (card && !service));
        p.rect(x,463,footer_w[i],47,11,i==3 ? (enabled ? 0x942c3b : 0x612638) : enabled ? 0x24476d : 0x20324c,
               i==3 ? 0x974759 : enabled ? 0x4f739e : 0x364866);
        const auto color=i==3 && !enabled ? 0xe4959e : enabled ? white : dim;
        if (!i) p.icon(x+20,475,LV_SYMBOL_REFRESH,color);
        p.button(x+(!i?50:i==3?17:5),476,buttons[i],color);
    }
}

void approve()
{
    const auto err=storage::confirm(choice,revision,prompt.id);
    trace::finish(prompt,err);
    dialog=holding=false;
    progress=0;
    update();
    if (err!=ESP_OK) std::snprintf(feedback,sizeof(feedback),"请求未执行，请重试");
    lv_obj_invalidate(page);
}

bool menu_press=false;
int menu_x{},menu_y{};
int menu_row(int y)
{
    if (y>=463 && y<510) return 7;
    if (y<89 || y>=452 || (y-89)%53>=45) return -1;
    return (y-89)/53;
}
void menu_release(int nx,int y)
{
    if (!route || dialog || menu_row(y)<0 || menu_row(y)==5) return;
    if (y>=407 && y<452) { enter_theme(); return; }
    // Every other tab leaves the theme page first.
    leave_theme();
    if ((y>=89 && y<134) || (y>=142 && y<187)) {
#ifndef P4_SIM
        correction={};
#endif
        travel=y<134?1:(nx-24)/tripWidth;
        enter_map();
        lv_obj_invalidate(page);
        return;
    }
    if ((y>=195 && y<240) || (y>=248 && y<293) || (y>=301 && y<346)) leave_map();
    if (y>=195 && y<240) sensor_enter();
    else if (y>=248 && y<293) {
        if (sensor_view) sensor_leave();
        update(); lv_obj_invalidate(page);
    } else if (y>=301 && y<346) {
        if (sensor_view) { sensor_leave(); update(); lv_obj_invalidate(page); }
        route(Route::Wifi);
    } else if (y>=463 && y<510) route(Route::Monitor);
}

void hold(lv_event_t *e)
{
    const auto event=lv_event_get_code(e);
    auto *input=lv_indev_active();
    lv_point_t pos{};
    if (input) lv_indev_get_point(input,&pos);
    if (event==LV_EVENT_PRESSED) {
        menu_press=!dialog && input && pos.x>=nav_dx;
        menu_x=pos.x-nav_dx;
        menu_y=pos.y-top;
    }
    if (menu_press) {
        if (event==LV_EVENT_PRESS_LOST) menu_press=false;
        if (event==LV_EVENT_RELEASED) {
            menu_press=false;
            const int dx=pos.x-nav_dx-menu_x,dy=pos.y-top-menu_y;
            if (input && menu_x>=24 && menu_x<219 && dx>=-32 && dx<=32 &&
                dy>=-22 && dy<=22 && (menu_row(pos.y-top)<0 || menu_row(pos.y-top)==menu_row(menu_y)))
                menu_release(menu_x,menu_y);
        }
        return;
    }
    if (map_tab) { map_touch(e); return; }
    if (theme_view) { theme_touch(e); return; }
    if (!dialog || choice!=Action::Format) return;
    const auto code=lv_event_get_code(e);
    auto *in=lv_indev_active();
    lv_point_t point{};
    if (in) lv_indev_get_point(in,&point);
    const bool inside=in && point.x>=678 && point.x<926 && point.y>=top+331 && point.y<top+396;
    if (!inside || code==LV_EVENT_RELEASED || code==LV_EVENT_PRESS_LOST) {
        if (holding) lv_obj_invalidate(page);
        holding=false;
        progress=0;
    } else if (code==LV_EVENT_PRESSED) {
        holding=true;
        began=lv_tick_get();
    } else if (holding && code==LV_EVENT_PRESSING) {
        const auto elapsed=lv_tick_elaps(began);
        if (elapsed>=3000) {
            lv_indev_wait_release(in);
            approve();
        } else if (progress!=elapsed/100) {
            progress=elapsed/100;
            lv_obj_invalidate(page);
        }
    }
}

void click(lv_event_t *e)
{
    auto *in=lv_indev_active();
    if (!in || !route || (map_tab && map_captured())) return;
    lv_point_t point{};
    lv_indev_get_point(in,&point);
    const int y=point.y-top;
    if (dialog) {
        if (y>=331 && y<396) {
            if (point.x>=496 && point.x<660) { dismiss(); lv_obj_invalidate(page); }
            else if (choice==Action::Clean && point.x>=678 && point.x<926) approve();
        }
        return;
    }
    const int x=point.x-content_dx;
    if (point.x>=nav_dx || menu_press) return;
    if (y>=17 && y<64 && x>=869 && x<1008) { route(Route::Home); return; }
    if (map_tab) return;
    if (sensor_view) { sensor_click(x,y); return; }
    if (theme_view) { theme_click(x,y); return; }
    if (y>=17 && y<64 && x>=735 && x<859) { route(Route::Wifi); return; }
    if (data.busy() || data.state==State::CleanupFailed) return;
    if (data.state==State::Ready && x>=815 && x<997 && y>=312 && y<364) {
        if (server.phase==files::Phase::Closing) return;
        trace::Scope toggle({"system","settings","files_toggle"});
        toggle.result=files::enable(!service,toggle.id());
        update();
        lv_obj_invalidate(page);
        return;
    }
    if (service) return;
    int button=-1;
    if (y>=463 && y<510) for (int i=0;i<4;++i)
        if (x>=footer_x[i] && x<footer_x[i]+footer_w[i]) button=i;
    if (data.state==State::Ready && (button==1 || button==3)) {
        choice=button==3 ? Action::Format : Action::Clean;
        prompt=trace::begin({"system","settings",choice==Action::Format ? "tf_format_prompt" : "tf_clean_prompt"});
        revision=data.revision;
        dialog=true;
    } else if (button==2) {
        refreshed=false;
        storage::request(data.attached() ? Action::Eject : Action::Mount);
        update();
    } else if (data.attached() && (button==0 ||
                                  (x>=853 && x<989 && y>=77 && y<120))) {
        refreshed=storage::request(Action::Refresh)==ESP_OK;
        update();
    } else return;
    lv_obj_invalidate(lv_event_get_target_obj(e));
}
}

bool open(lv_obj_t *parent,Navigate callback)
{
    if (page) return true;
    page=lv_obj_create(parent);
    if (!page) return false;
    route=callback;
    sensor_failed=false;
    update();
    refreshed=false;
    lv_obj_remove_style_all(page);
    lv_obj_set_pos(page,0,top);
    lv_obj_set_size(page,1024,520);
    lv_obj_remove_flag(page,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(page,LV_OBJ_FLAG_CLICKABLE);
    if (!lv_obj_add_event_cb(page,paint,LV_EVENT_DRAW_MAIN,nullptr) ||
        !lv_obj_add_event_cb(page,hold,LV_EVENT_PRESSED,nullptr) ||
        !lv_obj_add_event_cb(page,hold,LV_EVENT_PRESSING,nullptr) ||
        !lv_obj_add_event_cb(page,hold,LV_EVENT_RELEASED,nullptr) ||
        !lv_obj_add_event_cb(page,hold,LV_EVENT_PRESS_LOST,nullptr) ||
        !lv_obj_add_event_cb(page,click,LV_EVENT_SHORT_CLICKED,nullptr)) {
        close();
        return false;
    }
    return true;
}

void poll()
{
    if (!page) return;
    if (map_tab) { poll_map(); return; }
    if (sensor_view) { sensor_poll(); return; }
    if (theme_view) { poll_theme(); return; }
    const auto current=storage::view();
    if (current.revision==data.revision) {
        if (current.state==State::Formatting && current.elapsed_s!=data.elapsed_s) {
            data.elapsed_s=current.elapsed_s;
            lv_area_t area;
            lv_obj_get_coords(page,&area);
            area.x1+=490+content_dx;
            area.x2=area.x1+450;
            area.y1+=210;
            area.y2=area.y1+66;
            lv_obj_invalidate_area(page,&area);
        }
        if (files::view().revision!=server.revision) {
            refresh_server();
            lv_obj_invalidate(page);
        }
        return;
    }
    update();
    if (data.state==State::Ready && data.error==ESP_OK) refreshed=true;
    lv_obj_invalidate(page);
}

void close()
{
    leave_map();
    if (sensor_view) sensor_leave();
    leave_theme();
    dismiss();
    if (page) lv_obj_delete(page);
    page=nullptr;
    menu_press=false;
    route=nullptr;
    refreshed=false;
}
#ifdef P4_SIM
bool mounted() { return data.attached(); }
bool sharing() { return service; }
#endif
}
