#pragma once
#include "SensorManager.hpp"
#include "esp_err.h"
namespace v2::sensors {
enum class InaStage : uint8_t { None, Pins, Start, Address, Register, Restart,
    ReadAddress, ReadData, Stop, Identity, Mode, Ready };
struct PowerDetail {
    unsigned samples;
    float shunt_mv, min_v, max_v;
    uint16_t config, manufacturer, die;
    InaStage stage;
    uint8_t reg_index, lines; // bit 2: sampled, bit 1: SCL, bit 0: SDA
};
struct Battery {
    esp_err_t sample(PowerDetail &d,Values &values);
    esp_err_t close();
private:
    bool opened{};
    esp_err_t reg(PowerDetail &d,uint8_t index,uint16_t &out);
};
}
