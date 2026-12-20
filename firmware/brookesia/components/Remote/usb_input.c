#include "input.h"
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "usb/usb_host.h"
#include "usb/hid_host.h"

static atomic_int count = -1;
static QueueHandle_t pending;
int usb_count(void) { return atomic_load(&count); }

static void report(hid_host_device_handle_t h, hid_host_interface_event_t event, void *arg)
{
    if (event == HID_HOST_INTERFACE_EVENT_DISCONNECTED) {
        input_release();
        hid_host_device_close(h);
        count--;
    } else if (event == HID_HOST_INTERFACE_EVENT_INPUT_REPORT) {
        uint8_t data[64];
        size_t n = 0;
        if (hid_host_device_get_raw_input_report_data(h,data,sizeof(data),&n)==ESP_OK)
            hid_input((uintptr_t)arg == HID_PROTOCOL_MOUSE,data,n);
    } else {
        input_release();
    }
}

static void connected(hid_host_device_handle_t h, hid_host_driver_event_t event, void *arg)
{
    if (event==HID_HOST_DRIVER_EVENT_CONNECTED) xQueueSend(pending,&h,0);
}

static void events(void *arg)
{
    uint32_t flags;
    for (;;) usb_host_lib_handle_events(portMAX_DELAY,&flags);
}

static void devices(void *arg)
{
    hid_host_device_handle_t h;
    while (xQueueReceive(pending,&h,portMAX_DELAY)) {
        hid_host_dev_params_t p;
        if (hid_host_device_get_params(h,&p)!=ESP_OK || p.sub_class!=HID_SUBCLASS_BOOT_INTERFACE ||
            (p.proto!=HID_PROTOCOL_MOUSE && p.proto!=HID_PROTOCOL_KEYBOARD)) continue;
        hid_host_device_config_t cfg={.callback=report,.callback_arg=(void *)(uintptr_t)p.proto};
        if (hid_host_device_open(h,&cfg)!=ESP_OK) continue;
        hid_class_request_set_protocol(h,HID_REPORT_PROTOCOL_BOOT);
        if (p.proto==HID_PROTOCOL_KEYBOARD) hid_class_request_set_idle(h,0,0);
        count++;
        if (hid_host_device_start(h)!=ESP_OK) {
            count--;
            hid_host_device_close(h);
        }
    }
}

void usb_start(void)
{
    const usb_host_config_t host={.intr_flags=ESP_INTR_FLAG_LEVEL1};
    pending=xQueueCreate(8,sizeof(hid_host_device_handle_t));
    if (!pending || usb_host_install(&host)!=ESP_OK) return;
    if (xTaskCreate(events,"usb_events",4096,NULL,5,NULL)!=pdPASS) return;
    const hid_host_driver_config_t driver={.create_background_task=true,.task_priority=5,
        .stack_size=4096,.core_id=0,.callback=connected};
    if (hid_host_install(&driver)!=ESP_OK) return;
    count=0;
    if (xTaskCreate(devices,"usb_input",4096,NULL,4,NULL)!=pdPASS) count=-1;
}
