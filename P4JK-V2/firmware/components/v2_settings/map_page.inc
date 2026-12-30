bool map_tab=false;
int travel=1;
#ifndef P4_SIM
struct MapEditor {
    maps::Key key{};
    maps::ConfigRead config{};
    uint32_t parent{};
    bool reading{};
    unsigned length{};
    bool waiting{},upper{},course{},direction{};
    // Day/night switch: 0 = auto, 1 = day, 2 = night. The pending value is
    // restored when the write fails.
    uint8_t night{},night_goal{},night_before{};
    bool night_pending{};
    const char *message{};
    char count[20]{},lines[2][17]{};
};
MapEditor editor;

// One LVGL press owns a key until release. Leaving it cancels the entire press.
struct MapPad {
    static constexpr int left=718, width=64, pitch=74, height=60;
    static constexpr int row_y(int i) { return i<16?112+i/4*76:435; }
    static constexpr int hit(int x,int y)
    {
        if (x>=626 && x<854 && y>=17 && y<64) return 20;
        if (x>=862 && x<1008 && y>=17 && y<64) return 21;
        int dx=x-left;
        if (dx<0 || dx>=4*pitch || dx%pitch>=width) return -1;
        for (int i=0;i<=16;i+=4)
            if (y>=row_y(i) && y<row_y(i)+height) return i+dx/pitch;
        return -1;
    }
    int down=-1;
    bool captured=false,guard=false;
    uint32_t released=0;
    constexpr void press(int key,uint32_t now)
    {
        captured=key>=0 || (guard && now-released<140);
        down=guard && now-released<140 ? -1 : key;
    }
    constexpr void move(int key) { if (key!=down) down=-1; }
    constexpr int finish(int key,uint32_t now)
    {
        move(key);
        const int result=down;
        down=-1;
        if (captured) { released=now; guard=true; }
        return result;
    }
};
MapPad pad;
static_assert(MapPad::hit(750,218)==4 && MapPad::hit(784,218)==-1);
static_assert(MapPad::hit(792,218)==5 && MapPad::hit(940,435)==19);
static_assert(MapPad::hit(640,40)==20 && MapPad::hit(870,40)==21);
static_assert(MapPad::hit(858,40)==-1 && MapPad::hit(1008,40)==-1);
static_assert([]{
    MapPad p;
    p.press(4,0);
    p.move(5);
    if (p.finish(4,100)!=-1) return false;
    p.press(5,125);
    if (p.finish(5,150)!=-1) return false;
    p.press(4,300);
    return p.finish(4,400)==4 && p.finish(4,401)==-1;
}());
void leave_map()
{
    if (!map_tab) return;
    trace::Scope t({"map","config",editor.length?"map_discard":"map_leave"});
    editor={};
    map_tab=false;
    lv_obj_invalidate(page);
}
void poll_map();
void enter_map()
{
    if (map_tab) return;
    trace::Scope t({"map","config","map_settings"});
    if (sensor_view) sensor_leave();
    pad={};
    map_tab=true;
    editor={};
    editor.parent=t.id();
    editor.reading=true;
    editor.message="...";
    poll_map();
    lv_obj_invalidate(page);
}
void paint_map(Painter &p)
{
    if (travel!=1) {
        p.section(266,27,travel?"出行设置  /  轨迹":"出行设置  /  天气");
        if (!travel) {p.text(276,124,"天气服务待接入",muted);return;}
        auto s=track::status();
        static char lines[6][128],options[8][48];
        p.rect(250,78,758,172,18,0x112442,0x35516e);
        snprintf(lines[0],128,"服务器  %s",!s.configured?"检查 TF 配置":!s.upload?"已停用":s.online?"已连接":"等待联网或重试");
        snprintf(lines[1],128,"跟踪  %s",s.live?"实时  2 s":"普通  5 s");
        snprintf(lines[2],128,"待写 %u 点   缺口 %u 点",s.pending,s.lost);
        snprintf(lines[3],128,"%s  核对 %u  补传 %u / %u",s.busy?"同步中":"同步",s.checked,s.repaired,s.missing);
        snprintf(lines[4],128,"%s",files::view().active()?"文件服务占用 TF，等候写卡":s.error?"轨迹异常，请检查 TF 卡":"/config/track.json");
        unsigned local=s.last+28800;
        if (s.last) snprintf(lines[5],128,"上次确认  %02u:%02u:%02u",local/3600%24,local/60%60,local%60);
        else strcpy(lines[5],"尚无上报确认");
        for (int i=0;i<6;i++) p.text(270+i%2*355,96+i/2*47,lines[i],i==4 && s.error?0xff9977:i<2?aqua:white);
        snprintf(options[0],48,"记录  %s",s.record?"开":"关");
        snprintf(options[1],48,"上报  %s",s.upload?"开":"关");
        snprintf(options[2],48,"显示  %s",s.show?"开":"关");
        snprintf(options[3],48,"最近 %u 天",s.days);
        snprintf(options[4],48,"颜色  %s",s.color==0?"绿色":s.color==1?"黄色":"紫色");
        snprintf(options[5],48,"线宽  %u px",s.width);
        strcpy(options[6],"重读配置");strcpy(options[7],"立即同步");
        for (int i=0;i<8;i++) {
            int x=252+189*(i%4),y=277+100*(i/4);
            p.rect(x,y,178,78,14,pad.down==30+i?0x047880:0x1b3555,0x365b82);
            p.text(x+18,y+25,options[i],i>=6?aqua:white);
        }
        return;
    }
    p.section(266,27,"出行设置  /  地图");
    p.rect(626,17,228,47,12,pad.down==20?0x02839b:0x203553,0x4177a0);
    p.text(642,29,editor.reading?"...":editor.course?"方向  行驶方向向上":"方向  北向上",aqua);
    // Day/night switch, right of the direction switch so it stays reachable
    // with the left side of the touch panel broken.
    p.rect(862,17,146,47,12,pad.down==21?0x02839b:0x203553,0x4177a0);
    p.text(876,29,editor.reading?"...":editor.night==1?"昼夜  白天":editor.night==2?"昼夜  黑天":"昼夜  自动",aqua);
    p.rect(250,78,758,427,18,0x112442,0x35516e);
    p.text(277,101,"天地图  /  矢量底图和中文注记",aqua);
    p.text(277,162,"API Key",muted);
    snprintf(editor.count,sizeof editor.count,"%u / 32",editor.length);
    p.text(593,162,editor.count,muted);
    p.rect(274,191,414,88,12,0x091730,0x35516e);
    auto &lines=editor.lines;
    for (unsigned row=0;row<2;++row) {
        for (unsigned j=0;j<16;++j) lines[row][j]=editor.key[16*row+j];
        p.text(292,206+row*32,lines[row]);
    }
    p.text(277,304,editor.waiting?"正在保存":editor.message,aqua);
    p.text(277,369,"输入 32 位十六进制密钥",muted);
    p.text(277,405,"保存后重新打开地图",muted);
    const char *keys=editor.upper?"0123456789ABCDEF":"0123456789abcdef";
    const char *actions[]={"大小写","退格","清空","保存"};
    for (int i=0;i<20;++i) {
        const int x=MapPad::left+i%4*MapPad::pitch,y=MapPad::row_y(i);
        const bool active=pad.down==i;
        const uint32_t base=i==19?0x037995:i==18?0x653642:0x213e60;
        p.rect(x,y,MapPad::width,MapPad::height,12,active?0x02839b:base,active?aqua:0x4177a0);
        if (i<16) {
            static char letters[32][2]{};
            auto &s=letters[i+(editor.upper?16:0)];
            s[0]=keys[i];
            p.text(x+26,y+20,s);
        } else p.text(x+(i==16?8:16),y+20,actions[i-16]);
    }
}
void map_commit(int key)
{
    if (key==20) {
        trace::Scope t({"map","config","map_direction"});
        t.result=maps::save_course(!editor.course,t.id());
        editor.waiting=editor.direction=!t.result;
        if (t.result) editor.message="保存失败，请重试";
    } else if (key==21) {
        trace::Scope t({"map","config","map_night"});
        editor.night_before=editor.night;
        editor.night_goal=uint8_t((editor.night+1)%3);
        t.result=maps::save_night(editor.night_goal,t.id());
        editor.waiting=editor.night_pending=!t.result;
        editor.night=editor.night_goal;
        if (t.result) {
            editor.night=editor.night_before;
            editor.message="保存失败，请重试";
        }
    } else if (key<16) {
        if (editor.length==32) editor.message="已满 32 位，请先退格";
        else {
            editor.key[editor.length++]=(editor.upper?"0123456789ABCDEF":"0123456789abcdef")[key];
            editor.message="编辑中";
        }
    } else {
        if (key==16) editor.upper=!editor.upper;
        else if (key==17) { if (editor.length) editor.key[--editor.length]=0; }
        else if (key==18) { editor.length=0; for (auto &ch:editor.key) ch=0; editor.message="输入已清空"; }
        else {
            trace::Scope t({"map","config","map_submit"});
            t.result=maps::save(editor.key,t.id());
            editor.waiting=!t.result;
            if (t.result) editor.message=editor.length!=32?"需要 32 位密钥":"保存失败，请重试";
        }
    }
    lv_obj_invalidate(page);
}
void map_touch(lv_event_t *event)
{
    const auto code=lv_event_get_code(event);
    auto *input=lv_indev_active();
    lv_point_t point{};
    if (input) lv_indev_get_point(input,&point);
    int key=-1;
    if (input && !editor.reading && !editor.waiting && code!=LV_EVENT_PRESS_LOST) {
        if (travel==1) key=MapPad::hit(point.x-content_dx,point.y-top);
        if (travel==2) {
            int x=point.x-content_dx-252,y=point.y-top-277;
            if (x>=0 && x<756 && y>=0 && y<200 && x%189<178 && y%100<78)
                key=30+x/189+4*(y/100);
        }
    }
    const int old=pad.down;
    if (code==LV_EVENT_PRESSED) pad.press(key,lv_tick_get());
    else if (code==LV_EVENT_PRESSING) pad.move(key);
    else {
        const int accepted=pad.finish(key,lv_tick_get());
        if (accepted>=30) {
            track::command(static_cast<track::Action>(accepted-30));
            lv_obj_invalidate(page);
            return;
        }
        if (accepted>=0) { map_commit(accepted); return; }
    }
    if (old!=pad.down) {
        const int i=old>=0?old:pad.down;
        if (i>=20) { lv_obj_invalidate(page); return; }
        const int x=MapPad::left+i%4*MapPad::pitch+content_dx,y=MapPad::row_y(i)+top;
        lv_area_t area{x,y,x+MapPad::width-1,y+MapPad::height-1};
        lv_obj_invalidate_area(page,&area);
    }
}
bool map_captured() { return pad.captured; }
void poll_map()
{
    static uint32_t last;
    if (travel==2 && lv_tick_elaps(last)>=1000) {last=lv_tick_get();lv_obj_invalidate(page);}
    if (editor.reading) {
        if (!editor.config.poll(editor.parent,true)) return;
        editor.reading=false;
        editor.course=editor.config.course;
        editor.night=editor.config.night;
        auto err=editor.config.direction_error?editor.config.direction_error:editor.config.key_status;
        editor.message=!err?"已配置，重新输入可替换":err==ESP_ERR_NOT_FOUND?"请输入天地图服务端 Key":"配置读取失败，请重新保存";
        lv_obj_invalidate(page);
    } else if (editor.waiting && !maps::saving()) {
        editor.waiting=false;
        const bool dir=editor.direction,night=editor.night_pending;
        editor.direction=editor.night_pending=false;
        const bool course=dir?!editor.course:editor.course;
        const uint8_t shown=editor.night;
        if (!maps::saved()) {
            // Only a key write clears the editor; the two switches keep their state.
            if (!dir && !night) {
                editor={};
                editor.night=shown;
            }
            editor.course=course;
            editor.message=night?"昼夜已保存，重新打开地图生效":dir?"方向已保存，重新打开地图生效":"已保存";
        } else {
            if (night) editor.night=editor.night_before;
            editor.message="保存失败，请重试";
        }
        lv_obj_invalidate(page);
    }
}
#else
void leave_map() {}
void enter_map() {}
void paint_map(Painter &) {}
void map_touch(lv_event_t *) {}
bool map_captured() { return false; }
void poll_map() {}
#endif
