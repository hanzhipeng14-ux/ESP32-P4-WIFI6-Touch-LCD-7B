#pragma once
#include "map_core.hpp"
#include <cmath>
#include <cstdint>

namespace v2::maps {
// Distances in metres, independent of the zoom level. World X wraps at the date line.
struct Motion {
    Camera fix{}, shown{}, candidate{};
    int64_t stamp{}, suspect{};
    uint32_t frame{};
    double scale{}, vx{}, vy{}, course{};
    bool known{}, bearing{}, running{};
    static double wrap(double x) { return x-std::floor(x); }
    static double delta(double a,double b) { return std::remainder(a-b,1.0); }
    static double distance(Camera a,Camera b)
    {
        return std::hypot(delta(a.x,b.x),a.y-b.y);
    }
    bool sample(Camera point,int64_t ms,double latitude,double speed,int heading,bool moving)
    {
        if (known && (ms<=stamp || ms<=suspect)) return false;
        double metres=40075016.686*std::cos(latitude*0.017453292519943295);
        if (!(metres>1)) return false;
        double dt=known?(ms-stamp)*0.001:0;
        bool reset=!known || dt>8;
        if (!reset && distance(point,fix)*metres>25+dt*std::fmax(15.0,2*speed)) {
            if (!suspect || distance(point,candidate)*metres>15+(ms-suspect)*0.001*speed*2) {
                candidate=point;
                suspect=ms;
                return false;
            }
            reset=true;
        }
        suspect=0;
        stamp=ms;
        scale=metres;
        if (reset) {
            shown=fix=point;
            known=true;
            bearing=false;
        }
        if (moving && speed>=1.5 && heading>=0) {
            course=bearing?course+0.45*std::remainder(heading-course,360.0):heading;
            course=std::fmod(course+360.0,360.0);
            bearing=true;
        }
        if (moving || (!running && distance(point,fix)*metres>12)) fix=point;
        if (!moving && running) shown=fix;
        running=moving;
        double velocity=moving && bearing && heading>=0?speed/metres:0;
        vx=velocity*std::sin(course*0.017453292519943295);
        vy=-velocity*std::cos(course*0.017453292519943295);
        return true;
    }
    Camera advance(int z,int64_t now,uint32_t tick)
    {
        double dt=std::fmin(0.25,(tick-frame)*0.001);
        frame=tick;
        double age=std::fmin(1.0,std::fmax(0.0,(now-stamp)*0.001));
        double gain=1-std::exp(-dt/0.18);
        if (!running && distance(fix,shown)*world(z)<0.5) shown=fix;
        shown.x=wrap(shown.x+gain*(delta(fix.x,shown.x)+vx*age));
        shown.y+=gain*(fix.y+vy*age-shown.y);
        shown.z=z;
        return shown;
    }
};
}
