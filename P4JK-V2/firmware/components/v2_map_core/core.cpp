#include "map_core.hpp"
#include <cmath>
namespace v2::maps {
Camera move(Camera c,int ax,int ay,int bx,int by,int z)
{
    double w=world(z);
    double x=c.x+(ax-512.0)/world(c.z)-(bx-512)/w;
    double y=c.y+(ay-278.0)/world(c.z)-(by-278)/w;
    return {x-std::floor(x),std::fmax(278/w,std::fmin(1-278/w,y)),z};
}
Camera project(double lon,double lat,int z)
{
    constexpr double pi=3.141592653589793;
    lat=std::fmax(-85.05112878,std::fmin(85.05112878,lat));
    return move({(lon+180)/360,(1-std::asinh(std::tan(lat*pi/180))/pi)/2,z},0,0,0,0,z);
}
int plan(Camera c,Tile (&tiles)[limit])
{
    const int count=1<<c.z;
    int ox=int(std::round(c.x*world(c.z)))-512;
    int oy=int(std::round(c.y*world(c.z)))-278;
    auto distance=[](Tile t) { int x=t.left+128-512,y=t.top+128-278; return x*x+y*y; };
    int n=0;
    for (int y=oy>0?oy/side:0;y<count && y*side<oy+556;++y) {
        for (int x=int(std::floor(double(ox)/side));x*side<ox+1024;++x) {
            Tile t{(x+count)%count,y,x*side-ox,y*side-oy,c.z};
            int k=n++;
            while (k && distance(t)<distance(tiles[k-1])) { tiles[k]=tiles[k-1]; --k; }
            tiles[k]=t;
        }
    }
    return n;
}
}
