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
uint32_t theme_shown=UINT32_MAX;
int drag_start{};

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
    if (which==0) theme::save_bright(uint8_t(value<10?10:value>100?100:value),theme_parent);
    else theme::save_dim(uint8_t(value<0?0:value>80?80:value),theme_parent);
}
void drag_value(int which,int x)
{
    int offset=x-theme_bar_x;
    if (offset<0) offset=0;
    if (offset>=theme_bar_w) offset=theme_bar_w-1;
    const int value=offset*(which?80:100)/(theme_bar_w-1);
    if (which) theme::preview_dim(value);
    else theme::preview_bright(value);
}
void end_drag(bool commit)
{
    if (!theme_dragging) return;
    const int which=theme_down-20;
    const int now=which?theme::dim():theme::bright();
    if (!commit) {
        if (which) theme::preview_dim(drag_start);
        else theme::preview_bright(drag_start);
    } else if (now!=drag_start) theme_set_bar(which,now);
    theme_dragging=false;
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
    theme_shown=UINT32_MAX;
    theme_view=true;
    lv_obj_invalidate(page);
}
void leave_theme()
{
    if (!theme_view) return;
    trace::Scope t({"system","theme","theme_close"});
    end_drag(false);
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
    // Small schematic, darkened with the same black veil as the night map.
    p.text(280,101,"夜间地图预览",muted);
    p.rect(280,138,410,220,14,0x152d46);
    p.rect(288,146,394,204,6,0xcbdacc);
    p.rect(306,161,125,64,5,0x86b98b);
    p.rect(536,146,34,204,0,0x59b7e2);
    for (int x=319;x<670;x+=76) p.rect(x,146,5,204,0,0xffffff);
    for (int y=179;y<350;y+=60) p.rect(288,y,394,6,0,0xffffff);
    p.rect(288,232,394,18,0,0xffc450);
    p.rect(452,146,16,204,0,0xffc450);
    p.rect(288,237,177,8,4,0x0e965f);
    p.rect(456,237,8,87,4,0x0e965f);
    p.rect(447,228,26,26,13,0x196fff,0xffffff);
    lv_draw_rect_dsc_t shade;
    lv_draw_rect_dsc_init(&shade);
    shade.bg_color=lv_color_hex(0);
    shade.bg_opa=lv_opa_t(theme::dim()*255/100);
    lv_area_t area{p.dx+288,top+146,p.dx+681,top+349};
    lv_draw_rect(p.layer,&shade,&area);
    static char numbers[3][16];
    const int tops[2]={theme_bright_y,theme_dim_y};
    const char *const labels[]={"屏幕亮度","夜间地图压暗"};
    const int current[2]={int(theme::bright()),int(theme::dim())};
    const int full[2]={100,80};
    const uint32_t fills[2]={0x38c8ff,0x7c8cff};
    for (int i=0;i<2;++i) {
        p.text(theme_bar_x,tops[i]-34,labels[i],muted);
        auto &value=numbers[i];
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
    p.text(277,428,"背光输出",muted);
    const int applied=theme::applied_brightness();
    std::snprintf(numbers[2],sizeof(numbers[2]),"%d%%",applied);
    p.text(377,428,applied<0?"调节失败，正在重试":numbers[2],applied<0?0xff9078:aqua);
    p.hint(277,464,!theme::ready()?"正在读取主题设置":theme_dragging?"松手保存":
           theme::saving()?"正在保存":theme::saved()!=ESP_OK?"设置读写失败，请重试":
           "夜间背光为设定值的 70%，地图另加压暗");
}
void theme_click(int x,int y)
{
    // A short click and a release may both arrive. Consume the press once.
    if (!theme_view || theme_dragging || theme_down<0 || !theme::ready()) return;
    const int down=theme_down;
    theme_down=-1;
    const int mode=theme_mode_at(x,y);
    int which=0;
    const int step=theme_step_at(x,y,which);
    if (mode>=0 && mode==down) theme::save_mode(uint8_t(mode),theme_parent);
    else if (step && down==10+which*2+(step>0)) {
        const int base=which ? int(theme::dim()) : int(theme::bright());
        theme_set_bar(which,base+step*5);
    }
    lv_obj_invalidate(page);
}
void theme_touch(lv_event_t *e)
{
    if (!theme_view || !theme::ready()) return;
    const auto code=lv_event_get_code(e);
    auto *in=lv_indev_active();
    lv_point_t point{};
    if (in) lv_indev_get_point(in,&point);
    const int x=point.x-content_dx,y=point.y-top;
    int which=0,value=0;
    if (code==LV_EVENT_PRESSED && in) {
        const int mode=theme_mode_at(x,y);
        const int bar=theme_bar_at(x,y,which,value);
        const int step=theme_step_at(x,y,which);
        if (mode>=0) theme_down=mode;
        else if (bar) {
            theme_down=20+which;
            drag_start=which?theme::dim():theme::bright();
            theme_dragging=true;
            drag_value(which,x);
        } else if (step) theme_down=10+which*2+(step>0);
        else theme_down=-1;
    } else if (code==LV_EVENT_PRESSING) {
        if (!theme_dragging || !in) return;
        drag_value(theme_down-20,x);
    } else {
        if (theme_dragging) end_drag(code==LV_EVENT_RELEASED);
        else if (code==LV_EVENT_RELEASED && in) theme_click(x,y);
        theme_down=-1;
    }
    lv_obj_invalidate(page);
}
void poll_theme()
{
    if (!theme_view) return;
    theme::poll(theme_parent);
    uint32_t signature=theme::mode();
    signature=signature*131+theme::bright();
    signature=signature*131+theme::dim();
    signature=signature*131+(theme::night() ? 1 : 0);
    signature=signature*131+int(theme::source());
    signature=signature*131+unsigned(theme::applied_brightness()+1);
    signature=signature*131+theme::saving();
    signature=signature*131+theme::ready();
    signature=signature*131+unsigned(theme::saved());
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
