// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
// shortcut: a swap is drawn from its own layers only, a layer it leaves out goes dark; keep the last ones if a screen flickers.
// One premultiplied BGRA layer drawn over an opaque canvas: nearest-neighbour scaling, clipped to both sides.
struct PongRect {uint32_t x,y,w,h;};
// The background a single whole-screen layer may lie on for a plain copy: none given, or opaque black (bit 31 of the updated layers).
static inline bool pong_plain_background(uint32_t updated,uint32_t color) {return color==(updated>>31?0xff000000U:0U);}
static inline bool pong_blend_layer(uint32_t *canvas,uint32_t width,uint32_t height,const uint8_t *pixels,uint64_t bytes,uint64_t stride,
                                    uint32_t srcWidth,uint32_t srcHeight,PongRect src,PongRect dst) {
    if(!canvas || !pixels || (stride&3) || !src.w || !src.h || !dst.w || !dst.h || src.x>=srcWidth || src.y>=srcHeight ||
       src.w>srcWidth-src.x || src.h>srcHeight-src.y || stride<(uint64_t)srcWidth*4 || srcHeight>bytes/stride)return false;
    for(uint32_t row=0;row<dst.h && dst.y<height && row<height-dst.y;++row) {
        const uint32_t *in=reinterpret_cast<const uint32_t *>(pixels+(src.y+(uint64_t)row*src.h/dst.h)*stride)+src.x;
        uint32_t *out=canvas+(uint64_t)(dst.y+row)*width+dst.x;
        for(uint32_t column=0;column<dst.w && dst.x<width && column<width-dst.x;++column) {
            const uint32_t p=in[(uint64_t)column*src.w/dst.w],keep=255-(p>>24);
            if(!keep){out[column]=p;continue;}
            uint32_t mixed=0xff000000U;
            for(unsigned shift=0;shift<24;shift+=8) {
                const uint32_t c=((p>>shift)&255)+(((out[column]>>shift)&255)*keep+127)/255;
                mixed|=(c>255?255:c)<<shift;
            }
            out[column]=mixed;
        }
    }
    return true;
}
