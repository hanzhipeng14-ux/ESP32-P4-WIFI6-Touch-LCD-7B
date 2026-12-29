#pragma once
namespace v2::maps {
constexpr int zoom=13, side=256, limit=36;
constexpr int rotation_radius=620; // 583 px half diagonal plus 24 px per-axis tracking drift.
static_assert(2*rotation_radius<=5*side && limit>=6*6);
static_assert(rotation_radius*rotation_radius>536*536+302*302);
enum class Style : unsigned char { Vector, Satellite, Terrain };
inline const char *layer(Style style,bool labels)
{
    if (style==Style::Satellite) return labels?"cia":"img";
    if (style==Style::Terrain) return labels?"cta":"ter";
    return labels?"cva":"vec";
}
struct Tile { int x,y,left,top,z; };
struct Camera { double x,y; int z; };
inline int world(int z) { return side<<z; }
Camera project(double lon,double lat,int z);
Camera move(Camera c,int ax,int ay,int bx,int by,int z);
int plan(Camera c,Tile (&tiles)[limit],bool rotate=false);
}
