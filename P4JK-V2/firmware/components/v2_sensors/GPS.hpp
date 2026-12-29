#pragma once
#include "Detection.hpp"
namespace v2::sensors {
struct GPS {
    Values values{};
    uint16_t valid{};
    Fix fix{};
    int64_t rmc_utc_us{};
    unsigned frames{}, rejected{}, n{};
    char line[152]{};
    bool feed(char c, int64_t ms);
    void expire(int64_t ms);
private:
    bool parse(int64_t ms);
};
}
