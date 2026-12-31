// One non-interactive object. Its draw event never touches storage or GPS.
void refresh_rest(View &v,bool force)
{
    if (!v.rest_card || (!force && lv_tick_elaps(v.rest_tick)<500)) return;
    v.rest_tick=lv_tick_get();
    const auto s=rest::status();
    const bool big=s.expand || s.uncertain || s.error;
    const unsigned level=s.alarm?4:s.drive+s.margin>=13800?3:s.drive+s.margin>=12600?2:
                         s.drive+s.margin>=10800?1:0;
    const unsigned flags=unsigned(s.mode)|(big?8:0)|(level<<4)|(s.locked?128:0)|
                         (s.uncertain?256:0)|(s.error?512:0);
    const unsigned value=(s.mode==rest::Park || s.mode==rest::Extra)?s.rest:
                         (big?s.drive:s.drive/60);
    if (!force && v.rest_flags==flags && v.rest_value==value && v.rest_distance==s.metres/100) return;
    if (force || ((flags^v.rest_flags)&8)) {
        const int h=big?116:58;
        lv_obj_set_size(v.rest_card,334,h);
        lv_obj_set_pos(v.rest_card,18,520-h);
    }
    v.rest_flags=flags; v.rest_value=value; v.rest_distance=s.metres/100;
    lv_obj_invalidate(v.rest_card);
}
void draw_rest(lv_event_t *event)
{
    auto &v=*static_cast<View *>(lv_event_get_user_data(event));
    auto *layer=lv_event_get_layer(event);
    lv_area_t a;
    lv_obj_get_coords(v.rest_card,&a);
    const unsigned f=v.rest_flags,level=(f>>4)&7,mode=f&7;
    const bool big=f&8,park=mode==rest::Park,extra=mode==rest::Extra,done=mode==rest::Done;
    const auto s=rest::status();
    const unsigned drive=s.drive,left=drive>=14400?0:14400-drive;
    const unsigned remaining=park?(s.rest>=1200?0:1200-s.rest):extra?(s.rest>=1380?0:1380-s.rest):left;
    constexpr uint32_t accents[]={0x39e2ed,0xffcf63,0xff9744,0xff646e,0xff515e,0x60bcff,0x51e6a4};
    const unsigned style=done || extra?6:park && level==0?5:level;
    const uint32_t ink=accents[style];
    constexpr uint32_t shades[]={0x103445,0x423320,0x442a20,0x451e2c,0x501f2b,0x123755,0x103e39};
    auto rect=[&](int x,int y,int w,int h,int radius_px,uint32_t c,uint32_t end=0,uint32_t border=0) {
        lv_area_t box{a.x1+x,a.y1+y,a.x1+x+w-1,a.y1+y+h-1};
        lv_draw_rect_dsc_t d;
        lv_draw_rect_dsc_init(&d);
        d.radius=radius_px; d.bg_color=lv_color_hex(c); d.bg_opa=LV_OPA_COVER;
        if (end) {
            d.bg_grad.dir=LV_GRAD_DIR_VER; d.bg_grad.stops_count=2;
            d.bg_grad.stops[0].opa=d.bg_grad.stops[1].opa=LV_OPA_COVER;
            d.bg_grad.stops[0].color=lv_color_hex(c); d.bg_grad.stops[0].frac=0;
            d.bg_grad.stops[1].color=lv_color_hex(end); d.bg_grad.stops[1].frac=255;
        }
        if (border) { d.border_color=lv_color_hex(border); d.border_width=1; d.border_opa=LV_OPA_COVER; }
        lv_draw_rect(layer,&d,&box);
    };
    auto label=[&](int x,int y,int w,const char *str,uint32_t color,const lv_font_t *font) {
        lv_draw_label_dsc_t d;
        lv_draw_label_dsc_init(&d); d.text=str; d.text_local=1; d.font=font;
        d.color=lv_color_hex(color);
        lv_area_t box{a.x1+x,a.y1+y,a.x1+x+w-1,a.y1+y+font->line_height-1};
        lv_draw_label(layer,&d,&box);
    };
    const auto *body=fonts::face(fonts::Role::Detail,&settings_body);
    const auto *num=&settings_number;
    const int h=big?116:58;
    rect(0,0,334,h,14,big?shades[style]:0x0b263a,0x071426,ink);
    const int cy=big?32:7;
    rect(10,cy,32,32,16,shades[style],0x0d192b,ink);
    if (done || extra || park || level) {
        label(16,cy+6,22,done || extra?LV_SYMBOL_OK:park?"P":LV_SYMBOL_WARNING,ink,&lv_font_montserrat_20);
    } else {
        rect(25,cy+6,2,12,1,ink); rect(25,cy+16,9,2,1,ink);
        rect(23,cy+14,5,5,3,0xffffff);
    }
    char text[64];
    const char *title=done?"休息完成":extra?"已满20分钟":park?"休息剩余":level==4?"已满4小时":level==3?"立即安排休息":level?"驾驶剩余":
                      mode==rest::Idle?"待发":"剩余";
    label(big?54:48,big?7:12,big?140:43,title,0xf4f8ff,body);
    unsigned t=drive>=14400 && !park?drive-14400:remaining;
    if (done) label(54,39,264,"04:00  待起步",ink,body);
    else {
        if (park || extra) snprintf(text,sizeof text,"%02u:%02u",t/60,t%60);
        else if (big) snprintf(text,sizeof text,"%02u:%02u:%02u",t/3600,t/60%60,t%60);
        else snprintf(text,sizeof text,"%02u:%02u",(t+59)/3600,(t+59)/60%60);
        label(big?52:94,big?29:1,big?250:112,text,ink,num);
    }
    if (park) snprintf(text,sizeof text,"驾驶余 %02u:%02u",left/3600,left/60%60);
    else snprintf(text,sizeof text,"%u.%u km",unsigned(v.rest_distance/10),unsigned(v.rest_distance%10));
    label(210,big?7:12,119,text,0xc2d9ed,body);
    if (big) {
        const char *hint=(f&512)?"计时保存失败，请核对北斗":(f&256)?"记录待核对，请查看北斗":
            !(f&128)?"定位中断，请核对北斗":done?"请以北斗计时为准":extra?"建议继续休息3分钟":
            park?(level==4?"已超时，请继续休息":"连续停车满20分钟有效"):
            level==4?"已满4小时，请安全停车":level>=2?"请尽快安排安全停车休息":
            level?"请提前寻找安全停车点":"请提前安排途中休息";
        label(54,72,274,hint,0xd6e4f2,body);
    }
    const int width=big?260:310,x=big?54:12,y=h-15;
    const unsigned progress=done || extra?14400:park?s.rest*12:drive;
    const int fill=progress>=14400?width:int(progress*width/14400);
    rect(x,y,width,7,4,0x263c53);
    if (fill>1) rect(x,y,fill,7,4,0xd6f6ff,ink);
    if (!park && !extra && !done) {
        // One notch per driving hour, with a distinct three-hour warning mark.
        for (int i=1;i<=3;i++) rect(x+width*i/4,y,2,7,1,i==3?0xffcb62:0x102337);
        if (fill>=5 && fill<width-4) {
            rect(x+fill-5,y-2,11,11,6,ink,0,0x102337);
            rect(x+fill-2,y+1,5,5,3,0xf6fcff);
        }
    }
}
