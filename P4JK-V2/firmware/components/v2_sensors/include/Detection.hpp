#pragma once
#include "SensorManager.hpp"
#include "../Battery.hpp"

namespace v2::sensors {
struct Satellite { uint16_t azimuth; uint8_t elevation, signal, id; };
struct Fix {
    int64_t gga_ms, rmc_ms, gsa_ms, gsv_ms;
    char utc[9], date[11];
    float hdop, pdop, vdop, geoid;
    int quality, dimension, visible;
    bool fixed;
    Satellite sky[24];
    unsigned points;
};
struct Detection : PowerDetail {
    Snapshot power, position;
    Fix fix;
    int baud, power_error, gps_error;
    unsigned frames, rejected;
    bool locked;
    int64_t now_ms;
};
struct Coordinates { int32_t lon,lat; };
struct Position {
    Coordinates last{};
    bool known{};
    int state{},used{-1},visible{-1}; // idle, searching UART, searching fix, fixed, 2D, 3D, lost, fault
    int64_t elapsed{},first{-1};
};
Position position();
Position navigation(Snapshot &out,int64_t &segment);
// One foreground consumer plus an independent recording lease.
bool track_gps(bool enable);
struct RoadFix { int64_t ms; Coordinates point; float kmh; };
bool rest_gps(bool enable);
RoadFix road_fix();
enum class Calibration { None, Percent, Full, Zero, Defaults };
bool calibrate(Calibration,int percent);
struct Gauge {
    int percent=-1, millivolts{}, milliamps{};
    int64_t stamp{};
    int remaining{}, full{}, minutes=-1, health=-1, cycles10{}, zero{};
    bool learning{}, save_error{};
    int result{};
};
bool watch_power(bool enable);
Gauge gauge();
bool detect_open(uint32_t parent,bool gps_only=false);
void detect_close();
void detect_read(Detection &out);
}
