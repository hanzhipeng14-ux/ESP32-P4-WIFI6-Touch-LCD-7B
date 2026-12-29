#pragma once
namespace v2::maps {
constexpr int zoom=13, side=256, limit=20;
struct Tile { int x,y,left,top; };
int plan(double lon,double lat,Tile (&tiles)[limit]);
}
