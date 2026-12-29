#include "map_download.hpp"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "v2_trace.hpp"
#include <cstdio>
namespace v2::maps {
namespace {
struct OpenTiming {
    trace::Operation stage;
    uint32_t parent;
};
// Synchronous client callback; the context is detached before open returns to the caller.
esp_err_t connected(esp_http_client_event_t *e)
{
    if (e->event_id==HTTP_EVENT_ON_CONNECTED && e->user_data) {
        auto &t=*static_cast<OpenTiming *>(e->user_data);
        trace::finish(t.stage,ESP_OK);
        t.stage=trace::begin({"map","https","net_send"},t.parent);
    }
    return ESP_OK;
}
void diagnostic(uint32_t parent,const char *action,int value)
{
    trace::Scope event({"map","https",action},parent);
    event.result=value;
}

// The DMA heap overlaps internal RAM. Enforce each floor independently.
bool memory_ready(uint32_t parent)
{
    constexpr unsigned ram=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
    constexpr unsigned dma=MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA|MALLOC_CAP_8BIT;
    bool ok=true;
    auto check=[&](const char *name,size_t bytes,size_t minimum) {
        if (bytes>=minimum) return;
        // Nonzero even when no bytes are available. PC decodes only these actions.
        diagnostic(parent,name,-1-int(bytes));
        ok=false;
    };
    check("net_ram",heap_caps_get_free_size(ram),64*1024);
    check("net_ram_block",heap_caps_get_largest_free_block(ram),32*1024);
    check("net_dma",heap_caps_get_free_size(dma),48*1024);
    check("net_dma_block",heap_caps_get_largest_free_block(dma),32*1024);
    return ok;
}

bool transport_failure(esp_http_client_handle_t h,uint32_t parent)
{
    // Reading TLS details clears the shared transport error, including errno.
    const int socket_error=esp_http_client_get_errno(h);
    int tls=0,flags=0;
    const auto error=esp_http_client_get_and_clear_last_tls_error(h,&tls,&flags);
    if (socket_error>0) diagnostic(parent,"net_errno",socket_error);
    if (error) diagnostic(parent,"net_transport",error);
    if (tls) diagnostic(parent,"net_tls",tls);
    if (flags) diagnostic(parent,"net_cert",flags);
    return !flags && error!=ESP_ERR_NO_MEM;
}
}
Download::~Download() { close(); }
void Download::close()
{
    if (handle) esp_http_client_cleanup(static_cast<esp_http_client_handle_t>(handle));
    handle=nullptr;
}
esp_err_t Download::get(const Tile &t,bool labels,Style style,const char *key,uint8_t *out,
                        size_t capacity,size_t &size,const std::atomic<bool> &cancel,const std::atomic<bool> &obsolete,std::atomic<int> &opening,uint32_t parent)
{
    size=0;
    char url[384];
    const char *layer=maps::layer(style,labels);
    int length=snprintf(url,sizeof url,"https://t0.tianditu.gov.cn/%s_w/wmts?SERVICE=WMTS&REQUEST=GetTile"
        "&VERSION=1.0.0&LAYER=%s&STYLE=default&TILEMATRIXSET=w&FORMAT=tiles"
        "&TILEMATRIX=%d&TILEROW=%d&TILECOL=%d&tk=%s",layer,layer,t.z,t.y,t.x,key);
    if (length<0 || size_t(length)>=sizeof url) return ESP_ERR_INVALID_SIZE;
    auto h=static_cast<esp_http_client_handle_t>(handle);
    auto reset=[&]() {
        if (h) esp_http_client_cleanup(h);
        handle=h=nullptr;
    };
    for (int attempt=0;attempt<3;++attempt) {
        if (attempt) {
            // Let a stale socket drain, without blocking the LVGL task.
            for (int i=0;i<attempt*5 && !cancel;++i) vTaskDelay(pdMS_TO_TICKS(50));
        }
        if (cancel) { reset(); return ESP_ERR_INVALID_STATE; }
        if (!memory_ready(parent)) {
            const bool retained=h!=nullptr;
            reset();
            if (!retained || !memory_ready(parent)) return ESP_ERR_NO_MEM;
        }
        const bool reused=h!=nullptr;
        trace::Operation connect{};
        if (!reused) {
            const char *name=attempt==0?"net_connect":attempt==1?"net_retry1":"net_retry2";
            connect=trace::begin({"map","https",name},parent);
            esp_http_client_config_t cfg{};
            cfg.url=url;
            cfg.event_handler=connected;
            cfg.crt_bundle_attach=esp_crt_bundle_attach;
            cfg.timeout_ms=10000;
            cfg.disable_auto_redirect=true;
            cfg.buffer_size=4096;
            handle=h=esp_http_client_init(&cfg);
            if (!h) { trace::finish(connect,ESP_ERR_NO_MEM); return ESP_ERR_NO_MEM; }
        } else {
            const auto e=esp_http_client_set_url(h,url);
            if (e) { diagnostic(parent,"net_url",e); reset(); return e; }
        }
        const auto root=reused?parent:connect.id;
        OpenTiming timing{trace::begin({"map","https",reused?"net_warm_open":"net_handshake"},root),root};
        esp_http_client_set_user_data(h,&timing);
        if (!reused) ++opening;
        const auto e=esp_http_client_open(h,0);
        if (!reused) --opening;
        esp_http_client_set_user_data(h,nullptr);
        trace::finish(timing.stage,e);
        if (!e) {
            if (!reused) trace::finish(connect,ESP_OK);
            else { trace::Scope hit({"map","https","net_keep"},parent); }
            break;
        }
        const auto id=reused?parent:connect.id;
        if (reused) diagnostic(id,"net_reuse",e);
        const bool retryable=transport_failure(h,id);
        reset();
        if (!reused) trace::finish(connect,e);
        if (obsolete || !retryable || attempt==2 || (e!=ESP_ERR_HTTP_CONNECT &&
            e!=ESP_ERR_HTTP_WRITE_DATA && e!=ESP_ERR_TIMEOUT)) return e;
    }
    auto fail=[&](esp_err_t e,const char *stage) {
        diagnostic(parent,stage,e);
        if (e==ESP_ERR_TIMEOUT || e==ESP_ERR_INVALID_RESPONSE) transport_failure(h,parent);
        reset();
        return e;
    };
    if (cancel) { reset(); return ESP_ERR_INVALID_STATE; }
    auto headers=trace::begin({"map","https","net_wait_headers"},parent);
    int64_t len=esp_http_client_fetch_headers(h);
    trace::finish(headers,len<0?ESP_ERR_INVALID_RESPONSE:ESP_OK);
    int status=esp_http_client_get_status_code(h);
    if (len<0 || !status) return fail(ESP_ERR_INVALID_RESPONSE,"net_headers");
    if (status!=200) return fail(0x50000+status,"net_status");
    if (len>int64_t(capacity)) return fail(ESP_ERR_INVALID_SIZE,"net_headers");
    const auto deadline=esp_timer_get_time()+10000000;
    while (size<capacity) {
        if (cancel) { reset(); return ESP_ERR_INVALID_STATE; }
        if (esp_timer_get_time()>deadline) return fail(ESP_ERR_TIMEOUT,"net_read");
        int n=esp_http_client_read(h,reinterpret_cast<char *>(out+size),int(capacity-size>4096?4096:capacity-size));
        if (n<0) return fail(n==-ESP_ERR_HTTP_EAGAIN?ESP_ERR_TIMEOUT:ESP_ERR_INVALID_RESPONSE,"net_read");
        if (!n) break;
        size+=n;
        if (len && size==size_t(len)) break;
    }
    if (!size || !esp_http_client_is_complete_data_received(h))
        return fail(size==capacity?ESP_ERR_INVALID_SIZE:ESP_ERR_INVALID_RESPONSE,"net_read");
    if (!esp_http_client_is_persistent_connection(h)) {
        trace::Scope stop({"map","https","net_peer_close"},parent);
        reset();
    }
    return ESP_OK;
}
}
