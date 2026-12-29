#include "GPS.hpp"
#include <cassert>
#include <cstdio>
#include <cmath>
using v2::sensors::GPS;
static void feed(GPS &gps,const char *body,int64_t ms,bool corrupt=false)
{
    unsigned sum=0;
    gps.feed('$',ms);
    for (;*body;++body) { sum^=*body; gps.feed(*body,ms); }
    char tail[6];
    std::snprintf(tail,sizeof(tail),"*%02X\r\n",sum^unsigned(corrupt));
    for (auto c:tail) if (c) gps.feed(c,ms);
}
int main()
{
    using namespace v2::sensors;
    GPS receiver{};
    feed(receiver,"GNRMC,123456.00,A,3000.000,S,12000.000,W,10,90,010125,,,A",1000);
    assert(receiver.fix.fixed && receiver.values.latitude_e7==-300000000);
    assert(receiver.rmc_utc_us==1735734896000000LL);
    assert(receiver.values.longitude_e7==-1200000000);
    assert(std::abs(receiver.values.speed_mps-5.14444f)<0.001f);
    feed(receiver,"GNGGA,123456,3000.000,S,12000.000,W,1,09,0.8,52.4,M,4.2,M,,",1100);
    assert(receiver.values.satellites==9 && receiver.valid&Altitude);
    feed(receiver,"GPGSV,1,1,01,12,23,319,40",1200);
    assert(receiver.fix.points==1 && receiver.fix.sky[0].azimuth==319);
    feed(receiver,"GNRMC,123457,V,,,,,,,010125,,,N",2000,true);
    assert(receiver.rejected==1 && receiver.fix.fixed);
    feed(receiver,"GNRMC,123457,V,,,,,,,010125,,,N",2100);
    assert(!receiver.fix.fixed && !(receiver.valid&Latitude));
    assert(!receiver.rmc_utc_us);
    receiver.expire(6500);
    assert(!receiver.valid && !receiver.fix.points);
}
