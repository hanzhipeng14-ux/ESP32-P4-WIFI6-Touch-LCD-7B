#pragma once
#include "SensorManager.hpp"
#include "esp_err.h"
namespace v2::sensors {
enum class InaStage : uint8_t { None, Pins, Start, Address, Register, Restart,
    ReadAddress, ReadData, Stop, Identity, Mode, Ready };
struct PowerDetail {
    unsigned samples;
    unsigned failed_attempts, recovered;
    uint8_t failed_cycles;
    float last_volts, last_amps, last_watts;
    float shunt_mv, min_v, max_v;
    uint16_t config, manufacturer, die;
    InaStage stage;
    uint8_t reg_index, lines; // bit 2: sampled, bit 1: SCL, bit 0: SDA
};
struct Battery {
    esp_err_t sample(PowerDetail &d,Values &values);
    void invalidate() { verified_left=0; }
    esp_err_t close();
private:
    bool opened{};
    uint8_t verified_left{};
    esp_err_t reg(PowerDetail &d,uint8_t index,uint16_t &out);
};
}
