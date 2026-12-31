#include "track.hpp"
#include "SensorManager.hpp"
#include "v2_wifi.hpp"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include <cmath>
#include <cstdlib>
#include <cstdarg>
#include <sys/stat.h>
#include <ctime>
namespace v2::track {
namespace {
struct Packet {
    char body[8192],reply[640];
    unsigned used{},got{};
    bool bad{};
    void add(const char *fmt,...) {
        if (bad) return;
        va_list v;
        va_start(v,fmt);
        int n=vsnprintf(body+used,sizeof(body)-used,fmt,v);
        va_end(v);
        if (n<0 || unsigned(n)>=sizeof(body)-used) bad=true;
        else used+=n;
    }
    void value(const char *key,double x,bool valid,double low,double high) {
        add(",\"%s\":",key);
        if (valid && std::isfinite(x) && x>=low && x<=high) add("%.4f",x);
        else add("null");
    }
    void fix(const Point &p) {
        add("\"time_ms\":%lld,\"lat\":%.7f,\"lon\":%.7f",(long long)p.utc,p.lat/1e7,p.lon/1e7);
        value("gps_altitude_m",p.alt,p.valid&sensors::Altitude,-20000,100000);
        value("speed_mps",p.speed,p.valid&sensors::Speed,0,100);
        value("bearing_deg",p.course,p.valid&sensors::Course,0,359.9999);
        value("pressure_pa",p.pressure,p.valid&sensors::Pascals,1000,130000);
        value("satellites",p.sats,p.valid&sensors::Satellites,0,255);
    }
};
struct Audit {
    Cursor cursor;
    Block *block;
    unsigned pos;
    char mask[batch+1];
    bool probed;
    int64_t due;
} audit{};
esp_http_client_handle_t client{};
int64_t backoff{},config_at{},idle{};
uint32_t epoch{};
bool connected{};
unsigned retry_ms=5000;
esp_err_t transfer_error=ESP_FAIL;
void metric(const char *name,unsigned count,esp_err_t result=ESP_OK) {
    trace::point({"track","sync",name},esp_timer_get_time(),0,result,int(count));
}
struct Transfer {
    wifi::Demand lease;
    bool held=wifi::hold_online(lease);
    ~Transfer() { if (held) wifi::release(lease); }
};
void close_client() {
    if (client) esp_http_client_cleanup(client);
    client=nullptr;
}
void reset() {
    heap_caps_free(audit.block);
    audit={};
    busy=false;
}
// Deliberately limited to three printable string fields. Never log the input.
bool parse(char *p,Config &c)
{
    auto skip=[&] {p+=strspn(p," \r\n\t");};
    auto consume=[&](char x){skip();if (*p!=x) return false;++p;return true;};
    auto string=[&](char *dst,size_t size){
        if (!consume('"')) return false;
        size_t n=0;
        while (*p && *p!='"') {
            if (*p=='\\' && p[1]=='/') ++p;
            if (*p<'!' || *p>'~' || *p=='\\' || n+1>=size) return false;
            dst[n++]=*p++;
        }
        dst[n]=0;
        return n && consume('"');
    };
    if (!consume('{')) return false;
    for (int i=0;i<3;i++) {
        char key[16];
        if ((i && !consume(',')) || !string(key,sizeof key) || !consume(':')) return false;
        if (!strcmp(key,"url")) { if (!string(c.url,sizeof c.url)) return false; }
        else if (!strcmp(key,"device_id")) { if (!string(c.device,sizeof c.device)) return false; }
        else if (!strcmp(key,"token")) { if (!string(c.token,sizeof c.token)) return false; }
        else return false;
    }
    if (!consume('}')) return false;
    skip();
    size_t n=strlen(c.url);
    while (n && c.url[n-1]=='/') c.url[--n]=0;
    return !*p && *c.device && *c.token && n>8 && !strncmp(c.url,"https://",8) &&
        c.url[8]!='/' && !strpbrk(c.url,"?#@") &&
        !c.device[strspn(c.device,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")];
}
void load(State &s)
{
    Access lock(storage::Owner::Config);
    if (!lock.ok) return;
    trace::Scope op({"track","config","trk_config"});
    close_client(); reset(); online=false; configured=false;
    s.credentials={}; s.follow=0; s.contact=0;
    mkdir(CONFIG_BSP_SD_MOUNT_POINT "/config",0755);
    epoch=storage::font_epoch();
    reload=false;
    FILE *f=fopen(config,"rb");
    if (!f) { op.result=ESP_ERR_NOT_FOUND;return; }
    char raw[1537];
    size_t n=fread(raw,1,sizeof(raw)-1,f);
    bool ok=n<sizeof(raw)-1 && !ferror(f) && !memchr(raw,0,n);
    fclose(f);
    raw[n]=0;
    char *p=raw;
    if (n>=3 && !memcmp(p,"\xef\xbb\xbf",3)) p+=3;
    configured=ok && parse(p,s.credentials);
    if (!configured) {s.credentials={};op.result=ESP_ERR_INVALID_ARG;}
    else sync_now=true;
}
esp_err_t receive(esp_http_client_event_t *e)
{
    if (e->event_id==HTTP_EVENT_ON_DATA) {
        auto &a=*static_cast<Packet *>(e->user_data);
        if (e->data_len<0 || e->data_len>=int(sizeof(a.reply)-a.got)) a.bad=true;
        else { memcpy(a.reply+a.got,e->data,e->data_len); a.got+=e->data_len; }
    }
    return ESP_OK;
}
bool post(State &s,Packet &a,const char *endpoint)
{
    if (a.bad) {transfer_error=ESP_ERR_INVALID_SIZE;return false;}
    char url[560],auth[532];
    snprintf(url,sizeof url,"%s/api/%s",s.credentials.url,endpoint);
    snprintf(auth,sizeof auth,"Bearer %s",s.credentials.token);
    if (!client) {
        esp_http_client_config_t cfg{};
        cfg.url=url; cfg.timeout_ms=4500; cfg.disable_auto_redirect=true;
        cfg.crt_bundle_attach=esp_crt_bundle_attach;
        cfg.event_handler=receive; cfg.keep_alive_enable=true; cfg.buffer_size_tx=1536;
        cfg.user_data=&a;
        client=esp_http_client_init(&cfg);
    }
    esp_err_t transport=ESP_OK;
    if (!client || esp_http_client_set_url(client,url) || esp_http_client_set_user_data(client,&a) ||
        esp_http_client_set_method(client,HTTP_METHOD_POST) ||
        esp_http_client_set_header(client,"Authorization",auth) ||
        esp_http_client_set_header(client,"Content-Type","application/json") ||
        esp_http_client_set_header(client,"X-P4-Ack","1") ||
        esp_http_client_set_post_field(client,a.body,a.used) || (transport=esp_http_client_perform(client)) != ESP_OK ||
        esp_http_client_get_status_code(client)!=200 || a.bad || !a.got) {
        const int status=client?esp_http_client_get_status_code(client):0;
        transfer_error=!client?ESP_ERR_NO_MEM:transport!=ESP_OK?transport:
            status>=400 && status<=599?status:ESP_ERR_INVALID_RESPONSE;
        if (status==409) {
            trace::Scope conflict({"track","upload","trk_conflict"}); conflict.result=ESP_ERR_INVALID_STATE;
        }
        close_client(); return false;
    }
    a.reply[a.got]=0;
    esp_http_client_set_post_field(client,nullptr,0);
    esp_http_client_set_user_data(client,nullptr);
    idle=ms()+12000;
    return true;
}
void identity(Packet &a,const State &s,uint64_t session)
{
    a.add("{\"device_id\":\"%s\",\"dataset_id\":\"p4_%016llx\"",s.credentials.device,(unsigned long long)session);
}
bool send(State &s,Packet &a,const Point *points,unsigned n,uint64_t session,int64_t start,bool repair)
{
    auto op=trace::begin({"track","upload",repair?"trk_repair":"trk_post"});
    identity(a,s,session);
    a.add(",\"trips\":[");
    if (n) a.add("{\"id\":\"drive\",\"started_ms\":%lld,\"revision\":1,\"ended_ms\":null,\"end_reason\":null}",(long long)start);
    a.add("],\"points\":[");
    for (unsigned i=0;i<n;i++) {
        auto &p=points[i];
        a.add("%s{\"id\":%u,\"trip_id\":\"drive\",\"elapsed_ms\":%u,\"accuracy_m\":null,"
              "\"vertical_accuracy_m\":null,\"segment_start\":%d,",i?",":"",unsigned(p.id),unsigned(p.elapsed),p.cut);
        a.fix(p); a.add("}");
    }
    a.add("]");
    Point current{};
    if (!repair && (flags&Record) && ms()<s.follow && latest_fix(current) &&
        llabs(int64_t(time(nullptr))*1000-current.utc)<10000) {
        a.add(",\"live\":{");a.fix(current);a.add("}");
    }
    a.add("}");
    bool ok=post(s,a,"batch");
    if (ok) {
        a.used=0;
        a.add("ACK %s p4_%016llx ",s.credentials.device,(unsigned long long)session);
        for (unsigned i=0;i<n;i++) a.add("%s%u",i?",":"",unsigned(points[i].id));
        a.add(n?" drive:1 ":"- - ");
        char *endptr=nullptr;
        if (a.used>=a.got || memcmp(a.reply,a.body,a.used)) ok=false;
        else {
            long follow=strtol(a.reply+a.used,&endptr,10);
            ok=endptr==a.reply+a.got && follow>=0 && follow<=10000;
            if (ok) {
                const auto now=ms();
                if (follow && now>=s.follow) s.contact=now;
                s.follow=now+follow; last=uint32_t(time(nullptr));
            }
        }
    }
    trace::finish(op,ok?ESP_OK:transfer_error,n);
    return ok;
}
bool reconcile(State &s,Packet &a)
{
    auto &b=*audit.block;
    if (!audit.probed) {
        auto r=next(audit.cursor,b);
        if (r==Read::End) {
            trace::point({"track","sync",gap?"trk_sync_fail":"trk_sync"},esp_timer_get_time(),0,
                         gap?ESP_ERR_INVALID_CRC:ESP_OK,int(checked));
            manual_sync=false; reset();retry_ms=5000;audit.due=ms()+86400000;
            return true;
        }
        if (r==Read::Bad) gap=true;
        if (r!=Read::Ok) return true;
        auto &h=b.h;
        trace::Scope op({"track","sync","trk_check"});
        identity(a,s,h.session);
        a.add(",\"first\":%u,\"count\":%u}",unsigned(h.first),unsigned(h.count));
        bool ok=post(s,a,"reconcile");
        char prefix[160];
        int k=snprintf(prefix,sizeof prefix,"GAPS %s p4_%016llx %u ",s.credentials.device,
                       (unsigned long long)h.session,unsigned(h.first));
        if (!ok || a.got!=unsigned(k)+h.count || memcmp(prefix,a.reply,k) ||
            strspn(a.reply+k,"01")!=h.count) {
            --audit.cursor.index;
            op.result=transfer_error; return false;
        }
        memcpy(audit.mask,a.reply+k,h.count+1);
        audit.probed=true; audit.pos=0; checked+=h.count;
        for (unsigned i=0;i<h.count;i++) if (audit.mask[i]=='1') ++missing;
        metric("trk_checked",checked.load());
        metric("trk_missing",missing.load()-repaired.load());
        return true;
    }
    Point pending[chunk];
    unsigned i=audit.pos,n=0;
    while (i<b.h.count && n<chunk) {
        if (audit.mask[i]=='1') pending[n++]=b.rows[i];
        ++i;
    }
    if (n && !send(s,a,pending,n,b.h.session,b.h.start,true)) return false;
    audit.pos=i; repaired+=n;
    if (n) metric("trk_missing",missing.load()-repaired.load());
    if (i==b.h.count) audit.probed=false;
    return true;
}
}
void network(State &s,bool ending)
{
    const auto now=ms();
    if (ending) { reset(); close_client(); connected=false; online=false; s.credentials={}; return; }
    if (now>=config_at && (reload || epoch!=storage::font_epoch())) {
        config_at=now+3000; load(s);
    }
    static bool sleeping=false;
    const bool stopped=paused.load();
    if (stopped) s.follow=0;
    if (!stopped && sleeping) {
        sleeping=false; s.contact=0; backoff=0; sync_now=true;
    }
    live=now<s.follow;
    // RAM backlog is separate from TF blocks whose server state is not known yet.
    const unsigned first=s.sent<s.out.load()?s.out.load():s.sent;
    const unsigned pending=s.in.load()-first+s.tail_n;
    static unsigned reported=~0u;
    static int64_t report_at=0;
    if (pending!=reported || now>=report_at) {
        metric("trk_pending",pending);
        reported=pending;report_at=now+30000;
    }
    if (!configured || !(flags&Upload) || !wifi::view(0).ip[0]) {
        if (connected || client || audit.block) { close_client(); reset(); s.tail_n=0; }
        online=false; connected=false; live=false; s.follow=0;
        return;
    }
    if (stopped && !sleeping) { sleeping=true; s.contact=0; }
    if (stopped && !pending && !manual_sync) {
        if (busy) { reset(); sync_now=true; }
        if (client) close_client();
        online=false;
        return;
    }
    if (!connected) {
        connected=true; sync_now=true; s.contact=0; backoff=0; retry_ms=5000;
        metric("trk_online",pending);
    }
    if (idle && now>idle) close_client();
    if (now<backoff) return;
    // Live updates take priority; resume a fresh pass after tracking ends.
    if (live && busy) {
        reset();
        sync_now=true;
    }
    if ((!stopped || manual_sync) && !busy && (sync_now || now>=audit.due) && !interacting && !live) {
        audit.block=alloc<Block>();
        if (audit.block) {
            sync_now=false; busy=true;gap=false; checked=missing=repaired=0;
            metric("trk_checked",0);
            metric("trk_missing",0);
        } else {
            metric("trk_alloc",0,ESP_ERR_NO_MEM);
            audit.due=now+5000;sync_now=false;manual_sync=false;
        }
    }
    bool regular=(!stopped || pending) && now>=s.contact;
    if (!regular && (!busy || interacting || live || (!stopped && s.contact-now<500))) return;
    Transfer transfer;
    if (!transfer.held) { close_client(); reset(); connected=false;online=false; return; }
    auto *a=alloc<Packet>();
    if (!a) {
        metric("trk_alloc",0,ESP_ERR_NO_MEM);
        close_client();reset();sync_now=true;backoff=now+5000;return;
    }
    transfer_error=ESP_ERR_INVALID_RESPONSE;
    bool ok;
    if (regular) {
        if (s.sent<s.out) s.sent=s.out;
        unsigned n=s.in-s.sent;
        if (n>chunk) n=chunk;
        const unsigned at=s.sent%capacity;
        if (at+n>capacity) n=capacity-at;
        s.contact=now+(live?2000:5000);
        if (s.tail_n) {
            ok=send(s,*a,s.tail,s.tail_n,s.session,s.start,false);
            if (ok) s.tail_n=0;
        } else {
            ok=send(s,*a,n?s.points+at:nullptr,n,s.session,n?s.start:0,false);
            if (ok) s.sent+=n;
        }
        // Drain accumulated points without waiting a full heartbeat per packet.
        if (ok && s.sent<s.in.load() && s.contact>ms()+150) s.contact=ms()+150;
    } else ok=reconcile(s,*a);
    heap_caps_free(a);
    if (!ok) {
        close_client();online=false;
        metric("trk_retry",retry_ms/1000,transfer_error);
        backoff=ms()+retry_ms;
        retry_ms=retry_ms>=30000?60000:retry_ms>=20000?30000:retry_ms*2;
        reset();sync_now=true;
    } else if (regular) {
        online=true;
        if (!busy) retry_ms=5000;
    }
}
}
