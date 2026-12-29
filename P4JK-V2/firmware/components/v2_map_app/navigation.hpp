#pragma once
#include "map_core.hpp"
#include "v2_trace.hpp"
#include <cmath>

namespace v2::maps {
struct Navigation {
    Camera preview{};
    trace::Operation action{};
    int ax{},ay{},distance{};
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
                pinch=true;
                drag=false;
                ax=x;
                ay=y;
                distance=span;
                return false;
            }
            int z=preview.z;
            if (span*100>=distance*140 && target.z<18) z=target.z+1;
            else if (span*100<=distance*71 && target.z>3) z=target.z-1;
            else if (span*100>=distance*85 && span*100<=distance*118) z=target.z;
            preview=move(target,ax,ay,x,y,z);
        } else {
            if (pinch) { lifting=true; return false; }
            if (!drag) {
                if (std::abs(x-ax)+std::abs(y-ay)<10) return false;
                drag=true;
                action=trace::begin({"map","ui","map_pan"},parent);
            }
            preview=move(target,ax,ay,x,y,target.z);
        }
        redraw=true;
        return false;
    }
};
}
