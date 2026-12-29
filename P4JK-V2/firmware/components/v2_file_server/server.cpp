#include "internal.hpp"
#include "v2_storage.hpp"
#include "v2_wifi.hpp"
#include "v2_trace.hpp"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <atomic>
#include <new>
#ifdef P4_SIM
#include <thread>
#include <chrono>
#include <mutex>
#else
#include "esp_netif.h"
#include <unistd.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

namespace v2::files {
namespace {
#ifdef P4_SIM
std::mutex lock;
struct Guard { std::lock_guard<std::mutex> guard{lock}; };
std::thread thread;
uint64_t now() { return std::chrono::duration_cast<std::chrono::milliseconds>(
    std::chrono::steady_clock::now().time_since_epoch()).count(); }
void pause_task() { std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
constexpr Socket invalid=INVALID_SOCKET;
#else
wifi::Demand demand;
portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;
struct Guard {
    Guard(){ portENTER_CRITICAL(&lock); }
    ~Guard(){ portEXIT_CRITICAL(&lock); }
};
uint64_t now() { return esp_timer_get_time()/1000; }
void pause_task() { vTaskDelay(1); }
constexpr Socket invalid=-1;
#endif
View state{};
bool enabled;
std::atomic<bool> live{};
trace::Operation opening{},closing{};
uint64_t began;
void dispose(Socket fd)
{
#ifdef P4_SIM
    closesocket(fd);
#else
    close(fd);
#endif
}

bool address(char *ip,uint32_t &mask)
{
#ifdef P4_SIM
    std::strcpy(ip,"127.0.0.1");
    mask=0xffffffff;
#else
    esp_netif_ip_info_t info{};
    auto *net=esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!net || !esp_netif_is_netif_up(net) || esp_netif_get_ip_info(net,&info)!=ESP_OK ||
        !info.ip.addr || !info.netmask.addr) return false;
    mask=info.netmask.addr;
    std::snprintf(ip,16,IPSTR,IP2STR(&info.ip));
#endif
    return true;
}

esp_err_t serve(Session &s)
{
    char ip[16]{};
    uint32_t mask=0;
    auto deadline=now()+15000;
    while (running() && !address(ip,mask) && now()<deadline) pause_task();
    if (!running() || !ip[0]) return ESP_ERR_TIMEOUT;
    Socket listener=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    if (listener==invalid) return ESP_FAIL;
    sockaddr_in addr{};
    addr.sin_family=AF_INET;
    addr.sin_port=htons(8080);
    addr.sin_addr.s_addr=inet_addr(ip);
#ifdef P4_SIM
    int exclusive=1;
    setsockopt(listener,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,(const char*)&exclusive,sizeof(exclusive));
#else
    int reuse=1;
    setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,&reuse,sizeof(reuse));
#endif
    if (bind(listener,(sockaddr*)&addr,sizeof(addr))!=0 || listen(listener,3)!=0) {
        dispose(listener);
        return ESP_FAIL;
    }
    std::snprintf(s.host,sizeof(s.host),"%s:8080",ip);
    char url[48];
    std::snprintf(url,sizeof(url),"http://%s/tf",s.host);
    {
        Guard guard;
        if (live) {
            std::strcpy(state.address,url);
            state.phase=Phase::Listening;
            ++state.revision;
        }
    }
    trace::finish(opening,ESP_OK);
    esp_err_t result=ESP_OK;
    while (running()) {
        char check[16]{};
        if (!address(check,mask) || std::strcmp(check,ip)) { result=ESP_ERR_INVALID_STATE; break; }
        fd_set set;
        FD_ZERO(&set);
        FD_SET(listener,&set);
        timeval wait{0,200000};
        const auto ready=select(int(listener)+1,&set,nullptr,nullptr,&wait);
        if (ready<0) { result=ESP_FAIL; break; }
        if (!ready) continue;
        sockaddr_in peer{};
#ifdef P4_SIM
        int n=sizeof(peer);
#else
        socklen_t n=sizeof(peer);
#endif
        s.fd=accept(listener,(sockaddr*)&peer,&n);
        if (s.fd==invalid) continue;
        if (((peer.sin_addr.s_addr^addr.sin_addr.s_addr)&mask)!=0) { dispose(s.fd); continue; }
#ifdef P4_SIM
        DWORD timeout=3000;
#else
        timeval timeout{3,0};
#endif
        if (setsockopt(s.fd,SOL_SOCKET,SO_RCVTIMEO,(const char*)&timeout,sizeof(timeout)) ||
            setsockopt(s.fd,SOL_SOCKET,SO_SNDTIMEO,(const char*)&timeout,sizeof(timeout))) {
            dispose(s.fd);
            continue;
        }
        {
            Guard guard;
            state.clients=1;
            ++state.revision;
        }
        handle(s);
        dispose(s.fd);
        {
            Guard guard;
            if (live) state.phase=Phase::Listening;
            state.clients=0;
            ++state.revision;
        }
    }
    dispose(listener);
    return result;
}

void worker(void *)
{
    esp_err_t result=ESP_OK;
#ifdef P4_SIM
    WSADATA wsa{};
    bool network=WSAStartup(MAKEWORD(2,2),&wsa)==0;
    if (!network) result=ESP_FAIL;
    auto *s=static_cast<Session*>(std::calloc(1,sizeof(Session)));
#else
    result=wifi::acquire(demand);
    auto *s=static_cast<Session*>(heap_caps_calloc(1,sizeof(Session),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
#endif
    if (!s) result=ESP_ERR_NO_MEM;
    if (result==ESP_OK) {
        s->parent=opening.id;
#ifdef P4_SIM
        try { sandbox(); result=serve(*s); } catch (...) { result=ESP_FAIL; }
#else
        result=serve(*s);
#endif
    }
    if (opening.id) trace::finish(opening,result);
    const bool changed=s && s->changed;
    std::free(s);
#ifdef P4_SIM
    if (network) WSACleanup();
#else
    wifi::release(demand);
#endif
    storage::release_files();
#ifndef P4_SIM
    if (changed) storage::request(storage::Action::Refresh);
#else
    (void)changed;
#endif
    trace::Operation done{};
    {
        Guard guard;
        if (!live) result=ESP_OK;
        live=false;
        done=closing;
        closing={};
        state.phase=result==ESP_OK ? Phase::Off : Phase::Failed;
        state.error=result;
        state.address[0]=0;
        state.clients=0;
        ++state.revision;
    }
    if (done.id) trace::finish(done,result);
#ifndef P4_SIM
    vTaskDelete(nullptr);
#endif
}
}

bool running() { return live.load(); }
View view() { Guard guard; return state; }
void progress(Phase phase,uint64_t done,uint64_t total)
{
    auto t=now();
    if (!done) began=t;
    Guard guard;
    if (!live) return;
    state.phase=phase;
    state.total=total;
    state.done=done;
    state.speed=done*1000/(t-began+1);
    ++state.revision;
}

esp_err_t start(Resources &)
{
    Guard guard;
    enabled=true;
    return ESP_OK;
}

esp_err_t enable(bool on,uint32_t parent)
{
    auto op=trace::begin({"system","files",on ? "files_on" : "files_off"},parent);
    bool accepted=false;
    {
        Guard guard;
        if (!on && live) {
            closing=op;
            live=false;
            state.phase=Phase::Closing;
            ++state.revision;
            return ESP_OK;
        }
        if (on && enabled && !state.active()) {
            opening=op;
            live=true;
            state.phase=Phase::Waiting;
            state.error=ESP_OK;
            state.done=state.total=state.speed=0;
            ++state.revision;
            accepted=true;
        }
    }
    if (!accepted) { trace::finish(op,ESP_ERR_INVALID_STATE); return ESP_ERR_INVALID_STATE; }
    esp_err_t err=ESP_ERR_INVALID_STATE;
    if (storage::claim_files()) {
#ifdef P4_SIM
        if (thread.joinable()) thread.join();
        try { thread=std::thread(worker,nullptr); return ESP_OK; } catch (...) {}
#else
        if (xTaskCreatePinnedToCore(worker,"v2_files",8192,nullptr,2,nullptr,0)==pdPASS) return ESP_OK;
#endif
        storage::release_files();
        err=ESP_ERR_NO_MEM;
    }
    trace::finish(opening,err);
    Guard guard;
    live=false;
    state.phase=Phase::Failed;
    state.error=err;
    ++state.revision;
    return err;
}

esp_err_t stop()
{
    { Guard guard; enabled=false; }
    if (running()) enable(false,0);
#ifdef P4_SIM
    if (thread.joinable()) thread.join();
#else
    const auto end=now()+6000;
    while (view().active() && now()<end) pause_task();
#endif
    return view().active() ? ESP_ERR_TIMEOUT : ESP_OK;
}
}
