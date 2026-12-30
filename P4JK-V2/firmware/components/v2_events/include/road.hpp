#pragma once
#include <cstdint>
extern "C" { extern volatile unsigned v2_dsi_short; }
namespace v2::road {
struct Row {
    uint64_t boot;
    uint32_t ms, free[3], largest[3], underruns;
    int16_t cpu[2], hz10, speed10;
    uint8_t zoom, lanes, flags, fix, sats, step, reset, version;
    uint32_t lost, checksum;
};
static_assert(sizeof(Row)==64);
inline uint32_t sum(const Row &r)
{
    uint32_t hash=2166136261u;
    auto *p=reinterpret_cast<const unsigned char *>(&r);
    for (unsigned i=0;i<60;i++) hash=(hash^p[i])*16777619u;
    return hash;
}
void save(const Row &r);
void clear();
Row previous();
}
