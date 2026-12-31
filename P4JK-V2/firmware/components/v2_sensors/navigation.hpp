#pragma once
#include "Detection.hpp"
#include <cmath>

namespace v2::sensors {
// Single writer in the existing UART task. Diagnostic snapshots stay raw.
struct Navigation {
    Snapshot good{};
    Coordinates candidate{}, anchor{};
    int64_t seen{}, suspect{}, segment{}, still{}, move{}, creeping{};
    static double east(Coordinates a,Coordinates b) {
        return std::remainder(double(b.lon)-a.lon,3.6e9)*0.011132*std::cos(a.lat*1.745329252e-9);
    }
    static double north(Coordinates a,Coordinates b) {return (double(b.lat)-a.lat)*0.011132;}
    static double distance(Coordinates a,Coordinates b) {return std::hypot(east(a,b),north(a,b));}
    double course=-1, pending=-1;
    int64_t turn{};
    Coordinates origin{};
    void orient(const Snapshot &g, Coordinates prev, Coordinates p, int64_t t, bool reset) {
        const double speed=good.values.speed_mps*3.6;
        const double raw=g.values.course_deg;
        good.valid&=~Course;
        if (reset) turn=0;
        if ((g.valid&(Speed|Course))==(Speed|Course) && speed>3 && raw>=0 && raw<=360) {
            const double diff=course<0?0:std::remainder(raw-course,360.);
            const double angle=std::abs(diff);
            bool accept=course<0 || angle>=3;
            if (accept && (speed<8 || angle>=60)) {
                if (!turn || t-turn>4000 || std::abs(std::remainder(raw-pending,360.))>28) {
                    turn=t; pending=raw; origin=reset?p:prev;
                }
                const double travel=distance(origin,p);
                const double path=std::atan2(east(origin,p),north(origin,p))*57.295779513;
                accept=t-turn>=(angle>120?1000:500) && travel>=(angle>120?5.:2.) &&
                       std::abs(std::remainder(raw-path,360.))<45;
            } else turn=0;
            if (accept) {
                const double gain=angle>=60?1.:speed<8?0.3:angle<15?0.4:speed<30?0.65:0.85;
                course=course<0?raw:course+gain*diff;
                course=std::fmod(course+360.,360.);
                turn=0;
            }
        } else turn=0;
        if (course>=0) { good.values.course_deg=float(course); good.valid|=Course; }
        else good.values.course_deg=0;
    }
    bool update(const Detection &d, Coordinates p) {
        const auto &g=d.position;
        const auto t=d.fix.rmc_ms?d.fix.rmc_ms:d.fix.gga_ms;
        if (!t || t<=seen || g.state!=State::Valid ||
            (g.valid&(Latitude|Longitude))!=(Latitude|Longitude)) return false;
        seen=t;
        const auto &v=g.values;
        const bool measured=g.valid&Speed;
        const double speed=measured?v.speed_mps:0;
        if ((g.valid&Satellites && v.satellites<4) ||
            (d.fix.gga_ms && d.fix.hdop>5) || !std::isfinite(speed) || speed>70) return false;
        const auto last=good.sample_ms;
        Coordinates prev{good.values.longitude_e7,good.values.latitude_e7};
        const double dt=(t-last)*0.001;
        const double vmax=std::fmax(speed,(good.valid&Speed)?good.values.speed_mps:0);
        bool reset=!last || dt>8;
        if (last && (reset || distance(prev,p)>15+dt*std::fmax(measured?10.:60.,1.8*vmax))) {
            if (!suspect || t-suspect>3000 ||
                distance(candidate,p)>10+(t-suspect)*0.001*std::fmax(8.,2*speed)) {
                candidate=p; suspect=t;
                return false;
            }
            if (t-suspect<500) return false;
            reset=true;
        }
        suspect=0;
        if (reset) { segment=t; still=move=creeping=0; }
        if (!measured || speed<0.35 || t-creeping>3000) creeping=0;
        if (creeping) creeping=t;
        if (!still && !creeping && measured && speed<0.8) { still=t; anchor=p; }
        if (still) {
            const double drift=distance(anchor,p);
            if (measured && ((speed>=1 && drift>=3) || (speed>=0.35 && drift>=8))) {
                if (!move) move=t;
                if (t-move>=500) { still=move=0; creeping=t; }
            } else move=0;
            if (still) p=anchor;
        }
        good=g;
        good.sample_ms=t;
        good.values.longitude_e7=p.lon;
        good.values.latitude_e7=p.lat;
        if (still && measured) good.values.speed_mps=0;
        orient(g,prev,p,t,reset);
        return true;
    }
};
static_assert(sizeof(Navigation)+sizeof(Snapshot)<1024);
}
