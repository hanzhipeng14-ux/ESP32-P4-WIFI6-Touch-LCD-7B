#include "map_decode.hpp"
#include "driver/jpeg_decode.h"

namespace v2::maps {
// Both buffers belong to this job and remain aligned and alive until the blocking call returns.
esp_err_t jpeg_tile(const uint8_t *data,size_t size,uint8_t *dst)
{
    constexpr unsigned bytes=256*256*3;
    if (!data || !dst || size<4 || size>input_limit) return ESP_ERR_INVALID_SIZE;
    jpeg_decode_picture_info_t info{};
    auto err=jpeg_decoder_get_info(data,size,&info);
    if (err!=ESP_OK) return err;
    if (info.width!=256 || info.height!=256) return ESP_ERR_INVALID_SIZE;
    jpeg_decode_engine_cfg_t engine{};
    engine.timeout_ms=500;
    jpeg_decoder_handle_t handle{};
    err=jpeg_new_decoder_engine(&engine,&handle);
    if (err!=ESP_OK) return err;
    jpeg_decode_cfg_t cfg{};
    cfg.output_format=JPEG_DECODE_OUT_FORMAT_RGB888;
    cfg.rgb_order=JPEG_DEC_RGB_ELEMENT_ORDER_BGR;
    cfg.conv_std=JPEG_YUV_RGB_CONV_STD_BT601;
    uint32_t written{};
    err=jpeg_decoder_process(handle,&cfg,data,size,dst,bytes,&written);
    auto released=jpeg_del_decoder_engine(handle);
    if (err!=ESP_OK) return err;
    if (written!=bytes) return ESP_ERR_INVALID_SIZE;
    return released;
}
}
