#include "esp_gatts_api.h"
extern void cruise_packet(const uint8_t *);
static atomic_bool gps_enabled, gps_ready, gps_connected;
static uint16_t gps_value;
static esp_ble_adv_params_t adv_params={
    .adv_int_min=160,.adv_int_max=240,.adv_type=ADV_TYPE_IND,
    .own_addr_type=BLE_ADDR_TYPE_PUBLIC,.channel_map=ADV_CHNL_ALL,
    .adv_filter_policy=ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY
};
static uint8_t adv_bytes[]={2,1,6,17,7,0x10,0x21,0xa4,0xe6,0x88,0x67,0x26,0x9b,0x95,0x48,0xd1,0x54,0,0x10,0x5a,0xc3,9,9,'P','4','J','K','-','G','P','S'};
static void advertise(void){
    if(gps_ready && gps_enabled && !gps_connected)esp_ble_gap_start_advertising(&adv_params);
}
static void gps_event(esp_gatts_cb_event_t e,esp_gatt_if_t g,esp_ble_gatts_cb_param_t *p){
    esp_gatt_srvc_id_t svc={.is_primary=true};
    svc.id.uuid.len=16;
    memcpy(svc.id.uuid.uuid.uuid128,adv_bytes+5,16);
    switch(e){
    case ESP_GATTS_REG_EVT:
        if(p->reg.status==ESP_GATT_OK)esp_ble_gatts_create_service(g,&svc,5);
        break;
    case ESP_GATTS_CREATE_EVT:
        if(p->create.status!=ESP_GATT_OK)break;
        svc.id.uuid.uuid.uuid128[12]=1;
        esp_ble_gatts_add_char(p->create.service_handle,&svc.id.uuid,ESP_GATT_PERM_WRITE,
            ESP_GATT_CHAR_PROP_BIT_WRITE|ESP_GATT_CHAR_PROP_BIT_WRITE_NR,NULL,NULL);
        break;
    case ESP_GATTS_ADD_CHAR_EVT:
        if(p->add_char.status!=ESP_GATT_OK)break;
        gps_value=p->add_char.attr_handle;
        esp_ble_gatts_start_service(p->add_char.service_handle);
        break;
    case ESP_GATTS_START_EVT:
        if(p->start.status==ESP_GATT_OK)esp_ble_gap_config_adv_data_raw(adv_bytes,sizeof(adv_bytes));
        break;
    case ESP_GATTS_WRITE_EVT:{
        bool ok=gps_enabled&&p->write.handle==gps_value&&!p->write.is_prep&&!p->write.offset&&p->write.len==20;
        if(ok)cruise_packet(p->write.value);
        if(p->write.need_rsp)esp_ble_gatts_send_response(g,p->write.conn_id,p->write.trans_id,ok?ESP_GATT_OK:ESP_GATT_WRITE_NOT_PERMIT,NULL);
        break;}
    case ESP_GATTS_CONNECT_EVT:
        if(p->connect.link_role==1)gps_connected=true;
        break;
    case ESP_GATTS_DISCONNECT_EVT:gps_connected=false;advertise();break;
    default:break;
    }
}
