#pragma once
namespace v2::maps {
constexpr int zoom=13, side=256, limit=20;
struct Tile { int x,y,left,top,z; };
struct Camera { double x,y; int z; };
inline int world(int z) { return side<<z; }
Camera project(double lon,double lat,int z);
Camera move(Camera c,int ax,int ay,int bx,int by,int z);
int plan(Camera c,Tile (&tiles)[limit]);
}
