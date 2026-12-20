#pragma once
#include <cstdio>
#define ESP_LOGW(tag,msg) std::fprintf(stderr,"%s: %s\n",tag,msg)
