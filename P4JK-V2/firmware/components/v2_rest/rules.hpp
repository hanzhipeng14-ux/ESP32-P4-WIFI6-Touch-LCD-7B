#pragma once
#include "v2_rest.hpp"
#include "Detection.hpp"
#include <algorithm>
#include <cmath>
namespace v2::rest {
using sensors::RoadFix;
using sensors::Coordinates;
constexpr unsigned limit=14400, valid_rest=1200, extra_rest=1380;
constexpr unsigned alerts[]={3600,7200,10800,11400,12000,12600,13200,13500,13800,14100,14400};
inline double distance(Coordinates a,Coordinates b)
{
    return .011132*std::hypot(std::remainder(double(a.lon)-b.lon,3.6e9)*
        std::cos(a.lat*1.745329252e-9),double(a.lat)-b.lat);
}
struct Stats { int sum{}; unsigned count{}; };
struct Saved {
    uint32_t signature{},seq{},utc{},rtc{};
    Mode mode=Idle;
    bool uncertain{},learning{},automatic{};
    uint32_t drive{},rest{},gap{},short_stop{},creep{},margin{},serial{};
    double metres{};
    Coordinates anchor{};
    Entry entries[10]{};
    Stats stats[6]{};
    uint32_t changes{},archived{},crc{};
};
struct Rules {
    Saved db{};
    RoadFix previous{};
    unsigned rest_ms{};
    int64_t quiet{},motion{},slow{},fast{},normal{},popup{};
    Coordinates still{},origin{};
    double travel{};
    bool stopped{},locked{},suspect{},dirty{},stationary_move{};
    unsigned last_mark{};
    void transition(Mode m) {
        db.mode=m; ++db.serial; dirty=true;
    }
    void finish(Mode m) {
        db.drive=db.gap=db.short_stop=db.creep=0;
        db.metres=0;
        db.uncertain=false;
        last_mark=0; popup=0;
        transition(m);
    }
    void clear_motion() { motion=slow=fast=normal=0; travel=0; suspect=false; }
    void reset_evidence() { previous={}; stationary_move=false; quiet=0; stopped=false; clear_motion(); }
    void advance(unsigned dt,int64_t now,RoadFix f)
    {
        auto &s=db;
        const bool fresh=f.ms>0 && f.ms<=now && now-f.ms<=3500 && f.kmh>=0 && f.kmh<=252;
        locked=fresh;
        const bool broken=dt>5 || !fresh || (previous.ms && (f.ms-previous.ms>3500 || f.ms<previous.ms));
        if (s.mode==Drive || s.mode==Park) s.drive=std::min<uint32_t>(604800u,s.drive+dt);
        if (broken) {
            reset_evidence();
            if (s.mode==Drive || s.mode==Park) {
                s.gap+=dt;
                if (s.mode==Park) { s.rest=0; s.uncertain=true; transition(Drive); }
            }
        } else if (f.ms>previous.ms) {
            const bool suspect_before=suspect;
            const double elapsed=previous.ms?(f.ms-previous.ms)*.001:0;
            if (s.mode==Drive && elapsed && f.kmh>=1) {
                s.metres+=(f.kmh+previous.kmh)*elapsed/7.2;
                if (f.kmh<5) s.creep+=dt;
            }
            if (f.kmh<1) {
                if (!quiet || distance(still,f.point)>20) { quiet=f.ms; still=f.point; }
            } else quiet=0;
            stopped=quiet && f.ms-quiet>=30000;
            if (f.kmh>=1) {
                if (!motion) { motion=f.ms; origin=f.point; }
                if (elapsed && previous.kmh>=1) travel+=elapsed*(f.kmh+previous.kmh)/7.2;
            } else clear_motion();
            auto hold=[&](int64_t &start,float speed) {
                if (f.kmh<speed) start=0;
                else if (!start) start=f.ms;
                return start?f.ms-start:int64_t(0);
            };
            const auto at2=hold(slow,2),at3=hold(normal,3),at5=hold(fast,5);
            const double shift=motion?distance(origin,f.point):0;
            const bool leaving=s.mode==Park || s.mode==Extra || s.mode==Done;
            const bool drift=leaving && distance(s.anchor,f.point)>=15;
            const bool away=drift && stationary_move && s.mode==Park;
            stationary_move=drift;
            const bool moves=away || (motion && ((at5>=3000 && shift>=3) ||
                (at2>=5000 && shift>=5) || (f.ms-motion>=10000 && shift>=5) ||
                (travel>=10 && shift>=8)));
            const bool start=(f.kmh>=10 && at5>=3000 && shift>=5) || (at3>=5000 && shift>=15);
            suspect=motion || drift;
            if ((s.mode==Idle && (start || (motion && f.ms-motion>=10000 && shift>=12))) || (leaving && moves)) {
                if (s.mode==Park) s.short_stop+=s.rest;
                else {
                    s.drive=motion?unsigned((f.ms-motion)/1000):0;
                    s.metres=travel;
                }
                s.rest=0;
                transition(Drive);
                quiet=0; stopped=false; stationary_move=false; clear_motion();
            } else if (s.mode==Drive && stopped) {
                s.anchor=still;
                s.rest=unsigned((f.ms-quiet)/1000);
                rest_ms=unsigned((f.ms-quiet)%1000);
                transition(Park);
            } else if ((s.mode==Park || s.mode==Extra) && !suspect && elapsed>0) {
                // Count fresh stationary evidence only. A suspected start at
                // 19:59 cannot trigger a reset while awaiting confirmation.
                if (!suspect_before) rest_ms+=unsigned(f.ms-previous.ms);
                s.rest=std::min<uint32_t>(extra_rest,s.rest+rest_ms/1000);
                rest_ms%=1000;
                if (s.mode==Park && s.rest>=valid_rest) finish(Extra);
                if (s.mode==Extra && s.rest>=extra_rest) transition(Done);
            }
            previous=f;
        }
        const unsigned value=s.drive+(s.automatic?s.margin:0);
        for (auto mark:alerts) if (mark>last_mark && value>=mark && s.drive) {
            popup=now+30000; last_mark=mark; dirty=true;
        }
    }
    bool adjust(Action a,int delta,unsigned why,uint32_t serial,uint32_t utc)
    {
        auto &s=db;
        if (serial!=s.serial || !locked || !stopped || suspect || why>=6) return false;
        if (a==ToggleLearning) { s.learning=!s.learning; dirty=true; return true; }
        if (a==ToggleMargin) { s.automatic=!s.automatic; dirty=true; return true; }
        if (a==ResetLearning) { for (auto &v:s.stats) v={}; s.margin=0; dirty=true; return true; }
        if (a==Restart && !(s.mode==Park || s.mode==Extra)) return false;
        if (a==Driving && (s.mode==Extra || s.mode==Done || delta< -int(s.drive) ||
            delta>604800-int(s.drive) || (s.drive>=limit && int(s.drive)+delta<int(limit)))) return false;
        if (a==Resting && (s.mode!=Park || delta< -int(s.rest) || int(s.rest)+delta>=int(valid_rest))) return false;
        if (a==Restart) delta=int(valid_rest)-int(s.rest);
        s.entries[s.changes%10]={utc,s.drive,s.rest,uint32_t(s.metres),s.gap,s.short_stop,s.creep,delta,uint8_t(a),uint8_t(why)};
        ++s.changes;
        if (a==Driving) {
            s.drive=unsigned(int(s.drive)+delta);
            if (s.mode==Idle && s.drive) { s.anchor=previous.point; s.rest=0; transition(Park); }
            if (s.learning && std::abs(delta)<=600 && delta && why!=5) {
                auto &v=s.stats[why];
                if (v.count>=20) {v.count/=2; v.sum/=2;}
                v.sum+=delta; ++v.count;
                if (v.count>=5 && v.sum>0)
                    s.margin=std::max<uint32_t>(s.margin,std::min<uint32_t>(120u,unsigned(v.sum)/v.count));
            }
        } else if (a==Resting) s.rest=unsigned(int(s.rest)+delta);
        else { s.rest=valid_rest; finish(Done); }
        dirty=true; ++s.serial;
        return true;
    }
};
}
