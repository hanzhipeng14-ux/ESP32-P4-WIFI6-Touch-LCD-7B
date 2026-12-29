#include "map_core.hpp"
#include <cmath>
namespace v2::maps {
int plan(double lon,double lat,Tile (&tiles)[limit])
{
    constexpr double pi=3.141592653589793;
    constexpr int count=1<<zoom, world=side*count;
    if (!std::isfinite(lat) || !std::isfinite(lon) || std::abs(lat)>90 || std::abs(lon)>180) return 0;
    lat=std::fmax(-85.05112878,std::fmin(85.05112878,lat));
    int ox=int(std::round((lon+180)/360*world))-512;
    int oy=int(std::round((1-std::asinh(std::tan(lat*pi/180))/pi)*world/2))-260;
    auto distance=[](Tile t) { int x=t.left+128-512,y=t.top+128-260; return x*x+y*y; };
    int n=0;
    for (int y=oy>0?oy/side:0;y<count && y*side<oy+520;++y) {
        for (int x=int(std::floor(double(ox)/side));x*side<ox+1024;++x) {
            Tile t{(x+count)%count,y,x*side-ox,y*side-oy};
            int k=n++;
            while (k && distance(t)<distance(tiles[k-1])) { tiles[k]=tiles[k-1]; --k; }
            tiles[k]=t;
        }
    }
    return n;
}
}
