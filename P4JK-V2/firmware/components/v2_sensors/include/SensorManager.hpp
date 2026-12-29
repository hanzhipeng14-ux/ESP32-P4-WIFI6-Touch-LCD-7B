#pragma once
#include <cstdint>

namespace v2::sensors {
// Stable logical IDs. Additional devices can use 7..12 without changing consumers.
using Id=uint8_t;
inline constexpr Id gps=1, cabin=2, light=3, battery=4, attitude=5, pressure=6, capacity=12;
enum class Kind : uint8_t { Position, Climate, Light, Power, Attitude, Pressure };
enum class State : uint8_t { Disabled, Waiting, Valid, Offline, Fault, Stale };
struct Source { uint8_t node, channel; }; // 0 local, 1 reserved for the second ESP32
struct Config {
    Source source;
    Kind kind;
    uint32_t period_ms, stale_ms;
};
inline constexpr Config local[]={
    {{0,gps},Kind::Position,1000,3000}, {{0,cabin},Kind::Climate,5000,15000},
    {{0,light},Kind::Light,500,1500}, {{0,battery},Kind::Power,1000,3000},
    {{0,attitude},Kind::Attitude,50,250}, {{0,pressure},Kind::Pressure,1000,3000}
};
// Validity bits follow field order. No fix or missing field must not be treated as zero.
enum Field : uint16_t {
    Latitude=1, Longitude=2, Speed=4, Course=8, Altitude=16, Satellites=32,
    Temperature=64, Humidity=128, Lux=256, Volts=512, Amps=1024, Watts=2048,
    Yaw=4096, Pitch=8192, Roll=16384, Pascals=32768
};
struct Values {
    int32_t latitude_e7, longitude_e7;
    float speed_mps, course_deg, altitude_m;
    uint8_t satellites;
    float temperature_c, humidity_pct, lux, volts, amps, watts;
    float yaw_deg, pitch_deg, roll_deg, pressure_pa;
};
struct Snapshot {
    Config config;
    State state;
    uint16_t valid;
    uint32_t errors;
    int64_t sample_ms;
    Values values;
};
// One producer per binding. Keep this token with asynchronous requests.
struct Binding { Id id; uint32_t generation; };
// Task context only. All times use the P4 monotonic clock in milliseconds.
bool bind(Id id, Config config, Binding &out);
bool stop(Binding key);
bool due(Binding key, int64_t now_ms);
bool publish(Binding key, int64_t sample_ms, uint16_t valid, const Values &values);
bool fail(Binding key, int64_t now_ms, State reason);
bool read(Id id, int64_t now_ms, Snapshot &out);
}
