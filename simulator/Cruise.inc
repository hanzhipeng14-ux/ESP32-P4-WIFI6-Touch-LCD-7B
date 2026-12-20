// Desktop-only preview; no networking or firmware writes.
namespace cruise {
enum Screen {Map,Settings,Service,Location,Report,Reminder,Monitor,Hardware};
constexpr int dark=0x091722,card=0x152c40,blue=0x176bde,amber=0xffc16a;
Screen screen=Map;
lv_obj_t *progress,*remaining;
lv_obj_t *root,*status,*drive,*clockLabel,*detail,*tree,*field,*message,*token,*device;
int style=0,zoom=100,dx=0,dy=0,source=0,interval=15,stopped=300;
bool names=true,cache=true,alerts=true,report=false,phone=true;
int elapsed=0,rest=0;
enum State {Moving,Traffic,Parked,Lost};
State state=Moving;
const char *styles[]={"矢量","影像","地形"};
const char *sources[]={"自动选择","板载 GPS","手机 GPS"};
const char *states[]={"行驶","等灯","停车休息","定位中断"};
char key[129]{},url[240]{},auth[160]{},ident[65]{};
struct Config {
    unsigned version=1;
    int style,source,interval,stopped;
    bool names,cache,alerts,report;
    char key[129],url[240],auth[160],ident[65];
};
std::wstring path(){
    wchar_t dir[MAX_PATH]{};
    DWORD n=GetEnvironmentVariableW(L"LOCALAPPDATA",dir,MAX_PATH);
    if(!n||n>=MAX_PATH)return {};
    return std::wstring(dir)+L"\\P4JK-preview.dat";
}
bool save(){
    Config c{};
    c.style=style;c.source=source;c.interval=interval;c.stopped=stopped;
    c.names=names;c.cache=cache;c.alerts=alerts;c.report=report;
    strcpy(c.key,key);strcpy(c.url,url);strcpy(c.auth,auth);strcpy(c.ident,ident);
    DATA_BLOB in{sizeof(c),(BYTE*)&c},out{};
    if(!CryptProtectData(&in,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&out))return false;
    auto file=path(),tmp=file+L".tmp";
    auto f=file.empty()?nullptr:_wfopen(tmp.c_str(),L"wb");
    bool ok=f&&fwrite(out.pbData,1,out.cbData,f)==out.cbData;
    if(f&&fclose(f))ok=false;
    LocalFree(out.pbData);
    return ok&&MoveFileExW(tmp.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING);
}
void load(){
    auto f=_wfopen(path().c_str(),L"rb");if(!f)return;
    BYTE bytes[4096];DWORD n=(DWORD)fread(bytes,1,sizeof bytes,f);fclose(f);
    DATA_BLOB in{n,bytes},out{};
    if(!CryptUnprotectData(&in,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&out))return;
    Config c{};
    if(out.cbData==sizeof c)memcpy(&c,out.pbData,sizeof c);else c.version=0;
    SecureZeroMemory(out.pbData,out.cbData);LocalFree(out.pbData);
    if(c.version!=1||unsigned(c.style)>2||unsigned(c.source)>2)return;
    style=c.style;source=c.source;interval=c.interval;stopped=c.stopped;
    names=c.names;cache=c.cache;alerts=c.alerts;report=c.report;
    memcpy(key,c.key,sizeof key);memcpy(url,c.url,sizeof url);memcpy(auth,c.auth,sizeof auth);memcpy(ident,c.ident,sizeof ident);
}
bool gps(){return state!=Lost&&((source!=2&&sensors[1].online)||(source!=1&&phone));}
bool mobile(){return gps()&&(source==2||!sensors[1].online);}
void advance(int seconds){
    if(!gps())return;
    if(state==Parked){
        rest=std::min(1200,rest+seconds);
        if(rest>=1200)elapsed=0;
    }else{
        rest=0;
        if(state==Moving&&sensors[1].value>0)elapsed+=seconds;
    }
}
const char* warning(){
    if(!gps())return "定位中断 · 计时暂停";
    if(state==Parked)return rest>=1200?"休息完成 · 已重置":"停车休息中";
    if(!alerts)return "提醒关闭";
    if(elapsed>=14400)return "请安全停车休息";
    if(elapsed>=13800)return "尽快安排休息";
    if(elapsed>=10800)return "建议休息 · 每10分钟";
    if(elapsed>=7200)return "已驾驶两小时";
    if(elapsed>=3600)return "已驾驶一小时";
    return state==Traffic?"等灯 · 保留进度":"连续驾驶";
}
int cpu=-1,ram=-1;
void metrics(){
    FILETIME i,k,u;
    static ULONGLONG idle=0,total=0;
    auto val=[](FILETIME t){return (ULONGLONG(t.dwHighDateTime)<<32)+t.dwLowDateTime;};
    if(GetSystemTimes(&i,&k,&u)){
        auto sum=val(k)+val(u);
        if(total&&sum>total)cpu=std::clamp(100-int((val(i)-idle)*100/(sum-total)),0,100);
        idle=val(i);total=sum;
    }
    MEMORYSTATUSEX m{sizeof m};if(GlobalMemoryStatusEx(&m))ram=m.dwMemoryLoad;
}
void update(){
    if(screen==Map){
        SYSTEMTIME now;GetLocalTime(&now);
        char a[16]="--",b[16]="--";
        if(cpu>=0)snprintf(a,sizeof a,"%d%%",cpu);
        if(ram>=0)snprintf(b,sizeof b,"%d%%",ram);
        lv_label_set_text_fmt(status,"%02d:%02d     PC   CPU %s    RAM %s    PSRAM --    Flash --    TF --     %s    Wi-Fi --",now.wHour,now.wMinute,a,b,!gps()?"定位中断":mobile()?"手机模拟":"GPS 模拟");
    }
    if(screen==Map||screen==Reminder){
        lv_label_set_text_fmt(clockLabel,"%02d:%02d:%02d",elapsed/3600,elapsed/60%60,elapsed%60);
        lv_label_set_text(drive,warning());
        lv_obj_set_style_text_color(drive,color(!gps()||elapsed>=13800?0xff826a:elapsed>=3600?amber:mint),0);
        if(screen==Map){
            bool parked=gps()&&state==Parked;
            int limit=parked?1200:14400;
            int value=std::min(limit,parked?rest:elapsed);
            int left=limit-value;
            if(parked)lv_label_set_text_fmt(clockLabel,"%02d:%02d",rest/60,rest%60);
            if(!gps())lv_label_set_text(remaining,"保留进度");
            else if(parked)lv_label_set_text_fmt(remaining,"还需 %02d:%02d",left/60,left%60);
            else lv_label_set_text_fmt(remaining,"距 4 小时 %02d:%02d",left/3600,left/60%60);
            lv_bar_set_range(progress,0,limit);
            lv_bar_set_value(progress,value,LV_ANIM_OFF);
            lv_obj_set_style_bg_color(progress,color(!gps()?muted:parked?mint:elapsed>=13800?0xff826a:elapsed>=10800?amber:mint),LV_PART_INDICATOR);
        }
        if(screen==Reminder)lv_label_set_text_fmt(detail,"%s    有效休息 %02d:%02d / 20:00",states[state],rest/60,rest%60);
    }
    if(screen==Monitor)lv_label_set_text_fmt(detail,"CPU   %d%%        RAM   %d%%",cpu,ram);
}
void show(Screen s);
void go(Screen s){lv_async_call([](void*p){show(Screen(intptr_t(p)));},(void*)intptr_t(s));}
using Action=void(*)();
lv_obj_t* btn(int x,int y,int w,const char*t,Action action,int bg=card){
    auto l=button(root,x,y,w,t,[](lv_event_t*e){reinterpret_cast<Action>(lv_event_get_user_data(e))();},reinterpret_cast<void*>(action));
    auto o=lv_obj_get_parent(l);
    lv_obj_set_style_bg_color(o,color(bg),0);
    lv_obj_set_style_bg_color(o,color(0x277ace),LV_STATE_PRESSED);
    lv_obj_set_style_radius(o,12,0);return o;
}
void header(const char*t){
    label(root,30,24,t);
    btn(852,14,144,"返回",[]{go(screen==Settings?Map:Settings);});
}
void row(int y,const char*t,const char*v,Action action){
    auto b=btn(24,y,976,"",action);
    lv_obj_set_height(b,57);
    auto glyph=panel(b,18,14,5,29,0x49c3ff);
    lv_obj_remove_flag(glyph,LV_OBJ_FLAG_CLICKABLE);
    label(b,42,15,t);label(b,490,15,v,muted);label(b,928,15,">",mint);
}
void settings(){
    header("设置");
    label(root,30,83,"行车与导航",muted);
    row(120,"地图服务","天地图  /  密钥、样式与缓存",[]{go(Service);});
    row(183,"定位来源",sources[source],[]{go(Location);});
    row(246,"位置上报",report?"本地演练已开启":"关闭",[]{go(Report);});
    row(309,"驾驶提醒",alerts?"开启":"关闭",[]{go(Reminder);});
    label(root,30,388,"设备与系统",muted);
    row(430,"传感器检测","七项模拟数据",[]{go(Hardware);});
    row(493,"系统资源监控","本机实时负载",[]{go(Monitor);});
}
lv_obj_t *edit(int y,const char *name,const char *value,int len,bool secure){
    label(root,32,y+10,name,muted);
    auto a=lv_textarea_create(root);
    lv_textarea_set_one_line(a,true);lv_obj_set_pos(a,200,y);lv_obj_set_size(a,658,50);
    lv_obj_set_style_text_font(a,&lv_font_montserrat_20,0);
    lv_obj_set_style_pad_all(a,11,0);lv_obj_set_style_bg_color(a,color(card),0);
    lv_obj_set_style_text_color(a,color(ink),0);
    lv_textarea_set_max_length(a,len);
    lv_textarea_set_accepted_chars(a,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._~:/?#[]@!$&'()*+,;=%");
    lv_textarea_set_password_mode(a,secure);
    lv_textarea_set_text(a,value);
    auto paste=button(root,874,y,115,"粘贴",[](lv_event_t *e){
        auto dest=(lv_obj_t*)lv_event_get_user_data(e);
        if(!OpenClipboard(nullptr))return;
        auto h=GetClipboardData(CF_TEXT);
        if(h){
            auto text=(const char*)GlobalLock(h);
            if(text){
                auto valid=lv_textarea_get_accepted_chars(dest);
                if(strlen(text)<=lv_textarea_get_max_length(dest)&&strspn(text,valid)==strlen(text))
                    lv_textarea_set_text(dest,text);
                else lv_label_set_text(message,"内容过长或包含不支持的字符");
                GlobalUnlock(h);
            }
        }
        CloseClipboard();
    },a);
    (void)paste;return a;
}
void saved(){lv_label_set_text(message,save()?"已加密保存在本机":"保存失败，请检查本机目录权限");}
void service(){
    header("地图服务   /   天地图");
    field=edit(96,"API 密钥",key,128,true);
    btn(200,162,145,"显示 / 隐藏",[]{lv_textarea_set_password_mode(field,!lv_textarea_get_password_mode(field));});
    btn(360,162,155,"保存密钥",[]{strcpy(key,lv_textarea_get_text(field));saved();},blue);
    message=label(root,531,173,*key?"已保存 · 未联网验证":"未配置密钥",mint);
    label(root,32,250,"地图样式",muted);
    auto group=panel(root,200,240,659,46,dark);
    for(int i=0;i<3;i++){
        auto l=button(group,i*222,0,210,styles[i],[](lv_event_t*e){
            style=int(intptr_t(lv_event_get_user_data(e)));
            auto p=lv_obj_get_parent(lv_event_get_target_obj(e));
            for(int j=0;j<3;j++)lv_obj_set_style_bg_color(lv_obj_get_child(p,j),color(j==style?blue:card),0);
            saved();
        },(void*)intptr_t(i));
        lv_obj_set_style_bg_color(lv_obj_get_parent(l),color(i==style?blue:card),0);
    }
    auto toggle=[](int y,const char*t,bool*value){
        label(root,32,y+10,t,muted);
        button(root,200,y,146,*value?"开启":"关闭",[](lv_event_t*e){
            auto b=(bool*)lv_event_get_user_data(e);*b=!*b;
            lv_label_set_text(lv_obj_get_child(lv_event_get_target_obj(e),0),*b?"开启":"关闭");saved();
        },value);
    };
    toggle(310,"中文标注",&names);toggle(375,"离线缓存",&cache);
    label(root,32,468,"本地示意底图仅预览配色。真实瓦片下载、密钥验证和缓存尚未接入。",amber);
    btn(32,525,215,"查看巡航地图",[]{go(Map);},blue);
}
void reporting(){
    header("位置上报   /   仅本地演练");
    field=edit(85,"HTTPS 地址",url,239,false);
    device=edit(150,"设备编号",ident,64,false);
    token=edit(215,"访问令牌",auth,159,true);
    label(root,32,295,"行驶 / 停车",muted);
    button(root,200,285,225,interval==15?"行驶 15 秒":interval==30?"行驶 30 秒":"行驶 60 秒",[](lv_event_t*e){
        interval=interval==15?30:interval==30?60:15;
        lv_label_set_text_fmt(lv_obj_get_child(lv_event_get_target_obj(e),0),"行驶 %d 秒",interval);
    });
    button(root,445,285,225,stopped==300?"停车 5 分钟":"停车 10 分钟",[](lv_event_t*e){
        stopped=stopped==300?600:300;
        lv_label_set_text_fmt(lv_obj_get_child(lv_event_get_target_obj(e),0),"停车 %d 分钟",stopped/60);
    });
    message=label(root,32,450,"未发送任何坐标。开启演练只检查本地参数，不连接服务器。",amber);
    btn(32,368,240,"保存并演练",[]{
        const char *u=lv_textarea_get_text(field);
        if(strncmp(u,"https://",8)||!u[8]||u[8]=='/'||!*lv_textarea_get_text(device)||!*lv_textarea_get_text(token)){
            lv_label_set_text(message,"请填写 HTTPS 地址、设备编号和令牌");return;
        }
        strcpy(url,u);strcpy(ident,lv_textarea_get_text(device));strcpy(auth,lv_textarea_get_text(token));
        report=true;
        if(save())lv_label_set_text_fmt(message,"已保存 · %s · %s · 周期 %d 秒 · 实际发送 0 条",gps()?"模拟定位":"无定位",ident,state==Parked?stopped:interval);
        else lv_label_set_text(message,"保存失败");
    },blue);
    btn(292,368,168,"关闭演练",[]{report=false;saved();});
    btn(480,368,182,"清除配置",[]{report=false;*url=*ident=*auth=0;save();go(Report);});
}
void reminder(){
    header("驾驶提醒   /   时间演练");
    panel(root,26,82,972,130,card);
    clockLabel=label(root,48,106,"",ink,&lv_font_montserrat_32);
    drive=label(root,48,158,"");
    detail=label(root,403,111,"",mint);
    btn(820,143,150,alerts?"提醒已开":"提醒已关",[]{alerts=!alerts;save();go(Reminder);});
    for(int i=0;i<4;i++){
        auto l=button(root,26+245*i,235,231,states[i],[](lv_event_t*e){
            state=State(intptr_t(lv_event_get_user_data(e)));if(state!=Parked)rest=0;go(Reminder);
        },(void*)intptr_t(i));
        lv_obj_set_style_bg_color(lv_obj_get_parent(l),color(state==i?blue:card),0);
    }
    btn(26,302,182,"+ 1 小时",[]{advance(3600);update();});
    btn(224,302,182,"+ 10 分钟",[]{advance(600);update();});
    btn(422,302,182,"+ 1 分钟",[]{advance(60);update();});
    btn(620,302,182,"+ 1 秒",[]{advance(1);update();});
    btn(818,302,178,"重置",[]{elapsed=rest=0;state=Moving;go(Reminder);});
    label(root,32,388,"1、2 小时提醒，3 小时起每 10 分钟提醒，3 小时 50 分加强，4 小时提示停车。",muted);
    label(root,32,438,"等灯不算休息，连续停车满 20 分钟重置。定位中断暂停计时。",muted);
    btn(32,510,225,"回到巡航",[]{go(Map);},blue);
}
static uint32_t pixels[556][1024];
static lv_image_dsc_t tile{};
void paint(){
    using namespace Gdiplus;
    Bitmap image(1024,556,4096,PixelFormat32bppRGB,(BYTE*)pixels);
    Graphics g(&image);g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    auto col=[](int rgb){return Color(255,rgb>>16,(rgb>>8)&255,rgb&255);};
    int land[]={0x172938,0x1a332e,0x223a40};
    g.Clear(col(land[style]));
    g.TranslateTransform(501.f+dx,292.f+dy);g.ScaleTransform(zoom/100.f,zoom/100.f);
    SolidBrush block(col(style==1?0x304938:0x21394b)),park(col(0x10483e));
    for(int x=-14;x<14;x++)for(int y=-12;y<12;y++){
        int xx=x*106+12, yy=y*74+8;
        g.FillRectangle((x+y)%9?&block:&park,xx,yy,90,58);
        if(style==1)for(int j=0;j<4;j++)g.FillRectangle(&park,xx+6+20*j,yy+6,11,44);
    }
    if(style==2){
        Pen contour(col(0x39605a),2);
        for(int i=0;i<20;i++)g.DrawEllipse(&contour,140-14*i,-220-9*i,130+28*i,70+18*i);
    }
    auto road=[&](int x1,int y1,int x2,int y2,float width,int rgb){
        Pen p(col(rgb),width);g.DrawLine(&p,x1,y1,x2,y2);
    };
    for(int i=-7;i<=7;i++){
        road(-1500,i*222+6,1500,i*222+6,8,0x354f64);
        road(i*318+4,-900,i*318+4,900,9,0x354f64);
    }
    Pen river(col(0x0a5978),62);
    g.DrawBezier(&river,-1500,240,-370,-640,-315,660,1500,80);
    road(-1500,290,1500,-670,22,0x56687b);
    road(-1500,-146,1500,-146,31,0x53697e);
    road(-1500,-146,1500,-146,2,0x95a1a6);
    road(0,-920,0,920,51,0x5e7485);
    road(0,-920,0,920,43,0x304459);
    for(int y=-900;y<900;y+=24)road(-10,y,-10,y+11,2,0x7792a7);
    road(9,0,9,920,13,0x114788);road(9,0,9,920,7,0x31bffa);
    if(names){
        FontFamily ff(L"Microsoft YaHei");
        Gdiplus::Font font(&ff,19,FontStyleRegular,UnitPixel);
        SolidBrush txt(col(0xe3edf6));
        auto name=[&](const wchar_t*t,float x,float y){g.DrawString(t,-1,&font,PointF(x,y),&txt);};
        name(L"锦山街",92,-162);name(L"西环路",38,79);name(L"滨河公园",-288,45);
        name(L"文昌街",-234,-162);name(L"东苑路",338,79);
    }
    if(gps()){
        SolidBrush halo(Color(60,64,185,255)),white(col(0xffffff)),cyan(col(0x008eff));
        g.FillEllipse(&halo,-40,-49,98,98);
        Point outline[]={{9,-38},{37,27},{9,16},{-19,27}};
        Point arrow[]={{9,-28},{29,19},{9,11},{-11,19}};
        g.FillPolygon(&white,outline,4);g.FillPolygon(&cyan,arrow,4);
    }
    lv_obj_invalidate(tree);
}
lv_obj_t *mapBadge(lv_align_t anchor,int x,int y){
    auto box=panel(root,0,0,LV_SIZE_CONTENT,LV_SIZE_CONTENT,dark);
    lv_obj_set_style_radius(box,12,0);
    lv_obj_set_style_pad_hor(box,14,0);
    lv_obj_set_style_pad_ver(box,10,0);
    lv_obj_set_style_pad_column(box,18,0);
    lv_obj_set_flex_flow(box,LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(box,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
    lv_obj_align(box,anchor,x,y);
    return box;
}
void speedDigits(const char *num){
    using namespace Gdiplus;
    static uint32_t data[120][160];
    static lv_image_dsc_t face{};
    wchar_t digits[8]{};
    MultiByteToWideChar(CP_UTF8,0,num,-1,digits,8);
    Bitmap bitmap(160,120,640,PixelFormat32bppRGB,(BYTE*)data);
    Graphics g(&bitmap);
    g.Clear(Color(255,(dark>>16)&255,(dark>>8)&255,dark&255));
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    FontFamily family(L"Segoe UI");
    GraphicsPath path;
    path.AddString(digits,-1,&family,FontStyleBold,84.f,PointF(0,0),StringFormat::GenericTypographic());
    RectF bounds;
    path.GetBounds(&bounds);
    if(bounds.Width<=0||bounds.Height<=0){
        auto card=panel(root,18,64,128,108,dark);
        lv_obj_align(label(card,0,0,num,ink,&lv_font_montserrat_32),LV_ALIGN_TOP_MID,0,12);
        lv_obj_align(label(card,0,0,"km/h",0x13bfff),LV_ALIGN_BOTTOM_MID,0,-12);
        return;
    }
    float scale=std::min(142.f/bounds.Width,64.f/bounds.Height);
    if(num[0]=='-')scale=1.f;
    const float numberWidth=bounds.Width*scale;
    g.TranslateTransform(80.f-scale*(bounds.X+bounds.Width/2),38.f-scale*(bounds.Y+bounds.Height/2));
    g.ScaleTransform(scale,scale);
    SolidBrush brush(Color(255,245,250,255));
    g.FillPath(&brush,&path);
    g.ResetTransform();
    path.Reset();
    path.AddString(L"km/h",-1,&family,FontStyleBold,26.f,PointF(0,0),StringFormat::GenericTypographic());
    path.GetBounds(&bounds);
    g.TranslateTransform(80.f-bounds.X-bounds.Width/2,102.f-bounds.Y-bounds.Height/2);
    brush.SetColor(Color(255,19,191,255));
    g.FillPath(&brush,&path);
    face.header.magic=LV_IMAGE_HEADER_MAGIC;face.header.cf=LV_COLOR_FORMAT_XRGB8888;
    const int half=std::min(80,int(std::max(numberWidth,bounds.Width)/2)+5);
    auto speedCard=panel(root,18,64,2*half+20,132,dark);
    lv_obj_set_style_radius(speedCard,20,0);
    lv_obj_set_style_clip_corner(speedCard,true,0);
    face.header.w=160;face.header.h=120;face.header.stride=640;
    face.data_size=sizeof data;face.data=(uint8_t*)data;
    auto display=lv_image_create(speedCard);
    lv_image_set_src(display,&face);
    lv_obj_center(display);
}
void map(){
    tree=lv_image_create(root);
    tile.header.magic=LV_IMAGE_HEADER_MAGIC;tile.header.cf=LV_COLOR_FORMAT_XRGB8888;
    tile.header.w=1024;tile.header.h=556;tile.header.stride=4096;
    tile.data_size=sizeof pixels;tile.data=(uint8_t*)pixels;
    lv_image_set_src(tree,&tile);lv_obj_set_pos(tree,0,44);
    lv_obj_add_flag(tree,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(tree,[](lv_event_t*){
        lv_point_t v;lv_indev_get_vect(lv_indev_active(),&v);
        if(!v.x&&!v.y)return;
        dx=std::clamp(dx+v.x,-410,410);dy=std::clamp(dy+v.y,-245,245);paint();
    },LV_EVENT_PRESSING,nullptr);
    paint();
    status=label(root,18,9,"");
    char num[40]="--";
    if(gps())snprintf(num,sizeof num,"%d",state==Moving?sensors[1].value:0);
    speedDigits(num);
    auto heading=mapBadge(LV_ALIGN_TOP_RIGHT,-18,64);
    const char* dirs[]={"北","东北","东","东南","南","西南","西","西北"};
    int h=sensors[0].value;
    snprintf(num,sizeof num,"%s   %03d°",dirs[((h+22)/45)%8],h);
    label(heading,0,0,sensors[0].online?num:"航向 --",mint);
    btn(910,156,96,"+",[]{zoom=std::min(180,zoom+20);paint();});
    btn(910,213,96,"-",[]{zoom=std::max(70,zoom-20);paint();});
    btn(910,270,96,"回中",[]{dx=dy=0;paint();});
    btn(910,327,96,styles[style],[]{style=(style+1)%3;save();go(Map);});
    btn(910,384,96,"演练",[]{go(Reminder);});
    auto box=mapBadge(LV_ALIGN_BOTTOM_LEFT,18,-76);
    lv_obj_set_style_pad_bottom(box,30,0);
    lv_obj_add_flag(box,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(box,[](lv_event_t*){go(Reminder);},LV_EVENT_CLICKED,nullptr);
    drive=label(box,0,0,"");clockLabel=label(box,0,0,"",ink,&lv_font_montserrat_32);
    remaining=label(box,0,0,"",muted);
    progress=lv_bar_create(box);
    lv_obj_add_flag(progress,LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_remove_flag(progress,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(progress,lv_pct(100),9);
    lv_obj_align(progress,LV_ALIGN_BOTTOM_MID,0,17);
    lv_obj_set_style_bg_opa(progress,255,0);
    lv_obj_set_style_bg_color(progress,color(0x375269),0);
    auto address=mapBadge(LV_ALIGN_BOTTOM_LEFT,18,-18);
    auto road=label(address,0,0,"西环路 / 锦山街附近",ink);
    lv_obj_set_style_max_width(road,350,0);
    lv_obj_set_height(road,p4_font()->line_height);
    lv_label_set_long_mode(road,LV_LABEL_LONG_MODE_DOTS);
    label(address,0,0,"离线示意 / 模拟位置",amber);
    btn(643,524,164,"传感器",[]{go(Hardware);});
    btn(822,524,184,"设置",[]{go(Settings);},blue);
}
void show(Screen s){
    screen=s;
    lv_obj_clean(root);
    switch(s){
    case Map:map();break;
    case Settings:settings();break;
    case Service:service();break;
    case Location:
        header("定位来源   /   模拟");
        row(100,"优先来源",sources[source],[]{source=(source+1)%3;save();go(Location);});
        row(169,"板载 GPS",sensors[1].online?"在线":"断开",[]{sensors[1].online=!sensors[1].online;go(Location);});
        row(238,"手机 GPS",phone?"在线":"断开",[]{phone=!phone;go(Location);});
        label(root,38,340,gps()?mobile()?"当前使用手机模拟定位":"当前使用板载模拟定位":"定位中断",mint);
        label(root,38,400,"自动模式优先板载，断开时切换手机。两者共用模拟车速。",muted);
        break;
    case Report:reporting();break;
    case Reminder:reminder();break;
    case Monitor:
        header("系统资源监控");
        label(root,36,115,"本机使用率   /   Windows",muted);
        detail=label(root,36,173,"",mint,&lv_font_montserrat_32);
        label(root,36,273,"P4 未连接    ·    PSRAM、Flash、TF、Wi-Fi 暂无实测数据",amber);
        break;
    case Hardware:
        editing=false;build_ui();btn(786,544,202,"返回巡航",[]{go(Map);},blue);break;
    }
    update();
}
void init(){
    root=lv_screen_active();lv_obj_remove_flag(root,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(root,color(dark),0);
    load();metrics();show(Map);
    lv_timer_create([](lv_timer_t*){metrics();advance(1);update();},1000,nullptr);
}
}
