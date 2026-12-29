#include "map_download.hpp"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include <cstdio>
namespace v2::maps {
Download::~Download()
{
    if (handle) esp_http_client_cleanup(static_cast<esp_http_client_handle_t>(handle));
}
esp_err_t Download::get(const Tile &t,bool labels,const char *key,uint8_t *out,
                        size_t capacity,size_t &size,const std::atomic<bool> &cancel)
{
    size=0;
    char url[384];
    const char *layer=labels?"cva":"vec";
    int length=snprintf(url,sizeof url,"https://t0.tianditu.gov.cn/%s_w/wmts?SERVICE=WMTS&REQUEST=GetTile"
        "&VERSION=1.0.0&LAYER=%s&STYLE=default&TILEMATRIXSET=w&FORMAT=tiles"
        "&TILEMATRIX=%d&TILEROW=%d&TILECOL=%d&tk=%s",layer,layer,zoom,t.y,t.x,key);
    if (length<0 || size_t(length)>=sizeof url) return ESP_ERR_INVALID_SIZE;
    auto h=static_cast<esp_http_client_handle_t>(handle);
    if (!h) {
        esp_http_client_config_t cfg{};
        cfg.url=url;
        cfg.crt_bundle_attach=esp_crt_bundle_attach;
        cfg.timeout_ms=3500;
        cfg.disable_auto_redirect=true;
        cfg.buffer_size=4096;
        handle=h=esp_http_client_init(&cfg);
        if (!h) return ESP_ERR_NO_MEM;
    } else {
        const auto e=esp_http_client_set_url(h,url);
        if (e) return e;
    }
    auto fail=[h](esp_err_t e){ esp_http_client_close(h); return e; };
    const auto deadline=esp_timer_get_time()+10000000;
    auto e=esp_http_client_open(h,0);
    if (e) return fail(e);
    int64_t len=esp_http_client_fetch_headers(h);
    int status=esp_http_client_get_status_code(h);
    if (status && status!=200) return fail(0x50000+status);
    if (len<0 || status!=200) return fail(ESP_ERR_INVALID_RESPONSE);
    if (len>int64_t(capacity)) return fail(ESP_ERR_INVALID_SIZE);
    while (size<capacity) {
        if (cancel) return fail(ESP_ERR_INVALID_STATE);
        if (esp_timer_get_time()>deadline) return fail(ESP_ERR_TIMEOUT);
        int n=esp_http_client_read(h,reinterpret_cast<char *>(out+size),int(capacity-size>4096?4096:capacity-size));
        if (n<0) return fail(ESP_ERR_TIMEOUT);
        if (!n) break;
        size+=n;
        if (len && size==size_t(len)) break;
    }
    if (!size || !esp_http_client_is_complete_data_received(h))
        return fail(size==capacity?ESP_ERR_INVALID_SIZE:ESP_ERR_INVALID_RESPONSE);
    return ESP_OK;
}
}
