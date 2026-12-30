// Theme settings: global day/night mode, panel brightness and night map veil.
// Every control starts at content x 734 (screen x 500). The left side of the
// touch panel is dead, and the first layout put the automatic mode button
// inside that dead area, so it could never be pressed.
bool theme_view=false;
#ifndef P4_SIM
// Content coordinates, the same space the map page uses.
constexpr int theme_bar_x=734, theme_bar_w=170, theme_bar_h=18;
constexpr int theme_mode_y=130, theme_mode_h=56, theme_mode_w=86, theme_mode_gap=8;
constexpr int theme_bright_y=248, theme_dim_y=334;
constexpr int theme_step_w=45, theme_minus_x=910, theme_plus_x=960;
constexpr int theme_step_h=46;
int theme_down=-1;
bool theme_dragging=false;
uint32_t theme_parent{};
// Signature of the painted values, so an unchanged page costs no redraw.
int theme_shown=-1;

// Mode buttons: 0 = auto, 1 = day, 2 = night. -1 when the point misses them.
int theme_mode_at(int x,int y)
{
    if (y<theme_mode_y || y>=theme_mode_y+theme_mode_h) return -1;
    for (int i=0;i<3;++i) {
        const int left=theme_bar_x+i*(theme_mode_w+theme_mode_gap);
        if (x>=left && x<left+theme_mode_w) return i;
    }
    return -1;
}
// 1 = brightness bar, 2 = veil bar, 0 = none. Fills which and value.
int theme_bar_at(int x,int y,int &which,int &value)
{
    const int tops[2]={theme_bright_y,theme_dim_y};
    const int tops_max[2]={100,80};
    for (int i=0;i<2;++i) {
        if (y<tops[i]-12 || y>=tops[i]+theme_bar_h+12) continue;
        if (x<theme_bar_x || x>=theme_bar_x+theme_bar_w) continue;
        which=i;
        value=int((x-theme_bar_x)*tops_max[i]/(theme_bar_w-1));
        return i+1;
    }
    return 0;
}
// -1 / +1 for the step buttons beside a bar, 0 otherwise. Fills which.
int theme_step_at(int x,int y,int &which)
{
    const int tops[2]={theme_bright_y,theme_dim_y};
    for (int i=0;i<2;++i) {
        if (y<tops[i]-14 || y>=tops[i]+theme_bar_h+14) continue;
        if (x>=theme_minus_x && x<theme_minus_x+theme_step_w) { which=i; return -1; }
        if (x>=theme_plus_x && x<theme_plus_x+theme_step_w) { which=i; return 1; }
    }
    return 0;
}
void theme_set_bar(int which,int value)
{
    if (which==0) theme::save_bright(uint8_t(value),theme_parent);
    else theme::save_dim(uint8_t(value),theme_parent);
}
void enter_theme()
{
    if (theme_view) return;
    trace::Scope t({"system","theme","theme_open"});
    theme_parent=t.id();
    leave_map();
    if (sensor_view) sensor_leave();
    theme_down=-1;
    theme_dragging=false;
    theme_shown=-1;
    theme_view=true;
    lv_obj_invalidate(page);
}
void leave_theme()
{
    if (!theme_view) return;
    trace::Scope t({"system","theme","theme_close"});
    theme_view=false;
    theme_down=-1;
    theme_dragging=false;
    lv_obj_invalidate(page);
}
void paint_theme(Painter &p)
{
    p.section(266,27,"主题设置");
    p.rect(250,78,758,427,18,0x112442,0x35516e);
    p.text(theme_bar_x,101,"昼夜模式",muted);
    const char *const names[]={"自动","白天","黑天"};
    const uint8_t mode=theme::mode();
    for (int i=0;i<3;++i) {
        const int x=theme_bar_x+i*(theme_mode_w+theme_mode_gap);
        const bool on=mode==uint8_t(i);
        p.rect(x,theme_mode_y,theme_mode_w,theme_mode_h,12,theme_down==i ? 0x02839b :
               on ? 0x116081 : 0x203553,on ? aqua : 0x4177a0);
        p.text(x+23,theme_mode_y+18,names[i],on ? white : muted);
    }
    char value[16];
    const int tops[2]={theme_bright_y,theme_dim_y};
    const char *const labels[]={"屏幕亮度","夜间地图压暗"};
    const int current[2]={int(theme::bright()),int(theme::dim())};
    const int full[2]={100,80};
    const uint32_t fills[2]={0x38c8ff,0x7c8cff};
    for (int i=0;i<2;++i) {
        p.text(theme_bar_x,tops[i]-34,labels[i],muted);
        std::snprintf(value,sizeof(value),"%d%%",current[i]);
        p.text(theme_bar_x+150,tops[i]-34,value,white);
        p.rect(theme_bar_x,tops[i],theme_bar_w,theme_bar_h,9,0x35435b);
        const int span=current[i]*theme_bar_w/full[i];
        if (span>0) p.rect(theme_bar_x,tops[i],span,theme_bar_h,9,fills[i]);
        const int y=tops[i]-14;
        p.rect(theme_minus_x,y,theme_step_w,theme_step_h,12,
               theme_down==10+i*2 ? 0x02839b : 0x203553,0x4177a0);
        p.text(theme_minus_x+16,y+12,"-",white,&settings_title);
        p.rect(theme_plus_x,y,theme_step_w,theme_step_h,12,
               theme_down==11+i*2 ? 0x02839b : 0x203553,0x4177a0);
        p.text(theme_plus_x+16,y+12,"+",white,&settings_title);
    }
    const char *why="读取中";
    switch (theme::source()) {
    case theme::Source::Forced: why="手动指定"; break;
    case theme::Source::Light: why="光照传感器"; break;
    case theme::Source::Clock: why="时钟 18:00 至 06:00"; break;
    case theme::Source::Unsynchronised: why="未校时，按白天"; break;
    default: break;
    }
    const bool dark=theme::night();
    p.text(277,396,"当前判定",muted);
    p.text(377,396,dark ? "黑天" : "白天",dark ? 0x8fb4ff : white);
    p.text(457,396,why,muted);
    p.text(277,428,"实际背光",muted);
    std::snprintf(value,sizeof(value),"%d%%",theme::backlight());
    p.text(377,428,value,aqua);
    p.hint(277,464,"夜间自动降低背光，地图额外压暗；状态栏与手势条不受影响");
}
void theme_touch(lv_event_t *e)
{
    if (!theme_view) return;
    const auto code=lv_event_get_code(e);
    auto *in=lv_indev_active();
    lv_point_t point{};
    if (in) lv_indev_get_point(in,&point);
    const int x=point.x-content_dx,y=point.y-top;
    int which=0,value=0;
    if (code==LV_EVENT_PRESSED) {
        const int mode=theme_mode_at(x,y);
        const int bar=theme_bar_at(x,y,which,value);
        const int step=theme_step_at(x,y,which);
        theme_dragging=false;
        if (mode>=0) theme_down=mode;
        else if (bar) {
            theme_down=20+which;
            theme_dragging=true;
            theme_set_bar(which,value);
        } else if (step) theme_down=10+which*2+(step>0);
        else theme_down=-1;
    } else if (code==LV_EVENT_PRESSING) {
        if (theme_dragging && theme_bar_at(x,y,which,value)) theme_set_bar(which,value);
    } else {
        theme_down=-1;
        theme_dragging=false;
    }
    lv_obj_invalidate(page);
}
void theme_click(int x,int y)
{
    if (!theme_view) return;
    const int mode=theme_mode_at(x,y);
    if (mode>=0) {
        theme::save_mode(uint8_t(mode),theme_parent);
        lv_obj_invalidate(page);
        return;
    }
    int which=0;
    const int step=theme_step_at(x,y,which);
    if (!step) return;
    const int base=which==0 ? int(theme::bright()) : int(theme::dim());
    theme_set_bar(which,base+step*5);
    lv_obj_invalidate(page);
}
void poll_theme()
{
    if (!theme_view) return;
    theme::poll(theme_parent);
    int signature=theme::mode();
    signature=signature*131+theme::bright();
    signature=signature*131+theme::dim();
    signature=signature*131+(theme::night() ? 1 : 0);
    signature=signature*131+int(theme::source());
    signature=signature*131+theme::backlight();
    if (signature==theme_shown) return;
    theme_shown=signature;
    lv_obj_invalidate(page);
}
#else
void enter_theme() {}
void leave_theme() {}
void paint_theme(Painter &) {}
void theme_touch(lv_event_t *) {}
void theme_click(int,int) {}
void poll_theme() {}
#endif
