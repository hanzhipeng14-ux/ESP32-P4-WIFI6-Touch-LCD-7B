#include "map_decode.hpp"
#include <cstring>
#include <cstdlib>
#include "esp_rom_crc.h"
#include "miniz.h"
namespace v2::maps {
namespace {
uint32_t be(const uint8_t *p)
{
    return uint32_t(p[0])<<24 | uint32_t(p[1])<<16 | unsigned(p[2])<<8 | p[3];
}
int paeth(int a,int b,int c)
{
    int x=abs(b-c),y=abs(a-c),z=abs(a+b-2*c);
    return x<=y && x<=z?a:y<=z?b:c;
}
}
bool unpack(uint8_t *data,size_t size,void *scratch,Raster &r,uint8_t *fast)
{
    static_assert(sizeof(tinfl_decompressor)<=16*1024);
    constexpr uint8_t sig[]={137,80,78,71,13,10,26,10};
    if (size<45 || size>input_limit || memcmp(data,sig,8)) return false;
    size_t total=0;
    unsigned channels=0;
    bool end=false;
    r={};
    for (size_t pos=8;size-pos>=12;) {
        auto *tag=data+pos+4;
        size_t n=be(tag-4);
        if (n>size-pos-12) return false;
        auto *p=tag+4;
        if (esp_rom_crc32_le(0,tag,n+4)!=be(p+n)) return false;
        if (pos==8) {
            if (memcmp(tag,"IHDR",4) || n!=13 || be(p)!=256 || be(p+4)!=256 || p[10] || p[11] || p[12]) return false;
            r.bits=p[8]; r.type=p[9];
            if (r.bits!=8 && !((r.type==3 || !r.type) && (r.bits==1 || r.bits==2 || r.bits==4))) return false;
            switch (r.type) {
            case 0: case 3: channels=1; break;
            case 2: channels=3; break;
            case 4: channels=2; break;
            case 6: channels=4; break;
            default: return false;
            }
        } else if (!memcmp(tag,"PLTE",4)) {
            if (n>768 || n%3) return false;
            r.colors=n/3;
            for (unsigned i=0;i<r.colors;++i) {
                memcpy(r.palette[i],p+3*i,3);
                r.palette[i][3]=255;
            }
        } else if (!memcmp(tag,"tRNS",4)) {
            if (r.type==3) {
                if (n>r.colors) return false;
                for (unsigned i=0;i<n;++i) r.palette[i][3]=p[i];
            } else if ((r.type==0 && n==2) || (r.type==2 && n==6)) {
                for (unsigned i=0;i<channels;++i) r.palette[0][i]=p[2*i+1];
                r.palette[0][3]=1;
            } else return false;
        } else if (!memcmp(tag,"IDAT",4)) {
            memmove(data+total,p,n);
            total+=n;
        } else if (!memcmp(tag,"IEND",4)) { end=n==0; break; }
        else if (!(tag[0]&32)) return false;
        pos+=12+n;
    }
    if (!total || !end) return false;
    // 16 KiB inflater plus up to 256 rows of 257 bytes for indexed PNG.
    if (fast && channels==1) scratch=fast;
    auto *state=static_cast<tinfl_decompressor *>(scratch);
    tinfl_init(state);
    r.row=static_cast<uint8_t *>(scratch)+16*1024;
    r.stride=1+32*r.bits*channels;
    size_t len=256*r.stride,actual=len;
    if (tinfl_decompress(state,data,&total,r.row,r.row,&actual,
        TINFL_FLAG_PARSE_ZLIB_HEADER|TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF)!=TINFL_STATUS_DONE || actual!=len)
        return false;
    for (unsigned y=0;y<256;++y) {
        auto *p=r.row+r.stride*y;
        unsigned filter=*p++;
        if (filter>4) return false;
        if (!filter) continue;
        for (unsigned x=0;x<r.stride-1;++x) {
            int a=x>=channels?p[x-channels]:0;
            int b=y?(p-r.stride)[x]:0;
            int c=y && x>=channels?(p-r.stride)[x-channels]:0;
            p[x]+=filter==1?a:filter==2?b:filter==3?(a+b)/2:paeth(a,b,c);
        }
    }
    return true;
}
bool composite(const Raster &r,uint8_t *dst,bool overlay,unsigned &changed)
{
    changed=0;
    for (unsigned y=0;y<256;++y) {
        const auto *p=r.row+y*r.stride+1;
        for (unsigned x=0;x<256;++x,dst+=3) {
            const auto mask=(1u<<r.bits)-1;
            unsigned i=(p[x*r.bits/8]>>(8-r.bits-(x*r.bits%8)))&mask;
            uint8_t mono[3]{};
            const uint8_t *rgb;
            unsigned alpha=255;
            if (r.type==3) {
                if (i>=r.colors) return false;
                rgb=r.palette[i]; alpha=rgb[3];
            } else if (r.type==0 || r.type==4) {
                if (r.type==4) { i=p[2*x]; alpha=p[2*x+1]; }
                else if (r.palette[0][3] && i==r.palette[0][0]) alpha=0;
                memset(mono,i*255/mask,3);
                rgb=mono;
            } else {
                rgb=p+x*(r.type==6?4:3);
                if (r.type==6) alpha=rgb[3];
                else if (r.palette[0][3] && !memcmp(rgb,r.palette[0],3)) alpha=0;
            }
            if (overlay && !alpha) continue;
            // Give label strokes full contrast; keep antialiasing on faint edges.
            if (overlay && alpha>115) alpha=255;
            bool different=false;
            for (int c=0;c<3;++c) {
                const unsigned bg=overlay?dst[c]:255;
                const uint8_t value=(rgb[2-c]*alpha+bg*(255-alpha)+127)/255;
                different|=value!=bg;
                dst[c]=value;
            }
            changed+=different;
        }
    }
    return true;
}
}
