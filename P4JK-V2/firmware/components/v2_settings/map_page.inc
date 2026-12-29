bool map_tab=false;
#ifndef P4_SIM
struct MapEditor {
    maps::Key key{};
    unsigned length{};
    bool waiting{},upper{};
    const char *message{};
    char count[20]{};
};
MapEditor editor;
void leave_map()
{
    if (!map_tab) return;
    trace::Scope t({"map","config",editor.length?"map_discard":"map_leave"});
    editor={};
    map_tab=false;
    lv_obj_invalidate(page);
}
void enter_map()
{
    if (map_tab) return;
    trace::Scope t({"map","config","map_settings"});
    if (sensor_view) sensor_leave();
    map_tab=true;
    editor={};
    maps::Key saved{};
    editor.waiting=maps::saving();
    if (!editor.waiting) {
        auto err=maps::load(saved,t.id());
        for (volatile char &ch:saved) ch=0;
        editor.message=!err?"已配置，重新输入可替换":err==ESP_ERR_NOT_FOUND?"请输入天地图服务端 Key":"配置读取失败，请重新保存";
    }
    lv_obj_invalidate(page);
}
void paint_map(Painter &p)
{
    p.section(266,27,"地图设置");
    p.rect(250,78,758,427,18,0x112442,0x35516e);
    p.text(277,100,"天地图  /  矢量底图和中文注记",aqua);
    p.text(277,143,"API Key",muted);
    p.rect(366,130,508,49,9,0x091730);
    p.text(382,145,editor.key);
    snprintf(editor.count,sizeof editor.count,"%u / 32",editor.length);
    p.text(894,145,editor.count,muted);
    p.text(275,205,editor.waiting?"正在保存":editor.message,aqua);
    const char *keys=editor.upper?"0123456789ABCDEF":"0123456789abcdef";
    for (int i=0;i<16;i++) {
        int x=746+i%4*66,y=201+i/4*59;
        p.rect(x,y,60,50,10,0x213e60,0x386185);
        static char letters[32][2]{};
        auto &s=letters[i+(editor.upper?16:0)];
        s[0]=keys[i];
        p.text(x+24,y+15,s);
    }
    p.text(275,246,"输入 32 位十六进制密钥",muted);
    p.text(275,278,"保存后重新打开地图",muted);
    const char *actions[]={"大小写","退格","清空","保存"};
    for (int i=0;i<4;i++) {
        int x=746+i*66;
        p.rect(x,440,60,50,10,i==3?0x037995:0x20405d,0x4177a0);
        p.text(x+7,454,actions[i]);
    }
}
void map_click(int x,int y)
{
    if (editor.waiting || x<746 || x>=1010 || (x-746)%66>=60) return;
    int col=(x-746)/66;
    if (y>=201 && y<437 && (y-201)%59<50) {
        if (editor.length==32) editor.message="已满 32 位，请先退格";
        else {
            editor.key[editor.length++]=(editor.upper?"0123456789ABCDEF":"0123456789abcdef")[(y-201)/59*4+col];
            editor.message="编辑中";
        }
    } else if (y>=440 && y<490) {
        if (col==0) editor.upper=!editor.upper;
        else if (col==1) { if (editor.length) editor.key[--editor.length]=0; }
        else if (col==2) { editor.length=0; editor.key[0]=0; editor.message="输入已清空"; }
        else {
            trace::Scope t({"map","config","map_submit"});
            t.result=maps::save(editor.key,t.id());
            editor.waiting=!t.result;
            if (t.result) editor.message=editor.length!=32?"需要 32 位密钥":"保存失败，请重试";
        }
    }
    lv_obj_invalidate(page);
}
void poll_map()
{
    if (editor.waiting && !maps::saving()) {
        editor.waiting=false;
        if (!maps::saved()) { editor={}; editor.message="已保存"; }
        else editor.message="保存失败，请重试";
        lv_obj_invalidate(page);
    }
}
#else
void leave_map() {}
void enter_map() {}
void paint_map(Painter &) {}
void map_click(int,int) {}
void poll_map() {}
#endif
