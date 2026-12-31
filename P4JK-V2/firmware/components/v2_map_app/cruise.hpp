#pragma once
#include "motion.hpp"
#include "lvgl.h"

namespace v2::maps::cruise {
inline int horizon(double kmh,double scale,int z)
{
    if (!(scale>1) || kmh<=2) return 0;
    const int metres=kmh<20?100:kmh<40?200:kmh<60?350:kmh<80?500:kmh<100?700:1000;
    return int(std::fmin(3*side,metres*double(world(z))/scale));
}

inline Camera follow(Camera target,Camera next,Camera fix,double cs,double sn,
                     double kmh,bool changed,bool live,bool moving,
                     unsigned &easing,uint32_t last_pan)
{
    const double shift=Motion::distance(next,target)*world(next.z);
    // Bound the actual marker separately from the forward-biased camera.
    // Manual browsing already returned above. Never defer a new fix or rescue.
    const double fx=Motion::delta(fix.x,target.x)*world(next.z);
    const double fy=(fix.y-target.y)*world(next.z);
    const bool rescue=live && (std::abs(cs*fx+sn*fy)>=392 ||
                               std::abs(cs*fy-sn*fx)>=158);
    if (changed || rescue || !live || !moving) easing=0;
    if (!changed && live && !rescue) {
        const double radius=(kmh<10?80:kmh<20?60:kmh<40?35:kmh<60?20:10)
                            *std::fmax(.35,std::fmin(1.,world(next.z)/double(world(16))));
        const uint32_t interval=kmh<20?500:kmh<40?250:0;
        if (!moving || kmh<=2 || (!easing && shift<radius) ||
            lv_tick_elaps(last_pan)<interval) next=target;
        else if (easing<2 && shift>5 && shift<180 && kmh<40) {
            // A short burst of eased steps, then stop until the next boundary.
            ++easing;
            next.x=Motion::wrap(target.x+Motion::delta(next.x,target.x)*.6);
            next.y=target.y+(next.y-target.y)*.6;
        } else easing=0;
    }
    return next;
}
}
