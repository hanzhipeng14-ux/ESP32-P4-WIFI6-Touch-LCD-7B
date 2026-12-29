#pragma once
#include <cstdint>

namespace v2::sensors::pins {
// Candidate wiring only. No pin setup or bus ownership here.
struct I2c { int sda, scl; };
inline constexpr I2c external{47,46}, board_shared{7,8};
inline constexpr I2c battery_soft{51,52}; // P1 pins 2 and 1, formerly OUT2/OUT1
inline constexpr int gps_tx=30, gps_rx=4;
inline constexpr uint8_t sht41=0x44, veml7700=0x10, ina226=0x40;
inline constexpr uint8_t bno055[]={0x28,0x29}, bmp390[]={0x76,0x77};
inline constexpr unsigned shunt_milliohm=10, capacity_mah=2550, nominal_mv=3700;
}
