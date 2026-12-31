#pragma once
#include "map_core.hpp"
#include "v2_trace.hpp"
#include <cmath>
#include "esp_timer.h"

namespace v2::maps {
struct Navigation {
    Camera preview{};
    uint32_t zoom_changed{};
    trace::Operation action{};
    int ax{},ay{},distance{};
    int latest_x{},latest_y{};
    bool pending{};
    void consume(Camera target)
    {
        if (!pending) return;
        pending=false;
        const Camera next=move(target,ax,ay,latest_x,latest_y,target.z);
        if (next.x==preview.x && next.y==preview.y && next.z==preview.z) return;
        preview=next;
        redraw=true;
    }
    bool active{},blocked{},pinch{},drag{},redraw{},lifting{};

    void cancel()
    {
        if (action.id) trace::finish(action,ESP_ERR_INVALID_STATE);
        *this={};
        redraw=true;
        blocked=true;
    }
    static bool allowed(int x,int y)
    {
        return x>=0 && x<1024 && y>=44 && y<564 && !(x>=876 && y<178) && !(x>=660 && y>=490);
    }
    bool input(int n,int x,int y,int u,int v,Camera &target,uint32_t parent,double cs,double sn)
    {
        if (!n) {
            if (!active) { blocked=false; return false; }
            consume(target);
            bool commit=active && (drag || (pinch && preview.z!=target.z));
            if (commit) target=preview;
            if (action.id) trace::finish(action,commit?ESP_OK:ESP_ERR_INVALID_STATE);
            *this={};
            redraw=true;
            return commit;
        }
        if (blocked || lifting) return false;
        if (n<0 || n>2 || (!active && !allowed(x,y)) ||
            (n==2 && !pinch && (!allowed(x,y) || !allowed(u,v)))) {
            cancel();
            return false;
        }
        // Hit testing stays in screen coordinates. Undo the displayed rotation
        // before calculating the drag vector and the pinch anchor.
        auto unrotate=[&](int &px,int &py) {
            int dx=px-512,dy=py-44-278;
            px=512+int(std::round(cs*dx-sn*dy));
            py=278+int(std::round(sn*dx+cs*dy));
        };
        unrotate(x,y);
        if (n==2) unrotate(u,v);
        if (!active) { active=true; preview=target; ax=x; ay=y; }
        if (n==2) {
            int span=int(std::hypot(float(x-u),float(y-v)));
            x=(x+u)/2;
            y=(y+v)/2;
            if (!pinch) {
                if (span<40) return false;
                if (action.id) trace::finish(action,ESP_ERR_INVALID_STATE);
                action=trace::begin({"map","ui","map_pinch"},parent);
                consume(target);
                pinch=true;
                drag=false;
                ax=x;
                ay=y;
                distance=span;
                return false;
            }
            int z=preview.z;
            // Measure against the original span, even if several thresholds
            // were crossed between touch samples. Add hysteresis at each step.
            double ratio=double(span>0?span:1)/distance;
            while (z<18 && ratio>=1.40*std::pow(1.55,z-target.z)) ++z;
            while (z>3 && ratio<=0.71*std::pow(1.55,z-target.z)) --z;
            if (z!=preview.z) zoom_changed=uint32_t(esp_timer_get_time()/1000);
            preview=move(target,ax,ay,x,y,z);
        } else {
            if (pinch) { lifting=true; return false; }
            if (!drag) {
                if (std::abs(x-ax)+std::abs(y-ay)<10) return false;
                drag=true;
                action=trace::begin({"map","ui","map_pan"},parent);
            }
            latest_x=x;
            latest_y=y;
            pending=true;
            return false;
        }
        redraw=true;
        return false;
    }
};
}
