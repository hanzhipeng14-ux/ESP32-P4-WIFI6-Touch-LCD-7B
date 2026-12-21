#include "input.h"
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_bt_main.h"
#include "esp_gap_ble_api.h"
#include "esp_gattc_api.h"
#include "esp_bluedroid_hci.h"
#include "esp_hosted_bt.h"
#include "esp_hidh.h"

typedef struct {
    esp_bd_addr_t addr;
    uint8_t type;
    char name[24];
} Peer;
static Peer found[2],chosen,known[2];
static void worker(void *arg);
static atomic_int total,connected,passkey=-1;
static atomic_bool busy;
static _Atomic(const char *) status="点击扫描设备开始配对";
static bool initialized,failed;
static esp_ble_scan_params_t params={
    .scan_type=BLE_SCAN_TYPE_ACTIVE,.own_addr_type=BLE_ADDR_TYPE_PUBLIC,
    .scan_filter_policy=BLE_SCAN_FILTER_ALLOW_ALL,.scan_interval=0x60,.scan_window=0x30,
    .scan_duplicate=BLE_SCAN_DUPLICATE_DISABLE
};

static void finish(const char *s)
{
    status=s; passkey=-1; busy=false;
}

static void adv(const uint8_t *p,int size,bool *hid,char *name)
{
    for (int i=0;i<size && p[i];i+=p[i]+1) {
        int end=i+p[i]+1;
        if (end>size) break;
        int type=p[i+1];
        if (type==2 || type==3) {
            for (int j=i+2;j+1<end;j+=2)
                if (p[j]==0x12 && p[j+1]==0x18) *hid=true;
        } else if (type==0x19 && p[i]>=3 && p[i+3]==3 && (p[i+2]&0xc0)==0xc0) *hid=true;
        else if (type==8 || type==9) {
            int n=p[i]-1;
            if (n>23) n=23;
            memcpy(name,p+i+2,n); name[n]=0;
        }
    }
}

#include "phone_gps.inc"
static void gap(esp_gap_ble_cb_event_t e, esp_ble_gap_cb_param_t *p)
{
    switch(e) {
    case ESP_GAP_BLE_ADV_DATA_RAW_SET_COMPLETE_EVT:
        gps_ready=!p->adv_data_raw_cmpl.status;
        advertise();
        break;
    case ESP_GAP_BLE_SCAN_PARAM_SET_COMPLETE_EVT:
        if (p->scan_param_cmpl.status || esp_ble_gap_start_scanning(6)!=ESP_OK) finish("无法扫描");
        break;
    case ESP_GAP_BLE_SCAN_START_COMPLETE_EVT:
        if (p->scan_start_cmpl.status) finish("扫描失败");
        break;
    case ESP_GAP_BLE_SCAN_RESULT_EVT: {
        if (p->scan_rst.search_evt==ESP_GAP_SEARCH_INQ_CMPL_EVT) {
            finish(total?"请选择设备 1 或 2":"未发现蓝牙键鼠"); break;
        }
        if (p->scan_rst.search_evt!=ESP_GAP_SEARCH_INQ_RES_EVT || total>=2) break;
        Peer item={0};
        bool hid=false;
        uint8_t *raw=p->scan_rst.ble_adv;
        int n=p->scan_rst.adv_data_len;
        adv(raw,n,&hid,item.name);
        adv(raw+n,p->scan_rst.scan_rsp_len,&hid,item.name);
        if (!hid || (total && !memcmp(found[0].addr,p->scan_rst.bda,6))) break;
        memcpy(item.addr,p->scan_rst.bda,6);
        item.type=p->scan_rst.ble_addr_type;
        found[total]=item;
        total++;
        break;
    }
    case ESP_GAP_BLE_SEC_REQ_EVT:
        esp_ble_gap_security_rsp(p->ble_security.ble_req.bd_addr,
            busy && !memcmp(chosen.addr,p->ble_security.ble_req.bd_addr,6));
        break;
    case ESP_GAP_BLE_PASSKEY_NOTIF_EVT:
        passkey=p->ble_security.key_notif.passkey;
        break;
    case ESP_GAP_BLE_AUTH_CMPL_EVT:
        passkey=-1;
        if (!p->ble_security.auth_cmpl.success) status="配对失败";
        break;
    default: break;
    }
}

static void hid(void *arg,esp_event_base_t base,int32_t id,void *data)
{
    esp_hidh_event_data_t *p=data;
    if (id==ESP_HIDH_OPEN_EVENT) {
        if (p->open.status==ESP_OK) {
            for (int i=0;i<2;i++) if (!known[i].name[0]) {
                known[i]=chosen;
                if (!known[i].name[0]) strcpy(known[i].name,"HID");
                break;
            }
            connected++; finish("已连接");
        }
        else finish("无法连接");
    } else if (id==ESP_HIDH_CLOSE_EVENT) {
        if (connected>0) connected--;
        input_release();
        const uint8_t *addr=esp_hidh_dev_bda_get(p->close.dev);
        status="已断开";
        for (int i=0;addr && i<2;i++) {
            if (!known[i].name[0] || memcmp(known[i].addr,addr,6)) continue;
            Peer previous=known[i];
            known[i].name[0]=0;
            if (!atomic_exchange(&busy,true)) {
                chosen=previous;
                status="正在重连...";
                if (xTaskCreate(worker,"ble_retry",6144,&known[i],3,NULL)!=pdPASS) finish("内存不足");
            }
            break;
        }
    } else if (id==ESP_HIDH_INPUT_EVENT) {
        if (p->input.usage==ESP_HID_USAGE_MOUSE || p->input.usage==ESP_HID_USAGE_KEYBOARD)
            hid_input(p->input.usage==ESP_HID_USAGE_MOUSE,p->input.data,p->input.length);
    }
}

static bool init(void)
{
    static const esp_bluedroid_hci_driver_operations_t ops={
        .send=hosted_hci_bluedroid_send,
        .check_send_available=hosted_hci_bluedroid_check_send_available,
        .register_host_callback=hosted_hci_bluedroid_register_host_callback
    };
    hosted_hci_bluedroid_open();
    if (esp_bluedroid_attach_hci_driver(&ops)!=ESP_OK || esp_bluedroid_init()!=ESP_OK ||
        esp_bluedroid_enable()!=ESP_OK || esp_ble_gap_register_callback(gap)!=ESP_OK ||
        esp_ble_gattc_register_callback(esp_hidh_gattc_event_handler)!=ESP_OK) return false;
    esp_ble_auth_req_t auth=ESP_LE_AUTH_BOND;
    esp_ble_io_cap_t cap=ESP_IO_CAP_OUT;
    esp_ble_gap_set_security_param(ESP_BLE_SM_AUTHEN_REQ_MODE,&auth,sizeof(auth));
    esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE,&cap,sizeof(cap));
    esp_hidh_config_t cfg={.callback=hid,.event_stack_size=4096};
    if(esp_hidh_init(&cfg)!=ESP_OK)return false;
    if(esp_ble_gatts_register_callback(gps_event)==ESP_OK)esp_ble_gatts_app_register(0x42);
    return true;
}

static void worker(void *arg)
{
    if (!initialized && !failed) {initialized=init(); failed=!initialized;}
    if (!initialized) finish("蓝牙不可用，请检查 C6");
    else if(arg==&gps_enabled)finish("蓝牙已就绪");
    else if (arg) {
        if (arg!=&chosen) vTaskDelay(pdMS_TO_TICKS(1500));
        if (!esp_hidh_dev_open(chosen.addr,ESP_HID_TRANSPORT_BLE,chosen.type)) finish("连接失败");
    } else if (esp_ble_gap_set_scan_params(&params)!=ESP_OK) finish("无法扫描");
    vTaskDelete(NULL);
}

void cruise_ble(bool on){
    if(!on){gps_enabled=false;if(gps_ready)esp_ble_gap_stop_advertising();return;}
    bool was_enabled=atomic_exchange(&gps_enabled,true);
    if(gps_ready){if(!was_enabled)advertise();return;}
    if(atomic_exchange(&busy,true))return;
    if(xTaskCreate(worker,"phone_gps",6144,&gps_enabled,3,NULL)!=pdPASS)finish("内存不足");
}
void ble_scan(void)
{
    if (connected>=2 || atomic_exchange(&busy,true)) return;
    total=0;
    status="正在扫描，持续 6 秒...";
    if (xTaskCreate(worker,"ble_scan",6144,NULL,3,NULL)!=pdPASS) finish("内存不足");
}
void ble_choose(int i)
{
    if (i<0 || i>=total || atomic_exchange(&busy,true)) return;
    chosen=found[i]; status="正在连接...";
    if (xTaskCreate(worker,"ble_open",6144,&chosen,3,NULL)!=pdPASS) finish("内存不足");
}
void ble_info(char *out,size_t size)
{
    int pin=passkey;
    if (pin>=0) {snprintf(out,size,"请在键盘输入 %06d 并按回车",pin);return;}
    int n=snprintf(out,size,"%s   /   %d 台在线",atomic_load(&status),atomic_load(&connected));
    if (!busy) for (int i=0;i<total && n>0 && (size_t)n<size;i++)
        n+=snprintf(out+n,size-n,"\n%d   %s   %02X:%02X",i+1,found[i].name,found[i].addr[4],found[i].addr[5]);
}
