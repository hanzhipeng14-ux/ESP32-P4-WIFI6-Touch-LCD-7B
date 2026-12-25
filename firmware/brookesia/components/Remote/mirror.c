#include "input.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "driver/jpeg_encode.h"
#include "lvgl.h"

extern const char html[] asm("_binary_remote_html_start");
static httpd_handle_t server;
static atomic_bool enabled,paired,starting;
static atomic_bool want=1; // 远程控制默认开启；15 分钟无连接或手动停止后置为关闭
static uint32_t tryAt;
#define IDLE_TIMEOUT_MS (15U*60U*1000U)
static atomic_uint last;
static atomic_bool timedOut;
static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time()/1000); }
static uint8_t *in,*out;
static size_t ni,no;
static const char pin[]="0000";
static char token[33];
static SemaphoreHandle_t ready,gate;
static bool request;
static uint8_t *pixels;
static atomic_int failures;
static _Atomic(const char *) state="已关闭";
#define RAW (1024*600*2)
#define JPEG_LIMIT (512*1024)

static bool address(esp_netif_ip_info_t *ip)
{
    esp_netif_t *net=esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    return net && esp_netif_get_ip_info(net,ip)==ESP_OK && ip->ip.addr;
}

void mirror_info(char *out,size_t size)
{
    esp_netif_ip_info_t ip;
    if (!enabled) {
        const char *s=starting?"请稍候...":atomic_load(&state);
        if (timedOut && !starting) s="15 分钟无连接，已断开";
        else if (want && !starting && !strcmp(s,"已关闭")) s="等待无线网络";
        snprintf(out,size,"%s",s);
    }
    else if (failures>=5) snprintf(out,size,"已锁定，请关闭后重新开启");
    else if (!address(&ip)) snprintf(out,size,"请先在设置中连接无线网络");
    else snprintf(out,size,"http://" IPSTR ":8091/\n%s%s",IP2STR(&ip.ip),
        paired?"已配对，停止即可断开":"配对码   ",paired?"":pin);
}

// LVGL and all screenshots stay on the display thread. The HTTP task owns the buffers.
void mirror_tick(void)
{
    if (!enabled) {
        // 远程控制默认开启：网络就绪后自动启动，等待手机连接。
        if (want && !starting && now_ms()-tryAt>=2000U) {
            esp_netif_ip_info_t ip;
            tryAt=now_ms();
            if (address(&ip)) { printf("[REMOTE] auto start\n"); mirror_toggle(); }
        }
        return;
    }
    if (now_ms()-last>IDLE_TIMEOUT_MS) {
        printf("[REMOTE] idle timeout, stop\n");
        timedOut=true;
        want=false;
        mirror_toggle();
        return;
    }
    if (!xSemaphoreTake(gate,0)) return;
    if (request) {
        request=false;
        lv_draw_buf_t b={0};
        if (lv_draw_buf_init(&b,1024,600,LV_COLOR_FORMAT_RGB565,2048,pixels,RAW)==LV_RESULT_OK) {
            lv_draw_buf_set_flag(&b,LV_IMAGE_FLAGS_MODIFIABLE);
            if (lv_snapshot_take_to_draw_buf(lv_screen_active(),LV_COLOR_FORMAT_RGB565,&b)==LV_RESULT_OK &&
                b.header.w==1024 && b.header.h==600 && b.header.stride==2048) xSemaphoreGive(ready);
        }
    }
    xSemaphoreGive(gate);
}

static esp_err_t frame(httpd_req_t *r)
{
    jpeg_encoder_handle_t enc=NULL;
    jpeg_encode_engine_cfg_t engine={.timeout_ms=200};
    jpeg_encode_cfg_t cfg={.height=600,.width=1024,.src_type=JPEG_ENCODE_IN_FORMAT_RGB565,
        .sub_sample=JPEG_DOWN_SAMPLING_YUV422,.image_quality=65};
    jpeg_encode_memory_alloc_cfg_t alloc={.buffer_direction=JPEG_ENC_ALLOC_INPUT_BUFFER};
    if (!in) in=jpeg_alloc_encoder_mem(RAW,&alloc,&ni);
    alloc.buffer_direction=JPEG_ENC_ALLOC_OUTPUT_BUFFER;
    if (!out) out=jpeg_alloc_encoder_mem(JPEG_LIMIT,&alloc,&no);
    uint32_t len=0;
    if (in && out && jpeg_new_encoder_engine(&engine,&enc)==ESP_OK) {
        xSemaphoreTake(gate,portMAX_DELAY);
        xSemaphoreTake(ready,0);
        pixels=in; request=true;
        xSemaphoreGive(gate);
        bool ok=xSemaphoreTake(ready,pdMS_TO_TICKS(450));
        xSemaphoreTake(gate,portMAX_DELAY);
        request=false; pixels=NULL;
        xSemaphoreGive(gate);
        if (ok && jpeg_encoder_process(enc,&cfg,in,RAW,out,no,&len)!=ESP_OK) len=0;
        jpeg_del_encoder_engine(enc);
    }
    esp_err_t result;
    if (len && enabled) {
        httpd_resp_set_type(r,"image/jpeg");
        result=httpd_resp_send(r,(char *)out,len);
    } else result=httpd_resp_send_err(r,HTTPD_500_INTERNAL_SERVER_ERROR,"Frame unavailable");
    return result;
}

#include "tf_manager.inc"

static esp_err_t serve(httpd_req_t *r)
{
    httpd_resp_set_hdr(r,"Cache-Control","no-store");
    httpd_resp_set_hdr(r,"X-Frame-Options","DENY");
    if (!enabled) return ESP_FAIL;
    if (r->method==HTTP_GET) {
        httpd_resp_set_type(r,"text/html; charset=utf-8");
        return httpd_resp_sendstr(r,html);
    }
    char key[40],msg[98]={0};
    if (httpd_req_get_hdr_value_str(r,"X-P4",key,sizeof(key))!=ESP_OK ||
        !r->content_len || r->content_len>=sizeof(msg)) return ESP_FAIL;
    size_t got=0;
    while (got<r->content_len) {
        int n=httpd_req_recv(r,msg+got,r->content_len-got);
        if (n<=0) return ESP_FAIL;
        got+=n;
    }
    if (!paired && !strcmp(msg,"pair") && failures<5) {
        if (!strcmp(key,pin)) {
            uint8_t buf[16]; esp_fill_random(buf,sizeof(buf));
            for(int i=0;i<16;i++) snprintf(token+i*2,3,"%02x",buf[i]);
            last=now_ms(); paired=true;
            return httpd_resp_sendstr(r,token);
        }
        failures++;
    }
    if (!enabled || !paired || strcmp(key,token)) return httpd_resp_send_err(r,HTTPD_403_FORBIDDEN,"Pair again");
    last=now_ms();
    if (!strcmp(msg,"frame")) return frame(r);
    int x,y,d;
    if (msg[0]=='T') {
        if (!post_text(msg+1)) return ESP_FAIL;
    }
    else if (sscanf(msg,"P%d,%d,%d",&x,&y,&d)==3 && x>=0 && x<1024 && y>=0 && y<600 && (d==0 || d==1))
        post_touch(x,y,d);
    else return ESP_FAIL;
    return httpd_resp_sendstr(r,"ok");
}

static void change(void *arg)
{
    if (server) {
        httpd_stop(server); server=NULL;
        free(in); free(out); in=out=NULL;
        paired=false; input_release(); state="已关闭";
    } else {
        if (!gate) gate=xSemaphoreCreateMutex();
        if (!ready) ready=xSemaphoreCreateBinary();
        httpd_config_t cfg=HTTPD_DEFAULT_CONFIG();
        cfg.server_port=8091; cfg.ctrl_port=32791; cfg.stack_size=12288;
        cfg.lru_purge_enable=true; cfg.recv_wait_timeout=8; cfg.send_wait_timeout=8;
        httpd_uri_t home={.uri="/",.method=HTTP_GET,.handler=serve};
        httpd_uri_t api={.uri="/control",.method=HTTP_POST,.handler=serve};
        httpd_uri_t files={.uri="/tf",.method=HTTP_POST,.handler=tf_serve};
        if (gate && ready && httpd_start(&server,&cfg)==ESP_OK &&
            httpd_register_uri_handler(server,&home)==ESP_OK && httpd_register_uri_handler(server,&api)==ESP_OK &&
            httpd_register_uri_handler(server,&files)==ESP_OK) {
            failures=0; paired=false; last=now_ms(); enabled=true;
        } else {
            if (server) httpd_stop(server);
            server=NULL; state="镜像服务不可用";
        }
    }
    starting=false;
    vTaskDelete(NULL);
}
void mirror_toggle(void)
{
    if (atomic_exchange(&starting,true)) return;
    if (enabled) {enabled=false; want=false;}
    else {
        esp_netif_ip_info_t ip;
        if (!address(&ip)) {state="请先在设置中连接无线网络"; starting=false; return;}
        want=true; timedOut=false;
    }
    if (xTaskCreate(change,"mirror",4096,NULL,3,NULL)!=pdPASS) {
        enabled=server!=NULL; state="内存不足"; starting=false;
    }
}
