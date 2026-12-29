#pragma once
#include <cstdint>
#include "esp_err.h"
#include <cstddef>
namespace v2::maps {
constexpr size_t input_limit=320*1024, scratch_size=257*1024+16*1024;
struct Raster { uint8_t *row; unsigned bits,type,stride; uint8_t palette[256][4]; unsigned colors; };
// Consumes input in place. Raster borrows scratch until the next decode.
esp_err_t jpeg_tile(const uint8_t *data,size_t size,uint8_t *dst);
bool unpack(uint8_t *data,size_t size,void *scratch,Raster &r,uint8_t *fast=nullptr);
bool composite(const Raster &r,uint8_t *bgr,bool overlay,unsigned &changed);
}
