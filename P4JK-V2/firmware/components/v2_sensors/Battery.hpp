#pragma once
#include "SensorManager.hpp"
#include "esp_err.h"
namespace v2::sensors {
struct PowerDetail {
    unsigned samples;
    float shunt_mv, min_v, max_v;
    uint16_t config, manufacturer, die;
};
struct Battery {
    esp_err_t sample(PowerDetail &d,Values &values);
    esp_err_t close();
private:
    bool opened{};
    esp_err_t reg(uint8_t index,uint16_t &out);
};
}
