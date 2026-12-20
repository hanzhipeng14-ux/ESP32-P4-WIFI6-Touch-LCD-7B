// Desktop-only preview; no networking or firmware writes.
#include <sapi.h>
#pragma comment(lib,"sapi.lib")
#pragma comment(lib,"ole32.lib")
namespace cruise {
enum Screen {Map,Settings,Service,Location,Report,Reminder,Monitor,Hardware,Rest,Attitude,Trip,Guard};
bool wide=true,tracking=true,trail=true,village=true,day=false,home=false,voice=false,dense=true,gforce=false,armed=false;
int sensitivity=1,station=-1,baseX=0,baseY=0;
bool autoZoom=true;
ULONGLONG manualUntil=0,stableSince=0;
int candidate=-1,stableLevel=15;
double junctionKm=-1;
double distanceKm=0;
int samples=0;
void drawRest();
struct Motion {float roll=2.4f,pitch=1.2f,ax=.03f,ay=.06f;} motion;
ISpVoice *speaker=nullptr;
void toggleVoice(){
    if(!speaker){
        CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
        CoCreateInstance(CLSID_SpVoice,nullptr,CLSCTX_INPROC_SERVER,IID_ISpVoice,(void**)&speaker);
    }
    voice=speaker&&!voice;
    if(speaker)speaker->Speak(voice?L"驾驶提醒已开启":nullptr,SPF_ASYNC|SPF_PURGEBEFORESPEAK,nullptr);
}
constexpr int dark=0x091722,card=0x152c40,blue=0x176bde,amber=0xffc16a;
Screen screen=Map;
lv_obj_t *progress;
lv_obj_t *root,*status,*drive,*clockLabel,*detail,*tree,*field,*message,*token,*device;
int style=0,zoom=80,dx=0,dy=0,source=0,interval=15,stopped=300;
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
    if(!path().empty()){
        if(auto f=_wfopen((path()+L".view").c_str(),L"w")){
            fprintf(f,"%d %d %d 80 %d",int(home),baseX,baseY,int(autoZoom));fclose(f);
        }
    }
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
    if(!path().empty()){
        if(auto f=_wfopen((path()+L".view").c_str(),L"r")){
            int active=0;
            int oldZoom=0,enabled=1;
            int fields=fscanf(f,"%d%d%d%d%d",&active,&baseX,&baseY,&oldZoom,&enabled);
            if(fields==5)autoZoom=enabled!=0;
            if(fields>=4&&active){
                home=true;dx=std::clamp(baseX,-410,410);dy=std::clamp(baseY,-245,245);
            }
            fclose(f);
        }
    }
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
        if(state==Moving&&sensors[1].value>0){
            int old=elapsed;
            elapsed+=seconds;
            distanceKm+=seconds*sensors[1].value/3600.;
            if(tracking)++samples;
            if(voice&&alerts&&speaker&&((old/3600!=elapsed/3600&&old<14400)||
                (dense&&elapsed>=10800&&elapsed<14400&&old/600!=elapsed/600)||(old<13800&&elapsed>=13800)))
                speaker->Speak(elapsed>=14400?L"请安全停车休息":L"请注意驾驶时间，安排休息",SPF_ASYNC|SPF_PURGEBEFORESPEAK,nullptr);
        }
    }
}
const char* warning(){
    if(!gps())return "定位中断 · 计时暂停";
    if(state==Parked)return rest>=1200?"休息完成 · 已重置":"停车休息中";
    if(!alerts)return "提醒关闭";
    if(elapsed>=14400)return "请安全停车休息";
    if(elapsed>=13800)return "尽快安排休息";
    if(elapsed>=10800)return dense?"每10分钟提醒":"建议休息";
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
static uint32_t strip[44][1024];
static lv_image_dsc_t stripImage{};
void createStatus(){
    stripImage.header.magic=LV_IMAGE_HEADER_MAGIC;
    stripImage.header.cf=LV_COLOR_FORMAT_XRGB8888;
    stripImage.header.w=1024;stripImage.header.h=44;stripImage.header.stride=4096;
    stripImage.data_size=sizeof strip;stripImage.data=(uint8_t*)strip;
    status=lv_image_create(root);lv_image_set_src(status,&stripImage);
}
void drawStatus(){
    using namespace Gdiplus;
    Bitmap bitmap(1024,44,4096,PixelFormat32bppRGB,(BYTE*)strip);
    Graphics g(&bitmap);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    auto rgb=[](int v){return Color(255,v>>16,(v>>8)&255,v&255);};
    constexpr int white=0xf6faff,sky=0x19bfff,track=0x253d56;
    g.Clear(rgb(0x0c1929));
    FontFamily latin(L"Segoe UI"),cn(L"Microsoft YaHei");
    auto text=[&](float x,float y,const wchar_t*s,int size,int tint,bool bold,bool right=false,bool chinese=false){
        Gdiplus::Font font(chinese?&cn:&latin,(float)size,bold?FontStyleBold:FontStyleRegular,UnitPixel);
        StringFormat fmt;fmt.SetAlignment(right?StringAlignmentFar:StringAlignmentNear);
        fmt.SetLineAlignment(StringAlignmentCenter);SolidBrush brush(rgb(tint));
        g.DrawString(s,-1,&font,PointF(x,y),&fmt,&brush);
    };
    SYSTEMTIME now;GetLocalTime(&now);
    wchar_t value[24];swprintf_s(value,L"%02d:%02d",now.wHour,now.wMinute);
    text(2,21,value,25,white,true);
    Point arrow[]={{92,10},{100,31},{92,27},{84,31}};
    SolidBrush nav(rgb(gps()?sky:muted)),dot(rgb(tracking&&gps()?0xff6273:muted));
    g.FillPolygon(&nav,arrow,4);
    text(105,22,!gps()?L"未定位":mobile()?L"手机 GPS":L"模拟 GPS",16,white,true,false,true);
    g.FillEllipse(&dot,199,16,11,11);
    text(215,22,!tracking?L"关闭":gps()?L"记录":L"暂停",16,muted,false,false,true);
    const int edges[]={275,386,499,638,753,843};
    const wchar_t *names[]={L"CPU",L"RAM",L"PSRAM",L"Flash",L"TF"};
    const int usage[]={cpu,ram,-1,-1,-1};
    for(int i=0;i<5;i++){
        const int x=edges[i],end=edges[i+1]-17,n=usage[i];
        text(x,20,names[i],16,muted,false);
        if(n>=0)swprintf_s(value,L"%d%%",n);else wcscpy_s(value,L"--");
        text(end+3,19,value,20,white,true,true);
        Pen bar(rgb(track),3);bar.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
        g.DrawLine(&bar,x,35,end,35);
        if(n>0){bar.SetColor(rgb(i%2?mint:sky));g.DrawLine(&bar,x,35,x+(end-x)*n/100,35);}
    }
    Pen signal(rgb(muted),3);signal.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
    for(int r:{19,12,5})g.DrawArc(&signal,856-r,31-r,2*r,2*r,225.f,90.f);
    text(880,22,L"--",18,muted,false);
    text(968,22,L"--",20,white,true,true);
    Pen shell(rgb(muted),2);g.DrawRectangle(&shell,976,14,32,16);
    SolidBrush cap(rgb(muted));g.FillRectangle(&cap,1011,18,3,8);
    Pen divider(rgb(track));g.DrawLine(&divider,0,43,1023,43);
    lv_obj_invalidate(status);
}
void update(){
    if(screen==Rest)drawRest();
    if(screen==Map||screen==Rest||screen==Guard||screen==Trip||screen==Attitude){
        drawStatus();
    }
    if(screen==Map||screen==Reminder){
        if(screen==Reminder){
            lv_label_set_text_fmt(clockLabel,"%02d:%02d:%02d",elapsed/3600,elapsed/60%60,elapsed%60);
            lv_label_set_text(drive,warning());
        }
        lv_obj_set_style_text_color(drive,color(!gps()||elapsed>=13800?0xff826a:elapsed>=3600?amber:mint),0);
        if(screen==Map){
            bool parked=gps()&&state==Parked;
            int limit=parked?1200:14400;
            int value=std::min(limit,parked?rest:elapsed);
            int t=parked?rest:elapsed;
            if(t<3600)lv_label_set_text_fmt(clockLabel,"%02d:%02d",t/60,t%60);
            else lv_label_set_text_fmt(clockLabel,"%d:%02d:%02d",t/3600,t/60%60,t%60);
            const char *caption=!gps()?"定位暂停":parked?(rest>=1200?"休息完成":"休息"):
                !alerts?"提醒关":elapsed>=14400?"安全停车":elapsed>=13800?"尽快休息":
                elapsed>=7200?"建议休息":state==Traffic?"等灯":"驾驶";
            lv_label_set_text(drive,caption);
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
            state=State(intptr_t(lv_event_get_user_data(e)));if(state!=Parked){rest=0;armed=false;}go(Reminder);
        },(void*)intptr_t(i));
        lv_obj_set_style_bg_color(lv_obj_get_parent(l),color(state==i?blue:card),0);
    }
    btn(26,302,182,"+ 1 小时",[]{advance(3600);update();});
    btn(224,302,182,"+ 10 分钟",[]{advance(600);update();});
    btn(422,302,182,"+ 1 分钟",[]{advance(60);update();});
    btn(620,302,182,"+ 1 秒",[]{advance(1);update();});
    btn(818,302,178,"重置",[]{elapsed=rest=0;state=Moving;armed=false;go(Reminder);});
    btn(280,510,220,"查看休息仪表",[]{go(Rest);});
    btn(530,510,280,junctionKm>distanceKm?"结束路口演练":"模拟接近路口 150 m",[]{
        junctionKm=junctionKm>distanceKm?-1:distanceKm+0.15;
        go(Map);
    });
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
    g.Clear(col(day?0xd6dfeb:land[style]));
    g.TranslateTransform((wide?512.f:377.f)+dx,389.f+dy);
    g.ScaleTransform(zoom/100.f,zoom/100.f);
    g.TranslateTransform(-9.f,0.f);
    SolidBrush block(col(day?0xf6f4ed:style==1?0x304938:0x21394b)),park(col(day?0x9fdbb3:0x10483e));
    const int extent=100000/zoom+350;
    const int stride=zoom<24?4:zoom<45?2:1;
    for(int x=-extent/106-stride;x<=extent/106;x+=stride)for(int y=-extent/74-stride;y<=extent/74;y+=stride){
        int xx=x*106+12, yy=y*74+8;
        g.FillRectangle((x+y)%9?&block:&park,xx,yy,106*stride-16,74*stride-16);
        if(style==1&&stride==1)for(int j=0;j<4;j++)g.FillRectangle(&park,xx+6+20*j,yy+6,11,44);
    }
    if(style==2){
        Pen contour(col(0x39605a),2);
        for(int i=0;i<20;i++)g.DrawEllipse(&contour,140-14*i,-220-9*i,130+28*i,70+18*i);
    }
    auto road=[&](int x1,int y1,int x2,int y2,float width,int rgb){
        Pen p(col(rgb),width);g.DrawLine(&p,x1,y1,x2,y2);
    };
    for(int i=-extent/222;i<=extent/222;i++){
        road(-extent,i*222+6,extent,i*222+6,8,0x354f64);
        road(i*318+4,-extent,i*318+4,extent,9,0x354f64);
    }
    Pen river(col(0x0a5978),62);
    g.DrawBezier(&river,-1500,240,-370,-640,-315,660,1500,80);
    road(-extent,extent*32/100-190,extent,-extent*32/100-190,22,0x56687b);
    road(-extent,-146,extent,-146,31,0x53697e);
    road(-extent,-146,extent,-146,2,0x95a1a6);
    road(0,-extent,0,extent,51,0x5e7485);
    road(0,-extent,0,extent,43,0x304459);
    for(int y=-900;y<900;y+=24)road(-10,y,-10,y+11,2,0x7792a7);
    if(trail){road(9,0,9,920,13,0x114788);road(9,0,9,920,7,0x31bffa);}
    if(names){
        FontFamily ff(L"Microsoft YaHei");
        Gdiplus::Font font(&ff,19,FontStyleRegular,UnitPixel);
        SolidBrush txt(col(day?0x112e44:0xe3edf6));
        auto name=[&](const wchar_t*t,float x,float y){g.DrawString(t,-1,&font,PointF(x,y),&txt);};
        name(L"锦山街",92,-162);name(L"西环路",38,79);name(L"滨河公园",-288,45);
        name(L"文昌街",-234,-162);name(L"东苑路",338,79);
    }
    if(gps()){
        g.ResetTransform();
        g.TranslateTransform((wide?503.f:368.f)+dx,389.f+dy);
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
namespace instruments {
using namespace Gdiplus;
constexpr int sky=0x13bfff,base=0x0b1929,bg=0x192e44;
Color c(int rgb){return Color(255,rgb>>16,(rgb>>8)&255,rgb&255);}
struct Canvas {
    Bitmap image{1024,556,4096,PixelFormat32bppRGB,(BYTE*)pixels};
    Graphics g{&image};
    FontFamily font{L"Microsoft YaHei"};
    Canvas(){
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        g.Clear(c(base));
    }
    void text(int x,int y,const wchar_t*t,int size=20,int rgb=ink,bool center=false){
        Gdiplus::Font f(&font,(REAL)size,FontStyleBold,UnitPixel);
        SolidBrush b(c(rgb));StringFormat fmt;
        fmt.SetAlignment(center?StringAlignmentCenter:StringAlignmentNear);
        fmt.SetLineAlignment(StringAlignmentCenter);
        g.DrawString(t,-1,&f,PointF((REAL)x,(REAL)y),&fmt,&b);
    }
    void line(float x,float y,float a,float b,int rgb,float width=2){
        Pen p(c(rgb),width);p.SetLineCap(LineCapRound,LineCapRound,DashCapRound);g.DrawLine(&p,x,y,a,b);
    }
    void disk(int x,int y,int r,int rgb){
        SolidBrush b(c(rgb));g.FillEllipse(&b,x-r,y-r,2*r,2*r);
    }
    void tick(int x,int y,double angle,int r,int len,int rgb,float thick){
        double a=angle*0.01745329252;
        line(x+sin(a)*r,y-cos(a)*r,x+sin(a)*(r-len),y-cos(a)*(r-len),rgb,thick);
    }
    void car(int x,int y,bool side,float angle,float scale){
        auto save=g.Save();g.TranslateTransform((REAL)x,(REAL)y);g.RotateTransform(angle);g.ScaleTransform(scale,scale);
        LinearGradientBrush body(Point(0,-36),Point(0,38),c(0xffffff),c(0x6988a3));
        LinearGradientBrush glass(Point(0,-32),Point(0,-3),c(0x729ab7),c(0x061522));
        SolidBrush lamp(c(0xd8fdff)),red(c(0xff4455));
        if(side){
            Point p[]={{-115,22},{-115,-9},{-100,-29},{-27,-32},{-8,-28},{27,-6},{87,3},{102,8},{110,19},{107,32},{-111,32}};
            g.FillPolygon(&body,p,11);
            Point w[]={{-96,-24},{-32,-26},{-15,-22},{14,-6},{-100,-6}};
            g.FillPolygon(&glass,w,5);line(-53,-24,-53,-6,base,4);line(-8,-18,-2,-6,base,4);
            line(-110,27,105,27,base,5);line(-110,12,101,12,0x52677c,1);line(14,-4,14,22,0x52677c,1);
            g.FillRectangle(&red,-114,-3,17,9);line(82,8,100,12,0xe0ffff,5);
            for(int a:{-72,66}){
                disk(a,29,21,0x061522);disk(a,29,15,0x456581);
                for(int j=0;j<6;j++)tick(a,29,j*60,12,11,0xcbe1f1,2);
                disk(a,29,3,ink);
            }
        }else{
            for(int a:{-65,65})disk(a,34,15,0x041421);
            Point p[]={{-64,-17},{-47,-51},{0,-55},{47,-51},{64,-17},{79,-6},{79,32},{68,41},{-68,41},{-79,32},{-79,-6}};
            g.FillPolygon(&body,p,11);
            Point w[]={{-55,-17},{-44,-46},{44,-46},{55,-17}};
            g.FillPolygon(&glass,w,4);
            for(int sign:{-1,1}){
                line(60*sign,-16,85*sign,-23,0xbad4e7,7);line(69*sign,2,40*sign,9,0xf2ffff,7);
            }
            line(-27,15,27,15,base,20);disk(0,15,6,0x91c2dc);line(-72,32,72,32,0x2d475d,6);
        }
        g.Restore(save);
    }
};
void background(){
    tile.header.magic=LV_IMAGE_HEADER_MAGIC;tile.header.cf=LV_COLOR_FORMAT_XRGB8888;
    tile.header.w=1024;tile.header.h=556;tile.header.stride=4096;
    tile.data_size=sizeof pixels;tile.data=(uint8_t*)pixels;
    tree=lv_image_create(root);lv_image_set_src(tree,&tile);lv_obj_set_pos(tree,0,44);
    createStatus();
}
void top(Canvas &d,const wchar_t* title,const wchar_t* subtitle){
    d.text(20,36,title,28);d.text(185,37,subtitle,17,muted);
    btn(846,57,156,"返回地图",[]{go(Map);},blue);
}
void attitude(){
    background();Canvas d;
    top(d,L"车辆姿态",L"BNO055  /  姿态演示");
    btn(596,57,230,gforce?"查看车身姿态":"查看 G 值与航向",[]{gforce=!gforce;go(Attitude);});
    if(!sensors[0].online){d.text(512,270,L"九轴已断开",27,amber,true);return;}
    const auto &m=motion;
    wchar_t s[60];
    for(int j=0;j<2;j++){
        int x=180+338*j,y=254;
        float a=j?-m.pitch:m.roll;
        d.disk(x,y,148,bg);
        for(int i=-18;i<=18;i++)d.tick(x,y,i*5,139,i%3?7:15,muted,i%3?1:3);
        d.text(x,y-92,gforce?(j?L"纵向加速度":L"横向加速度"):(j?L"俯仰":L"侧倾"),20,muted,true);
        if(gforce){
            for(int i=-2;i<=2;i++)d.line(x+i*42,y-30,x+i*42,y+35,0x4f6683);
            d.line(x-112,y,x+112,y,muted);d.disk(x+int(110*std::clamp(j?m.ay:m.ax,-1.f,1.f)),y,11,sky);
            swprintf_s(s,L"%+.2f g",j?m.ay:m.ax);
        }else{
            d.tick(x,y,a,139,17,sky,5);
            for(int i=-140;i<140;i+=13)d.line(x+i,y+42,x+i+6,y+42,muted,1);
            float delta=126.f*tanf(a*0.0174533f);
            d.line(x-126,y+42-delta,x+126,y+42+delta,sky,3);
            d.car(x,y,j,a,.84f);swprintf_s(s,L"%+.1f°",j?m.pitch:m.roll);
        }
        d.text(x,y+94,s,33,ink,true);
    }
    int h=sensors[0].value;
    d.disk(860,238,138,bg);d.disk(860,238,111,base);
    for(int i=0;i<36;i++)d.tick(860,238,i*10,105,i%3?6:11,muted,2);
    d.text(860,160,L"北",18,sky,true);d.text(860,319,L"南",18,muted,true);
    d.text(780,238,L"西",18,muted,true);d.text(940,238,L"东",18,muted,true);
    auto saved=d.g.Save();d.g.TranslateTransform(860,238);d.g.RotateTransform((REAL)h);
    Point p[]={{0,-64},{20,26},{0,14},{-20,26}};SolidBrush b(c(sky));d.g.FillPolygon(&b,p,4);d.g.Restore(saved);
    swprintf_s(s,L"%03d°",h);d.text(860,417,s,36,ink,true);d.text(860,469,L"九轴模拟",19,muted,true);
    d.text(42,455,L"横向加速度",18,muted);d.text(266,455,L"纵向加速度",18,muted);d.text(491,455,L"坡度估算",18,muted);
    swprintf_s(s,L"%+.2f g",m.ax);d.text(42,493,s,26);
    swprintf_s(s,L"%+.2f g",m.ay);d.text(266,493,s,26);
    swprintf_s(s,L"%+.1f %%",100*tan(m.pitch*0.0174533));d.text(491,493,s,26);
}
void guard(){
    background();Canvas d;top(d,L"停车守护",L"停车状态模拟");
    btn(594,57,232,armed?"解除布防":"模拟驻车布防",[]{
        if(armed)armed=false;
        else if(sensors[0].online&&gps()){state=Parked;armed=true;}
        go(Guard);
    },armed?blue:card);
    d.disk(259,270,197,bg);
    for(int r:{82,117,150}){
        Pen p(c(armed?sky:0x49637b),2);d.g.DrawEllipse(&p,259-r,270-r,r*2,r*2);
    }
    d.car(260,260,true,0,1.38f);
    d.text(260,402,armed?L"已布防":L"未布防",25,armed?mint:muted,true);
    d.text(540,105,L"上次停车位置",19,muted);
    d.text(540,149,L"锦山村 / 西环路",26);d.text(540,191,L"示例记录   14:16 停车 / 14:52 离开",17,muted);
    d.line(540,222,990,222,card);d.text(540,253,L"震动灵敏度",21);
    const char *level[]={"低","中","高"};
    for(int i=0;i<3;i++){
        auto l=button(root,540+i*155,325,144,level[i],[](lv_event_t*e){sensitivity=int(intptr_t(lv_event_get_user_data(e)));go(Guard);},(void*)intptr_t(i));
        lv_obj_set_style_bg_color(lv_obj_get_parent(l),color(i==sensitivity?blue:card),0);
    }
    d.text(540,373,L"历史事件 / 模拟",21);
    d.text(540,419,L"14:25    车身震动                0.18 g",19,amber);
    d.text(540,458,L"14:39    姿态变化                侧倾 +2.1°",19,sky);
    d.text(540,508,!gps()||!sensors[0].online?L"需定位和九轴在线":L"仅模拟，未启用实车监控",17,muted);
}
void trip(){
    background();Canvas d;top(d,L"行程报告",L"模拟器 / 本次运行");
    wchar_t s[90];
    d.text(60,140,L"累计模拟里程",21,muted);swprintf_s(s,L"%.2f km",distanceKm);d.text(60,206,s,48,sky);
    d.text(550,140,L"当前驾驶周期",21,muted);swprintf_s(s,L"%02d:%02d:%02d",elapsed/3600,elapsed/60%60,elapsed%60);d.text(550,206,s,48);
    d.line(58,267,950,267,card);
    swprintf_s(s,L"记录点   %d      本次休息   %02d:%02d      实际上报   0 条",samples,rest/60,rest%60);
    d.text(60,330,s,22);
    btn(56,459,218,"驾驶休息",[]{go(Rest);},blue);btn(300,459,218,"停车守护",[]{go(Guard);});
    btn(543,459,218,"位置上报配置",[]{go(Report);});
}
void restPage(){
    background();
    btn(580,57,246,voice?"语音提醒 开":"语音提醒 关",[]{toggleVoice();go(Rest);},voice?blue:card);
    btn(490,464,240,dense?"加密提醒 开":"加密提醒 关",[]{dense=!dense;go(Rest);},dense?blue:card);
    btn(743,464,252,state==Parked?"模拟继续行驶":"模拟停车休息",[]{
        if(state==Parked){state=Moving;rest=0;armed=false;}else if(gps())state=Parked;
        go(Rest);
    });
    btn(846,57,156,"返回地图",[]{go(Map);},blue);
    btn(490,532,240,"时间演练",[]{go(Reminder);});
    btn(743,532,252,"停车守护",[]{go(Guard);});
}
}
void drawRest(){
    using namespace instruments;
    Canvas d;d.text(20,36,L"驾驶休息",28);d.text(182,37,L"本周期 / 4 小时 · 休息 20 分钟",17,muted);
    bool parking=state==Parked;
    int t=parking?rest:elapsed,limit=parking?1200:14400,left=std::max(0,limit-t);
    int tint=!gps()?muted:parking?mint:t>=13800?0xff816b:t>=10800?amber:mint;
    for(int i=0;i<80;i++)d.tick(250,280,-135+270.*i/79,170,18,i*limit<t*80?tint:0x253b53,6);
    d.text(250,202,!gps()?L"定位暂停":parking?(left?L"停车休息":L"休息完成"):state==Traffic?L"临时停车":L"连续驾驶",24,tint,true);
    wchar_t buf[80];swprintf_s(buf,L"%02d:%02d",parking?t/60:t/3600,parking?t%60:t/60%60);
    d.text(250,270,buf,66,ink,true);d.text(250,337,parking?L"分钟 : 秒":L"小时 : 分钟",18,muted,true);
    swprintf_s(buf,parking?L"还需休息 %02d:%02d":L"距 4 小时 %02d:%02d",parking?left/60:left/3600,parking?left%60:left/60%60);
    d.text(250,429,buf,22,tint,true);
    d.text(493,110,alerts?L"提醒节点":L"提醒已关闭",22);
    const int times[]={60,120,180,230,240};
    const wchar_t *titles[]={L"首次行驶提示",L"建议安排休息",dense?L"开始每 10 分钟提醒":L"三小时提醒",L"剩余 10 分钟",L"请安全停车休息"};
    for(int j=0;j<5;j++){
        int y=159+j*51,col=elapsed>=times[j]*60?mint:muted;
        d.disk(506,y,6,col);swprintf_s(buf,L"%02d:%02d",times[j]/60,times[j]%60);
        d.text(530,y,buf,20,col);d.text(640,y,titles[j],20);
    }
    lv_obj_invalidate(tree);
}
void menu(){
    auto shade=panel(root,0,44,1024,556,0x010914);
    lv_obj_set_style_bg_opa(shade,105,0);
    lv_obj_add_flag(shade,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(shade,[](lv_event_t*){go(Map);},LV_EVENT_CLICKED,nullptr);
    auto sheet=panel(root,469,58,543,531,0x0c1929);
    lv_obj_add_flag(sheet,LV_OBJ_FLAG_CLICKABLE);
    label(sheet,32,29,"地图设置");
    btn(762,76,152,"系统设置",[]{go(Settings);});
    btn(931,76,58,"X",[]{go(Map);},0x0c1929);
    const char*t[]={"手机 GPS","自动缩放","轨迹记录","显示轨迹","村界查询","位置上报","日间模式","设为默认位置"};
    bool *flags[]={&phone,&autoZoom,&tracking,&trail,&village,&report,&day,&home};
    for(int i=0;i<8;i++){
        int y=82+54*i;
        panel(sheet,28,y,487,1,0x243b52);
        label(sheet,34,y+17,t[i]);
        auto sw=lv_switch_create(sheet);lv_obj_set_size(sw,60,32);lv_obj_set_pos(sw,445,y+14);
        lv_obj_set_style_bg_color(sw,color(muted),0);
        lv_obj_set_style_bg_color(sw,color(blue),LV_PART_INDICATOR|LV_STATE_CHECKED);
        lv_obj_set_style_pad_all(sw,-4,LV_PART_KNOB);
        if(*flags[i])lv_obj_add_state(sw,LV_STATE_CHECKED);
        lv_obj_add_event_cb(sw,[](lv_event_t*e){
            auto f=(bool*)lv_event_get_user_data(e);
            bool on=lv_obj_has_state(lv_event_get_target_obj(e),LV_STATE_CHECKED);
            if(f==&report&&on&&(!*url||!*ident||!*auth)){go(Report);return;}
            *f=on;
            if(f==&home){baseX=on?dx:0;baseY=on?dy:0;}
            if(f==&autoZoom){candidate=-1;manualUntil=0;stableLevel=0;}
            if(f==&report||f==&home||f==&autoZoom)save();
            paint();
        },LV_EVENT_VALUE_CHANGED,flags[i]);
    }
}
constexpr int zoomSteps[]={12,14,16,18,21,24,28,32,36,41,47,53,60,70,80,100,120,140,160,180};
constexpr int lastZoomIndex=sizeof(zoomSteps)/sizeof(zoomSteps[0])-1;
static_assert(zoomSteps[13-1]==60 && zoomSteps[15-1]==80);
int zoomIndex(){
    int i=0;
    while(i<lastZoomIndex && zoom*2>=zoomSteps[i]+zoomSteps[i+1])++i;
    return i;
}
lv_obj_t *zoomBadge,*zoomText,*zoomLevel;
lv_timer_t *zoomHide=nullptr;
void applyZoom(int index){
    zoom=zoomSteps[index];
    paint();
    lv_label_set_text_fmt(zoomLevel,"Z%d",1+index);
    lv_label_set_text_fmt(zoomText,"缩放 %d 级",1+index);
    lv_obj_remove_flag(zoomBadge,LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(zoomBadge);
    lv_timer_reset(zoomHide);
    lv_timer_resume(zoomHide);
}
void changeZoom(int delta){
    manualUntil=GetTickCount64()+30000;
    applyZoom(std::clamp(zoomIndex()+delta,0,lastZoomIndex));
}
constexpr int speedLevel(int speed){
    return speed<=0?17:speed<=30?16:speed<=60?15:speed<=90?14:13;
}
static_assert(speedLevel(0)==17 && speedLevel(30)==16 && speedLevel(31)==15 &&
              speedLevel(60)==15 && speedLevel(61)==14 && speedLevel(90)==14 && speedLevel(91)==13);
void followZoom(){
    if(!autoZoom||!gps()){candidate=-1;return;}
    auto now=GetTickCount64();
    int target=speedLevel(state==Moving?sensors[1].value:0);
    if(candidate!=target){candidate=target;stableSince=now;}
    if(now-stableSince>=5000)stableLevel=target;
    if(screen!=Map||!stableLevel||now<manualUntil)return;
    int level=stableLevel+(junctionKm>distanceKm&&stableLevel<17?1:0);
    if(level!=1+zoomIndex())applyZoom(level-1);
}
void toolbar(){
    int x=wide?943:674;
    auto tool=[&](int y,Action a,int bg=dark){
        auto b=btn(x,y,60,"",a,bg);lv_obj_set_height(b,60);lv_obj_set_style_radius(b,16,0);return b;
    };
    auto stroke=[](lv_obj_t*b,int x,int y,int w,int h){
        auto o=panel(b,x,y,w,h,ink);lv_obj_remove_flag(o,LV_OBJ_FLAG_CLICKABLE);
    };
    auto b=tool(72,menu);
    for(int y:{18,28,38})stroke(b,16,y,28,3);
    b=tool(218,[]{changeZoom(1);});
    stroke(b,16,28,28,3);stroke(b,28,16,3,28);
    b=tool(288,[]{changeZoom(-1);});
    stroke(b,16,28,28,3);
    b=tool(366,[]{dx=dy=0;paint();},blue);
    auto ring=panel(b,17,17,26,26,blue);
    lv_obj_set_style_border_color(ring,color(ink),0);lv_obj_set_style_border_width(ring,3,0);
    lv_obj_remove_flag(ring,LV_OBJ_FLAG_CLICKABLE);
    for(int v:{11,40}){stroke(b,28,v,3,9);stroke(b,v,28,9,3);}
    stroke(b,27,27,6,6);
    zoomLevel=label(root,x+10,450,"");
    lv_label_set_text_fmt(zoomLevel,"Z%d",1+zoomIndex());
    zoomBadge=panel(root,x-150,259,138,48,dark);
    zoomText=label(zoomBadge,0,0,"",mint);
    lv_obj_center(zoomText);
    lv_obj_add_flag(zoomBadge,LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(zoomBadge,LV_OBJ_FLAG_CLICKABLE);
    zoomHide=lv_timer_create([](lv_timer_t*t){
        lv_obj_add_flag(zoomBadge,LV_OBJ_FLAG_HIDDEN);
        lv_timer_pause(t);
    },1500,nullptr);
    lv_timer_pause(zoomHide);
    lv_obj_add_event_cb(zoomBadge,[](lv_event_t*){
        lv_timer_delete(zoomHide);
        zoomHide=nullptr;
    },LV_EVENT_DELETE,nullptr);
    b=tool(512,[]{wide=!wide;go(Map);});
    for(int v:{16,42}){
        int p=wide?58-v:v;
        stroke(b,p,v==16?16:30,3,14);stroke(b,v==16?16:30,p,14,3);
    }
    btn(wide?782:526,524,125,styles[style],[]{style=(style+1)%3;save();go(Map);});
}
void northDial(lv_obj_t *parent,int heading,bool online){
    using namespace Gdiplus;
    constexpr int size=136;
    static uint32_t buffer[size][size];
    static lv_image_dsc_t dial{};
    Bitmap bitmap(size,size,sizeof buffer[0],PixelFormat32bppRGB,(BYTE*)buffer);
    Graphics g(&bitmap);
    g.Clear(instruments::c(0x0c1929));
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.TranslateTransform(size/2.f,size/2.f);
    g.ScaleTransform(size/76.f,size/76.f);
    SolidBrush face(instruments::c(card)),north(instruments::c(0xff686a)),south(instruments::c(ink));
    g.FillEllipse(&face,-37,-37,74,74);
    if(online)g.RotateTransform(-float(heading));
    Pen marks(instruments::c(muted),1.5f);
    for(int i=0;i<24;i++){
        if(i||!online)g.DrawLine(&marks,0,-34,0,i%6?-31:-27);
        g.RotateTransform(15);
    }
    if(online){
        Point a[]={{0,-24},{-8,0},{8,0}},b[]={{0,24},{-8,0},{8,0}};
        g.FillPolygon(&north,a,3);g.FillPolygon(&south,b,3);
        FontFamily family(L"Segoe UI");
        Gdiplus::Font font(&family,13,FontStyleBold,UnitPixel);
        StringFormat format;format.SetAlignment(StringAlignmentCenter);
        format.SetLineAlignment(StringAlignmentCenter);
        g.DrawString(L"N",1,&font,PointF(0,-30),&format,&north);
    }else g.DrawLine(&marks,-7,0,7,0);
    dial.header.magic=LV_IMAGE_HEADER_MAGIC;dial.header.cf=LV_COLOR_FORMAT_XRGB8888;
    dial.header.w=size;dial.header.h=size;dial.header.stride=sizeof buffer[0];
    dial.data_size=sizeof buffer;dial.data=(uint8_t*)buffer;
    auto icon=lv_image_create(parent);lv_image_set_src(icon,&dial);lv_obj_align(icon,LV_ALIGN_TOP_MID,0,4);
}
struct StationSpec {int peakKW;enum Access{Unknown,Allowed,Denied} access;};
constexpr StationSpec demoStations[]={{480,StationSpec::Allowed},{180,StationSpec::Denied}};
void stationSpec(lv_obj_t *box,int i,int x,int y,bool full){
    auto spec=demoStations[i];
    char power[48];
    if(spec.peakKW>0)snprintf(power,sizeof power,"%s%d kW",full?"单枪最大 ":"",spec.peakKW);
    else strcpy(power,"-- kW");
    label(box,x,y,power,0x45caff);
    label(box,x+(full?205:111),y,spec.access==StationSpec::Allowed?"重卡可用":
        spec.access==StationSpec::Denied?"重卡不可用":"重卡待核实",
        spec.access==StationSpec::Allowed?mint:spec.access==StationSpec::Denied?amber:muted);
}
void sidebar(const char*dir,int h){
    auto p=panel(root,754,44,270,556,0x0c1929);
    lv_obj_set_style_radius(p,0,0);
    northDial(p,h,sensors[0].online);
    label(p,18,111,sensors[0].online?dir:"--");
    char deg[24]="--";if(sensors[0].online)snprintf(deg,sizeof deg,"%03d°",h);
    lv_obj_align(label(p,0,0,deg,0x13bfff),LV_ALIGN_TOP_RIGHT,-18,111);
    panel(p,17,145,236,1,0x243b52);
    label(p,18,151,"前方充电站");label(p,195,151,"模拟",muted);
    for(int i=0;i<2;i++){
        auto box=panel(p,14,183+112*i,242,104,station==i?0x185489:card);
        lv_obj_add_flag(box,LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(box,[](lv_event_t*e){
            int n=int(intptr_t(lv_event_get_user_data(e)));station=n==station?-1:n;go(Map);
        },LV_EVENT_CLICKED,(void*)intptr_t(i));
        label(box,11,7,i?"860 m":"420 m");
        label(box,94,7,i?"左侧 河西超充":"右侧 锦山快充",muted);
        label(box,11,39,i?"空闲 3/8":"空闲 5/12",mint);
        label(box,130,39,i?"0.96元/度":"1.08元/度");
        stationSpec(box,i,11,71,false);
    }
    panel(p,17,409,236,1,0x243b52);
    char km[40];snprintf(km,sizeof km,"%.1f km",distanceKm);
    label(p,18,419,km);label(p,130,419,gps()?"海拔 128 m":"海拔 --",muted);
    lv_obj_set_height(btn(772,520,109,"姿态",[]{go(Attitude);},blue),58);
    lv_obj_set_height(btn(895,520,109,"报告",[]{go(Trip);}),58);
    if(station>=0){
        auto tip=panel(root,199,215,370,138,dark);
        label(tip,16,12,station?"河西超充 / 左侧 860 m":"锦山快充 / 右侧 420 m");
        label(tip,16,55,station?"空闲 3/8    0.96元/度":"空闲 5/12    1.08元/度",mint);
        stationSpec(tip,station,16,96,true);
        btn(502,240,53,"X",[]{station=-1;go(Map);});
    }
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
    createStatus();
    char num[40]="--";
    if(gps())snprintf(num,sizeof num,"%d",state==Moving?sensors[1].value:0);
    speedDigits(num);
    if(wide){
    auto heading=mapBadge(LV_ALIGN_TOP_LEFT,18,206);
    const char* dirs[]={"北","东北","东","东南","南","西南","西","西北"};
    int h=sensors[0].value;
    snprintf(num,sizeof num,"%s   %03d°",dirs[((h+22)/45)%8],h);
    label(heading,0,0,sensors[0].online?num:"航向 --",mint);
    }else{
        const char *dirs[]={"北","东北","东","东南","南","西南","西","西北"};
        int h=sensors[0].value;sidebar(dirs[((h+22)/45)%8],h);
    }
    toolbar();
    auto box=mapBadge(LV_ALIGN_BOTTOM_LEFT,18,-76);
    lv_obj_set_style_pad_column(box,10,0);
    lv_obj_set_style_pad_ver(box,5,0);
    lv_obj_set_style_pad_bottom(box,16,0);
    lv_obj_add_flag(box,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(box,[](lv_event_t*){go(Rest);},LV_EVENT_CLICKED,nullptr);
    drive=label(box,0,0,"");clockLabel=label(box,0,0,"",ink,&lv_font_montserrat_32);
    progress=lv_bar_create(box);
    lv_obj_add_flag(progress,LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_remove_flag(progress,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(progress,lv_pct(100),5);
    lv_obj_align(progress,LV_ALIGN_BOTTOM_MID,0,8);
    lv_obj_set_style_bg_opa(progress,255,0);
    lv_obj_set_style_bg_color(progress,color(0x375269),0);
    auto address=mapBadge(LV_ALIGN_BOTTOM_LEFT,18,-18);
    auto road=label(address,0,0,village?"锦山村 / 西环路":"西环路",ink);
    lv_obj_set_style_max_width(road,260,0);
    lv_obj_set_height(road,p4_font()->line_height);
    lv_label_set_long_mode(road,LV_LABEL_LONG_MODE_DOTS);
    label(address,0,0,"离线示意 / 模拟位置",amber);
}
void show(Screen s){
    screen=s;
    lv_obj_clean(root);
    switch(s){
    case Map:map();break;
    case Rest:instruments::restPage();break;
    case Attitude:instruments::attitude();break;
    case Trip:instruments::trip();break;
    case Guard:instruments::guard();break;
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
    followZoom();
    lv_timer_create([](lv_timer_t*){metrics();advance(1);followZoom();update();},1000,nullptr);
}
}
