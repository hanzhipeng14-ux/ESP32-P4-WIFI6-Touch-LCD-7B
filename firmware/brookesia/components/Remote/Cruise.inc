#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_sntp.h"
#include "esp_wifi.h"
#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"
#include "board_storage.h"
#include "png.h"
#include "cJSON.h"
#include "nvs.h"
#include <ctime>
#include <cmath>
#include <string>

extern "C" void cruise_ble(bool);
namespace cruise {
using diagnostics::Fix;
static Fix phone;
static std::atomic<bool> accept{};
static int64_t now(){return esp_timer_get_time()/1000;}
extern "C" void cruise_packet(const uint8_t *p){
    if(!accept||p[0]!=0x50||p[1]!=1)return;
    auto u=[&](int i){return p[i]+256*p[i+1];};
    int32_t lat,lon;
    memcpy(&lat,p+2,4);memcpy(&lon,p+6,4);
    if(lat< -900000000||lat>900000000||lon< -1800000000||lon>1800000000||
       u(10)>10000||!u(14)||u(14)>5000||u(16)>2000||(u(12)>=36000&&u(12)!=65535))return;
    Fix f{lat/1e7,lon/1e7,u(10)*.036,u(12)<36000?u(12)/100.:-1,u(14)*.01,esp_timer_get_time()-1000LL*u(16)};
    portENTER_CRITICAL(&diagnostics::guard);
    phone=f;
    portEXIT_CRITICAL(&diagnostics::guard);
}
struct Config {
    bool on[8]={false,true,true,true,false,false,false,false};
    int style{};
    double lat{},lon{};
    char key[65]{},url[192]{},token[160]{},device[49]{};
};
static Config cfg;
static nvs_handle_t nv;
static const char *notice="";
static bool save(){
    bool ok=nv&&nvs_set_blob(nv,"settings",&cfg,sizeof(cfg))==ESP_OK&&nvs_commit(nv)==ESP_OK;
    notice=ok?"已保存":"保存失败";
    return ok;
}
struct Point {int32_t lat,lon;uint32_t ts;};
struct Block {uint32_t seq;Point p[16];};
static Block *history;
static unsigned count;
static bool dirty;
static void flushTrack(){
    if(!dirty||!nv||!count)return;
    unsigned i=((count-1)/16)%64;
    char k[12];snprintf(k,sizeof(k),"track%u",i);
    auto &b=history[i];b.seq=count;
    if(nvs_set_blob(nv,k,&b,sizeof b)==ESP_OK&&nvs_commit(nv)==ESP_OK)dirty=false;
    else notice="轨迹保存失败";
}
static void load(){
    static bool loaded;
    if(loaded)return;
    if(nvs_open("cruise",NVS_READWRITE,&nv)!=ESP_OK){notice="存储不可用";return;}
    history=(Block*)heap_caps_calloc(64,sizeof(Block),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!history){nvs_close(nv);nv=0;notice="轨迹内存不足";return;}
    loaded=true;
    size_t n=sizeof cfg;
    Config tmp;
    if(nvs_get_blob(nv,"settings",&tmp,&n)==ESP_OK&&n==sizeof tmp)cfg=tmp;
    for(unsigned i=0;i<64;i++){
        char k[12];snprintf(k,sizeof k,"track%u",i);n=sizeof(Block);
        if(nvs_get_blob(nv,k,&history[i],&n)==ESP_OK)count=std::max<unsigned>(count,history[i].seq);
    }
    accept=cfg.on[0];
    if(accept)cruise_ble(true);
}
static double world(int z){return 256.*(1<<z);}
static double px(double lon,int z){return (lon+180)/360*world(z);}
static double py(double lat,int z){return (1-asinh(tan(std::clamp(lat,-85.,85.)*M_PI/180))/M_PI)*.5*world(z);}
struct Tile {int x,y,z,style;uint16_t *pixels;};
struct Job {
    int kind;
    Tile tile;
    Config settings;
    Fix fix;
    char result[100];
};
static QueueHandle_t jobs,done;

static std::atomic<bool> reporting{},villages{};
static int request(const char *url,uint8_t *buf,int cap,const char *body=nullptr,const char *token=nullptr){
    esp_http_client_config_t opt{};
    opt.url=url;opt.timeout_ms=4500;opt.crt_bundle_attach=esp_crt_bundle_attach;
    opt.disable_auto_redirect=true;
    auto h=esp_http_client_init(&opt);
    if(!h)return 0;
    int size=0;
    if(body){
        esp_http_client_set_method(h,HTTP_METHOD_POST);
        esp_http_client_set_header(h,"Content-Type","application/json");
        std::string auth="Bearer ";auth+=token;
        esp_http_client_set_header(h,"Authorization",auth.c_str());
    }
    int len=body?strlen(body):0;
    if(esp_http_client_open(h,len)==ESP_OK&&(!len||esp_http_client_write(h,body,len)==len)
       &&esp_http_client_fetch_headers(h)>=0&&esp_http_client_get_status_code(h)==200){
        size=esp_http_client_read_response(h,(char*)buf,cap);
        if(size<0||!esp_http_client_is_complete_data_received(h))size=0;
    }
    esp_http_client_close(h);esp_http_client_cleanup(h);
    return size;
}
static void *ram(size_t n){return heap_caps_aligned_alloc(16,n,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);}
static bool decode(uint8_t *src,int len,uint16_t *dst,bool overlay){
    if(len<8)return false;
    if(!png_sig_cmp(src,0,8)){
        png_image im{};im.version=PNG_IMAGE_VERSION;
        bool ok=png_image_begin_read_from_memory(&im,src,len)&&im.width==256&&im.height==256;
        im.format=PNG_FORMAT_RGBA;
        auto p=(uint8_t*)ram(256*256*4);
        ok=ok&&p&&png_image_finish_read(&im,nullptr,p,0,nullptr);
        if(ok)for(int i=0;i<65536;i++){
            auto c=p+i*4;
            if(!overlay||c[3]>115)dst[i]=((c[0]>>3)<<11)|((c[1]>>2)<<5)|(c[2]>>3);
        }
        free(p);png_image_free(&im);return ok;
    }
    if(overlay||src[0]!=255||src[1]!=216)return false;
    jpeg_dec_config_t conf=DEFAULT_JPEG_DEC_CONFIG();
    conf.output_type=JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_dec_handle_t h{};
    if(jpeg_dec_open(&conf,&h))return false;
    jpeg_dec_io_t io{};io.inbuf=src;io.inbuf_len=len;io.outbuf=(uint8_t*)dst;
    jpeg_dec_header_info_t hdr{};int bytes=0;
    bool ok=!jpeg_dec_parse_header(h,&io,&hdr)&&hdr.width==256&&hdr.height==256&&
        !jpeg_dec_get_outbuf_len(h,&bytes)&&bytes==131072&&!jpeg_dec_process(h,&io);
    jpeg_dec_close(h);return ok;
}
static void fetch(Job &j){
    auto &t=j.tile;
    static const char *layers[][2]={{"vec","cva"},{"img","cia"},{"ter","cta"}};
    auto src=(uint8_t*)ram(262144);
    auto dst=(uint16_t*)ram(131072);
    if(src&&dst)for(int i=0;i<2;i++){
        char url[450];auto l=layers[t.style][i];
        snprintf(url,sizeof url,"https://t0.tianditu.gov.cn/%s_w/wmts?SERVICE=WMTS&REQUEST=GetTile&VERSION=1.0.0&LAYER=%s&STYLE=default&TILEMATRIXSET=w&FORMAT=tiles&TILEMATRIX=%d&TILEROW=%d&TILECOL=%d&tk=%s",l,l,t.z,t.y,t.x,j.settings.key);
        if(!decode(src,request(url,src,262144),dst,i))break;
        t.pixels=dst;
    }
    free(src);if(!t.pixels)free(dst);
}

static bool inside(FILE *fp,int x,int y,long end,char *name){
    uint16_t n=0;uint32_t rings=0;
    if(!fread(&n,2,1,fp)||!n||n>=100||fread(name,1,n,fp)!=n||!fread(&rings,4,1,fp)||rings>10000)return false;
    name[n]=0;
    bool hit=false;
    while(rings--){
        uint32_t size;
        if(!fread(&size,4,1,fp)||size<3||size>200000||ftell(fp)+long(size)*8>end)return false;
        int32_t a[2],b[2],first[2];
        if(!fread(first,8,1,fp))return false;
        memcpy(a,first,8);
        for(unsigned i=1;i<=size;i++){
            if(i==size)memcpy(b,first,8);
            else if(!fread(b,8,1,fp))return false;
            if((a[1]>y)!=(b[1]>y)&&x<a[0]+(double(b[0])-a[0])*(double(y)-a[1])/(double(b[1])-a[1]))hit=!hit;
            memcpy(a,b,8);
        }
    }
    return hit&&ftell(fp)==end;
}
static void lookup(Job &j){
    strcpy(j.result,"村界 --");
    if(!villages)return;
    const char *path="/sdcard/p4jk/admin/villages.p4v";
    FILE *fp=fopen(path,"rb");
    if(!fp&&board_sdcard_mount()==ESP_OK)fp=fopen(path,"rb");
    if(!fp)return;
    int x=lround(j.fix.lon*1e5),y=lround(j.fix.lat*1e5);
    char magic[8],name[100];int32_t h[5];
    if(fread(magic,8,1,fp)&&!memcmp(magic,"P4VILL01",8)){
        while(villages&&fread(h,20,1,fp)){
            auto pos=ftell(fp);
            if(pos<0||pos>1000000000||h[4]<6||h[4]>16000000)break;
            long end=pos+h[4];
            if(x>=h[0]&&x<=h[2]&&y>=h[1]&&y<=h[3]&&inside(fp,x,y,end,name)){
                strcpy(j.result,name);break;
            }
            if(fseek(fp,end,SEEK_SET))break;
        }
    }
    fclose(fp);
}
static bool configured(const Config &s){
    return !strncmp(s.url,"https://",8)&&s.url[8]&&*s.token&&*s.device&&
        !strpbrk(s.url," \r\n?#@")&&!strpbrk(s.token,"\r\n")&&
        strspn(s.device,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==strlen(s.device);
}
static void sendFix(Job &j){
    strcpy(j.result,"上报未确认");
    auto &s=j.settings;auto f=j.fix;
    if(!reporting||!configured(s)||esp_timer_get_time()-f.stamp>3500000)return;
    static long long start;
    static int id;
    long long ms=(long long)time(nullptr)*1000;
    if(!start)start=ms;
    char trip[48],body[1024],url[220],reply[1536]{},speed[24]="null",course[24]="null",acc[24]="null";
    snprintf(trip,sizeof trip,"p4-%lld",start);
    if(f.speed>=0)snprintf(speed,sizeof speed,"%.2f",f.speed/3.6);
    if(f.course>=0)snprintf(course,sizeof course,"%.2f",f.course);
    if(f.accuracy>=0)snprintf(acc,sizeof acc,"%.2f",f.accuracy);
    snprintf(url,sizeof url,"%s/api/batch",s.url);
    ++id;
    snprintf(body,sizeof body,
        "{\"device_id\":\"%s\",\"dataset_id\":\"%s\",\"trips\":[{\"id\":\"%s\",\"started_ms\":%lld,\"ended_ms\":null,\"end_reason\":null,\"revision\":1}],"
        "\"points\":[{\"id\":%d,\"trip_id\":\"%s\",\"time_ms\":%lld,\"elapsed_ms\":%lld,\"lat\":%.7f,\"lon\":%.7f,\"accuracy_m\":%s,\"gps_altitude_m\":null,\"vertical_accuracy_m\":null,\"speed_mps\":%s,\"bearing_deg\":%s,\"satellites\":null,\"segment_start\":%d}]}",
        s.device,trip,trip,start,id,trip,ms,ms-start,f.lat,f.lon,acc,speed,course,id==1);
    if(!request(url,(uint8_t*)reply,sizeof reply-1,body,s.token))return;
    auto root=cJSON_Parse(reply);
    if(!root)return;
    auto same=[&](const char *key,const char *v){auto str=cJSON_GetStringValue(cJSON_GetObjectItem(root,key));return str&&!strcmp(str,v);};
    if(cJSON_IsTrue(cJSON_GetObjectItem(root,"ok"))&&same("device_id",s.device)&&same("dataset_id",trip)&&
        cJSON_GetNumberValue(cJSON_GetArrayItem(cJSON_GetObjectItem(root,"acked_ids"),0))==id)strcpy(j.result,"上报成功");
    cJSON_Delete(root);
}
static void worker(void*){
    Job job{};
    while(xQueueReceive(jobs,&job,portMAX_DELAY)){
        if(job.kind==2)lookup(job);
        else if(job.kind==1)sendFix(job);
        else fetch(job);
        xQueueSend(done,&job,portMAX_DELAY);
    }
}
static Fix fix;
static bool fromPhone;
static char village[100]="--",report[100]="--";
static int drive,rest;
static int64_t lastSample,recordAt,reportAt,villageAt;
static bool busy;
static void sample(){
    auto t=now();
    diagnostics::Snapshot data;
    Fix mobile;
    portENTER_CRITICAL(&diagnostics::guard);
    data=diagnostics::latest;mobile=phone;
    portEXIT_CRITICAL(&diagnostics::guard);
    auto fresh=[](Fix f){return f.stamp&&esp_timer_get_time()-f.stamp<3500000;};
    fromPhone=cfg.on[0]&&fresh(mobile);
    fix=fromPhone?mobile:fresh(data.fix)?data.fix:Fix{};
    if(data.stamp&&esp_timer_get_time()-data.stamp<3500000&&!strstr(data.row[0],"待校准")){
        double a;
        if(sscanf(data.row[0],"%lf",&a)==1&&a>=0&&a<360)fix.course=a;
    }
    if(t-lastSample<1000)return;
    int dt=lastSample&&t-lastSample<3000?(t-lastSample)/1000:0;
    lastSample=dt?lastSample+dt*1000:t;
    if(fix.speed>=3){drive+=dt;rest=0;}
    else if(fix.speed>=0&&fix.speed<1){rest+=dt;if(rest>=1200)drive=0;}
    else rest=0;
    if(!fix.stamp){strcpy(village,"--");strcpy(report,"--");villageAt=0;return;}
    if(history&&cfg.on[2]&&t>=recordAt){
        if(count%16==0)flushTrack();
        if(!dirty||count%16){
            auto &p=history[count/16%64].p[count%16];
            p={(int32_t)lround(fix.lat*1e7),(int32_t)lround(fix.lon*1e7),(uint32_t)time(nullptr)};
            count++;dirty=true;
            if(!(count%4))flushTrack();
        }
        recordAt=t+15000;
    }
}

struct Slot {
    Tile tile{};
    lv_image_dsc_t img{};
    lv_obj_t *view{};
    int64_t used{};
};
static Slot slots[32];
static lv_obj_t *root,*base,*trail,*mark,*hud,*speed,*bearing,*driveBox,*progress,*address,*style,*zoom,*panel,*keyboard,*hint;
static lv_obj_t *fields[4];
static lv_timer_t *timer;
static int level=15,proposal=15;
static int64_t manual,stable,retry;
static bool follow=true;
static double centerX,centerY;
static std::string mapState;
static lv_obj_t *box(lv_obj_t *parent,int x,int y,int w,int h,uint32_t color=0x091827,int radius=12){
    auto o=lv_obj_create(parent);lv_obj_remove_style_all(o);
    lv_obj_set_pos(o,x,y);lv_obj_set_size(o,w,h);
    lv_obj_set_style_bg_color(o,lv_color_hex(color),0);
    lv_obj_set_style_bg_opa(o,255,0);lv_obj_set_style_radius(o,radius,0);
    lv_obj_remove_flag(o,LV_OBJ_FLAG_SCROLLABLE);return o;
}
static lv_obj_t *label(lv_obj_t *parent,int x,int y,const char *s,uint32_t color=0xf5faff){
    auto o=lv_label_create(parent);lv_obj_set_style_text_font(o,p4_font(),0);
    lv_obj_set_style_text_color(o,lv_color_hex(color),0);
    lv_label_set_text(o,s);lv_obj_set_pos(o,x,y);return o;
}
static lv_obj_t *button(lv_obj_t *parent,int x,int y,int w,const char *s,lv_event_cb_t cb,int num=0){
    auto b=box(parent,x,y,w,48,0x163047);
    lv_obj_set_style_bg_color(b,lv_color_hex(0x146ada),LV_STATE_PRESSED);
    auto l=label(b,0,0,s);lv_obj_center(l);
    lv_obj_add_event_cb(b,cb,LV_EVENT_CLICKED,(void*)(intptr_t)num);
    return l;
}
static void visible(lv_obj_t *o,bool show){
    if(show)lv_obj_remove_flag(o,LV_OBJ_FLAG_HIDDEN);else lv_obj_add_flag(o,LV_OBJ_FLAG_HIDDEN);
}
static void dismiss(){
    if(panel&&lv_obj_is_valid(panel))lv_obj_delete(panel);
    panel=nullptr;keyboard=nullptr;hint=nullptr;
}
static void settings();
static void edit(){
    dismiss();
    panel=box(root,0,0,1024,600);
    const char *names[]={"天地图 Key","上报服务根网址","访问令牌","设备编号"};
    char *values[]={cfg.key,cfg.url,cfg.token,cfg.device};
    int maxLen[]={64,191,159,48};
    for(int i=0;i<4;i++){
        label(panel,20,20+58*i,names[i]);
        auto a=fields[i]=lv_textarea_create(panel);
        lv_textarea_set_one_line(a,true);lv_obj_set_pos(a,204,8+58*i);lv_obj_set_size(a,788,50);
        lv_textarea_set_max_length(a,maxLen[i]);lv_textarea_set_password_mode(a,i==0||i==2);
        lv_textarea_set_text(a,values[i]);
        lv_obj_add_event_cb(a,[](lv_event_t *e){lv_keyboard_set_textarea(keyboard,(lv_obj_t*)lv_event_get_target(e));},LV_EVENT_CLICKED,nullptr);
    }
    hint=label(panel,20,250,"网址以 https:// 开头，不含 /api/batch",0x92bad9);
    button(panel,676,236,142,"取消",[](lv_event_t*){settings();});
    button(panel,838,236,150,"保存",[](lv_event_t*){
        auto prev=cfg;
        auto copy=[](auto &dst,int i){snprintf(dst,sizeof dst,"%s",lv_textarea_get_text(fields[i]));};
        copy(cfg.key,0);copy(cfg.url,1);copy(cfg.token,2);copy(cfg.device,3);
        auto len=strlen(cfg.url);while(len&&cfg.url[len-1]=='/')cfg.url[--len]=0;
        if(strspn(cfg.key,"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-")!=strlen(cfg.key)
            ||((*cfg.url||cfg.on[5])&&!configured(cfg))){
            cfg=prev;lv_label_set_text(hint,"检查密钥、HTTPS 网址、令牌和英文设备编号");return;
        }
        if(!save()){cfg=prev;lv_label_set_text(hint,notice);return;}
        retry=0;settings();
    });
    keyboard=lv_keyboard_create(panel);lv_obj_set_size(keyboard,1024,302);
    lv_obj_align(keyboard,LV_ALIGN_BOTTOM_MID,0,0);lv_keyboard_set_textarea(keyboard,fields[0]);
}
static void settings(){
    dismiss();
    panel=box(root,420,4,596,544);
    label(panel,24,20,"地图设置");
    button(panel,286,8,194,"接口设置",[](lv_event_t*){edit();});
    button(panel,496,8,76,"X",[](lv_event_t*){dismiss();});
    static const char *names[]={"手机 GPS","自动缩放","轨迹记录","显示轨迹","村界查询","位置上报","日间模式","设为默认位置"};
    for(int i=0;i<8;i++){
        label(panel,28,76+53*i,names[i]);
        auto sw=lv_switch_create(panel);lv_obj_set_size(sw,66,34);lv_obj_set_pos(sw,490,72+53*i);
        if(cfg.on[i])lv_obj_add_state(sw,LV_STATE_CHECKED);
        lv_obj_add_event_cb(sw,[](lv_event_t *e){
            int k=(intptr_t)lv_event_get_user_data(e);auto o=(lv_obj_t*)lv_event_get_target(e);
            bool on=lv_obj_has_state(o,LV_STATE_CHECKED);
            auto prev=cfg;
            if(k==7&&on&&!fix.stamp)notice="等待有效定位";
            else if(k==5&&on&&!configured(cfg))notice="请先填写上报服务、设备编号和令牌";
            else{
                cfg.on[k]=on;
                if(k==7&&on){cfg.lat=fix.lat;cfg.lon=fix.lon;}
                if(save()){
                    if(k==0){
                        accept=on;cruise_ble(on);
                        portENTER_CRITICAL(&diagnostics::guard);phone={};portEXIT_CRITICAL(&diagnostics::guard);
                        if(on)notice="手机连接 P4JK-GPS 后发送定位";
                    }
                    if(k==1)manual=0;
                    if(k==2&&!on)flushTrack();
                    if(k==4){villages=on;villageAt=0;strcpy(village,"--");}
                    if(k==5){reporting=on;reportAt=0;strcpy(report,"--");}
                }else cfg=prev;
            }
            if(cfg.on[k])lv_obj_add_state(o,LV_STATE_CHECKED);else lv_obj_remove_state(o,LV_STATE_CHECKED);
            lv_label_set_text(hint,notice);
        },LV_EVENT_VALUE_CHANGED,(void*)(intptr_t)i);
    }
    hint=label(panel,24,502,notice,0x45e4c6);
}
static void change(int z){
    level=std::clamp(z,1,cfg.style==2?14:18);
    retry=0;
}
static void drawTrail(lv_event_t *e){
    if(!cfg.on[3]||count<2)return;
    auto layer=lv_event_get_layer(e);
    lv_area_t area;lv_obj_get_coords(trail,&area);
    lv_draw_line_dsc_t d;lv_draw_line_dsc_init(&d);d.color=lv_color_hex(0x00c6ff);d.width=5;
    Point prev{};
    for(unsigned i=count>1024?count-1024:0;i<count;i++){
        auto p=history[i/16%64].p[i%16];
        int x=lround(px(p.lon/1e7,level)-centerX*world(level))+512+area.x1;
        int y=lround(py(p.lat/1e7,level)-centerY*world(level))+348+area.y1;
        d.p2.x=x;d.p2.y=y;
        if(prev.ts&&p.ts>=prev.ts&&p.ts-prev.ts<=60&&abs(x-d.p1.x)<1800&&abs(y-d.p1.y)<1800)
            lv_draw_line(layer,&d);
        prev=p;d.p1=d.p2;
    }
}
static bool submit(Job &j){
    if(!jobs||busy)return false;
    j.settings=cfg;j.fix=fix;
    busy=xQueueSend(jobs,&j,0)==pdTRUE;
    return busy;
}
static void result(){
    Job j{};
    if(!done||!xQueueReceive(done,&j,0))return;
    busy=false;
    if(j.kind==1){if(reporting&&fix.stamp&&!strcmp(cfg.url,j.settings.url))strcpy(report,j.result);return;}
    if(j.kind==2){
        if(villages&&fix.stamp&&fabs(j.fix.lat-fix.lat)+fabs(j.fix.lon-fix.lon)<.003)strcpy(village,j.result);
        else strcpy(village,"--");
        return;
    }
    if(!j.tile.pixels){retry=now()+6000;mapState="地图加载失败";return;}
    auto &s=*std::min_element(slots,slots+32,[](auto &a,auto &b){return a.used<b.used;});
    if(s.view&&lv_obj_is_valid(s.view))lv_obj_delete(s.view);
    if(s.tile.pixels){lv_image_cache_drop(&s.img);free(s.tile.pixels);}
    s={};s.tile=j.tile;s.used=now();
    auto &img=s.img;
    img.header.magic=LV_IMAGE_HEADER_MAGIC;img.header.cf=LV_COLOR_FORMAT_RGB565;
    img.header.w=256;img.header.h=256;img.header.stride=512;
    img.data_size=131072;img.data=(uint8_t*)s.tile.pixels;
    mapState.clear();
}

static void render(bool net){
    bool positioned=fix.stamp||cfg.on[7];
    if(follow&&positioned){
        centerX=px(fix.stamp?fix.lon:cfg.lon,0)/256.;
        centerY=py(fix.stamp?fix.lat:cfg.lat,0)/256.;
    }
    auto t=now();
    if(cfg.on[1]&&fix.speed>=0&&t>manual){
        int z=fix.speed<1?17:fix.speed<=30?16:fix.speed<=60?15:fix.speed<=90?14:13;
        if(z!=proposal){proposal=z;stable=t;}
        if(t-stable>=5000&&level!=std::min(z,cfg.style==2?14:18))change(z);
    }
    double w=world(level);
    int left=lround(centerX*w)-512,top=lround(centerY*w)-348;
    Job j{};int best=INT_MAX;
    for(auto &s:slots){
        if(!s.tile.pixels)continue;
        auto &a=s.tile;
        int x=a.x*256-left,y=a.y*256-top;
        bool show=positioned&&a.z==level&&a.style==cfg.style&&x> -256&&x<1024&&y> -256&&y<600;
        if(show){
            if(!s.view){s.view=lv_image_create(base);lv_image_set_src(s.view,&s.img);lv_obj_remove_flag(s.view,LV_OBJ_FLAG_CLICKABLE);}
            s.used=t;lv_obj_set_pos(s.view,x,y);
            lv_obj_set_style_image_recolor(s.view,lv_color_hex(0x051729),0);
            lv_obj_set_style_image_recolor_opa(s.view,cfg.on[6]?0:108,0);
        }
        if(s.view)visible(s.view,show);
    }
    if(positioned&&net&&!busy&&t>=retry&&*cfg.key){
        for(int x=std::max(0,left/256);x<(1<<level)&&x*256<left+1024;x++)
        for(int y=std::max(0,top/256);y<(1<<level)&&y*256<top+600;y++){
            bool have=false;
            for(auto &s:slots)if(s.tile.pixels&&s.tile.x==x&&s.tile.y==y&&s.tile.z==level&&s.tile.style==cfg.style)have=true;
            int d=abs(x*256-left-384)+abs(y*256-top-220);
            if(!have&&d<best){j.tile={x,y,level,cfg.style,nullptr};best=d;}
        }
        if(best<INT_MAX)submit(j);
    }
    visible(trail,positioned);lv_obj_invalidate(trail);
    visible(mark,fix.stamp);
    if(fix.stamp)lv_obj_set_pos(mark,lround(px(fix.lon,level))-left-12,lround(py(fix.lat,level))-top-12);
    lv_label_set_text_fmt(zoom,"Z%d",level);
    static const char *styles[]={"矢量","影像","地形"};
    lv_label_set_text(style,styles[cfg.style]);
    if(fix.speed<0)lv_label_set_text(speed,"--");else lv_label_set_text_fmt(speed,"%d",(int)lround(fix.speed));
    lv_obj_align(speed,LV_ALIGN_TOP_MID,0,6);
    static const char *dir[]={"北","东北","东","东南","南","西南","西","西北"};
    if(fix.course<0)lv_label_set_text(bearing,"--");
    else lv_label_set_text_fmt(bearing,"%s  %03d°",dir[int((fix.course+22.5)/45)%8],int(lround(fix.course))%360);
    lv_obj_center(bearing);
    const char *alert=drive>=14400?"请停车休息":drive>=13800?"尽快休息":drive>=10800?"注意休息":drive>=7200?"安排休息":drive>=3600?"已驾驶":"驾驶";
    if(fix.speed<0)lv_label_set_text(driveBox,"驾驶  --");
    else lv_label_set_text_fmt(driveBox,"%s  %02d:%02d",alert,drive/3600,drive/60%60);
    lv_obj_set_style_bg_color(progress,lv_color_hex(drive>=10800?0xff8956:0x42ecc5),0);
    lv_obj_set_width(progress,fix.speed<0?0:std::min(232,drive*232/14400));
    char pos[96]="--";
    if(fix.stamp)snprintf(pos,sizeof pos,"%.5f  %.5f",fix.lat,fix.lon);
    const char *status=!jobs?"后台启动失败":!positioned?"等待定位":!*cfg.key?"请设置天地图 Key":!net?"网络或时间未就绪":mapState.c_str();
    lv_label_set_text_fmt(address,"%s  %s  %s  %s",cfg.on[4]?village:"",pos,fix.stamp?"":positioned?"默认位置":"",status);
}
static void tick(lv_timer_t*){
    result();sample();
    auto t=now();
    wifi_ap_record_t info{};
    bool wifi=esp_wifi_sta_get_ap_info(&info)==ESP_OK;
    time_t utc=time(nullptr);
    bool synced=utc>1700000000;
    if(wifi&&!synced&&!esp_sntp_enabled()){
        esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
        esp_sntp_setservername(0,"ntp.aliyun.com");esp_sntp_init();
    }
    bool net=wifi&&synced;
    if(!busy&&fix.stamp){
        Job j{};
        if(reporting&&net&&t>=reportAt){
            j.kind=1;if(submit(j))reportAt=t+15000;
        }else if(villages&&t>=villageAt){
            j.kind=2;if(submit(j))villageAt=t+30000;
        }
    }
    if(!root||!lv_obj_is_valid(root))return;
    char clock[12]="--:--",signal[16]="--";
    if(synced){utc+=28800;struct tm local{};gmtime_r(&utc,&local);strftime(clock,sizeof clock,"%H:%M",&local);}
    if(wifi)snprintf(signal,sizeof signal,"%d",info.rssi);
    auto usage=[](uint32_t caps){
        auto total=heap_caps_get_total_size(caps);
        return total?int((total-heap_caps_get_free_size(caps))*100ULL/total):-1;
    };
    char mem[24]="--";int used=usage(MALLOC_CAP_SPIRAM);
    if(used>=0)snprintf(mem,sizeof mem,"%d%%",used);
    lv_label_set_text_fmt(hud,"%s   %s   %s    RAM %d%%    PSRAM %s    Wi-Fi %s    %s",
        clock,fromPhone?"手机 GPS":fix.stamp?"板载 GPS":"GPS --",
        history&&cfg.on[2]&&fix.stamp?(dirty&&*notice&&!strcmp(notice,"轨迹保存失败")?"记录失败":"记录中"):"记录 --",
        usage(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),mem,signal,reporting?(net?report:"上报 --"):"");
    render(net);
}
static void start(){
    load();villages=cfg.on[4];reporting=cfg.on[5]&&configured(cfg);
    diagnostics::tracking=true;diagnostics::start();
    if(!jobs){
        jobs=xQueueCreate(1,sizeof(Job));done=xQueueCreate(1,sizeof(Job));
        if(!jobs||!done||xTaskCreate(worker,"cruise_io",14336,nullptr,2,nullptr)!=pdPASS){
            if(jobs)vQueueDelete(jobs);
            if(done)vQueueDelete(done);
            jobs=done=nullptr;
        }
    }
    if(!timer)timer=lv_timer_create(tick,500,nullptr);
}
static void openMap(){
    start();follow=true;change(15);
    root=box(lv_screen_active(),0,0,1024,600,0x112739,0);
    lv_obj_add_event_cb(root,[](lv_event_t*){
        root=panel=keyboard=hint=nullptr;
        for(auto &s:slots)s.view=nullptr;
    },LV_EVENT_DELETE,nullptr);
    base=box(root,0,0,1024,600,0x142b3c,0);
    lv_obj_add_event_cb(base,[](lv_event_t*){
        lv_point_t v{};auto in=lv_indev_active();if(!in||(!fix.stamp&&!cfg.on[7]))return;
        lv_indev_get_vect(in,&v);if(!v.x&&!v.y)return;
        follow=false;centerX=std::clamp(centerX-v.x/world(level),0.,1.);
        centerY=std::clamp(centerY-v.y/world(level),0.,1.);
        render(false);
    },LV_EVENT_PRESSING,nullptr);
    trail=box(root,0,0,1024,600);
    lv_obj_set_style_bg_opa(trail,0,0);lv_obj_remove_flag(trail,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(trail,drawTrail,LV_EVENT_DRAW_MAIN,nullptr);
    mark=box(root,500,336,24,24,0x008aff,12);
    lv_obj_set_style_border_width(mark,3,0);lv_obj_set_style_border_color(mark,lv_color_white(),0);
    hud=label(box(root,0,0,1024,44,0x081627,0),14,8,"");
    auto card=box(root,18,60,126,100);
    speed=label(card,0,0,"--");lv_obj_set_style_text_font(speed,&lv_font_montserrat_44,0);
    lv_obj_align(label(card,0,0,"km/h",0x25ceff),LV_ALIGN_BOTTOM_MID,0,-7);
    bearing=label(box(root,18,168,126,46),0,0,"--",0x45ebca);
    auto driveCard=box(root,18,458,252,60);
    driveBox=label(driveCard,10,7,"");
    progress=box(box(driveCard,10,44,232,5,0x385369,2),0,0,0,5,0x42ecc5,2);
    address=label(box(root,18,528,764,48),12,10,"");
    button(root,924,60,86,"设置",[](lv_event_t*){settings();});
    for(int i:{1,-1})button(root,938,i==1?190:248,70,i==1?"+":"-",[](lv_event_t *e){
        change(level+(intptr_t)lv_event_get_user_data(e));manual=now()+30000;render(false);
    },i);
    zoom=label(box(root,938,306,70,44),12,8,"");
    button(root,924,362,86,"定位",[](lv_event_t*){follow=true;manual=0;});
    style=button(root,796,528,106,"矢量",[](lv_event_t*){
        cfg.style=(cfg.style+1)%3;change(level);save();render(false);
    });
    tick(nullptr);
}
static void closeMap(){
    if(!root)return;
    flushTrack();dismiss();
    if(lv_obj_is_valid(root))lv_obj_delete(root);
    root=nullptr;
    for(auto &s:slots)s.view=nullptr;
}
}
namespace esp_brookesia::apps {
class Cruise final:public systems::phone::App {
public:
    Cruise():App("Cruise",&remote_icon,true,false,false){}
    bool init() override {return true;}
    bool deinit() override {return close();}
    bool run() override {
        cruise::closeMap();cruise::openMap();
        auto exitLabel=cruise::button(cruise::root,916,528,94,"返回",[](lv_event_t *e){
            static_cast<Cruise*>(lv_obj_get_user_data((lv_obj_t*)lv_event_get_target(e)))->back();
        });
        lv_obj_set_user_data(lv_obj_get_parent(exitLabel),this);
        return true;
    }
    bool pause() override {return true;}
    bool resume() override {return true;}
    bool back() override {if(cruise::panel){cruise::dismiss();return true;}return notifyCoreClosed();}
    bool close() override {cruise::closeMap();return true;}
};
ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR(systems::base::App, Cruise, "Cruise", []()
{
    return std::make_shared<Cruise>();
})
}
