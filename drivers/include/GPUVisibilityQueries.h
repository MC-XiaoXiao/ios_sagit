// SPDX-License-Identifier: MIT
#pragma once
#include <GPUUserProtocol.h>
namespace GPU { namespace Visibility {
enum Mode : uint32_t {Disabled,Boolean,Counting};
constexpr uint32_t ResultBytes=8,ScratchBytes=32,ScratchAlignment=16;
inline bool valid(uint32_t mode,uint32_t resource,uint32_t offset,uint32_t bytes,uint32_t reserved) {
    if(!mode)return !resource && !offset && !bytes && !reserved;
    return mode<=Counting && resource && !(offset&7) && bytes==ResultBytes && !reserved && offset<=UINT32_MAX-ResultBytes;
}
struct Layout {uint32_t offset=0,total=0;};
inline bool layout(uint32_t existing,Layout &out) {
    out={};if(existing>MaxBufferBytes)return false;
    const auto first=existing<PageBytes?PageBytes:existing;
    const auto aligned=(uint64_t(first)+ScratchAlignment-1)&~uint64_t(ScratchAlignment-1);
    if(aligned>MaxBufferBytes-ScratchBytes)return false;
    out={uint32_t(aligned),uint32_t(aligned+ScratchBytes)};return true;
}
} }
