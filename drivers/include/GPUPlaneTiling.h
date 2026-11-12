// SPDX-License-Identifier: MIT
#pragma once
#include "GPUUserProtocol.h"

namespace GPU { namespace Plane {
inline bool layout(uint32_t width,uint32_t height,uint32_t cpp,uint32_t pitch,uint32_t &bytes) {
    bytes=0;
    if(!width || !height || width>16384 || height>16384 ||
        (cpp!=1 && cpp!=2 && cpp!=4 && cpp!=8 && cpp!=16) ||
        !pitch || pitch>65536 || pitch%(64*cpp) || uint64_t(width)*cpp>pitch)return false;
    const uint64_t rows=cpp==1?32:16;
    const uint64_t owned=uint64_t(pitch)*((uint64_t(height)+rows-1)&~(rows-1));
    if(owned>MaxBufferBytes)return false;
    bytes=uint32_t(owned);return true;
}
// Only callers with a validated layout and an in-bounds pixel may use this
// arithmetic entry. The shared body is also compiled into the AOT shaders.
inline uint32_t offset(uint32_t x,uint32_t y,uint32_t cpp,uint32_t pitch) {
    using uint=uint32_t;
    uint result=0;
#include "GPUPlaneOffset.inc"
    return result;
}
inline bool pixel(uint32_t width,uint32_t height,uint32_t cpp,uint32_t pitch,
    uint32_t x,uint32_t y,uint32_t &out) {
    out=0;uint32_t bytes=0;
    if(!layout(width,height,cpp,pitch,bytes) || x>=width || y>=height)return false;
    const auto address=offset(x,y,cpp,pitch);
    if(address>bytes-cpp)return false;
    out=address;return true;
}
} }
