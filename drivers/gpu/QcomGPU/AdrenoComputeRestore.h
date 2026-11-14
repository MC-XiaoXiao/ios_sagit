// SPDX-License-Identifier: MIT
#pragma once
#include <GPUUserProtocol.h>

namespace Adreno { namespace ComputeRestore {
struct Span {const uint32_t *words;uint32_t count;};
struct Target {uint32_t *words;uint32_t capacity,count;};
// Two CP-only clocks in the existing private progress page. The helper
// overwrites Last on every execution; its initial caller writes InitialEnd
// after returning. Last>InitialEnd proves a later helper execution.
constexpr uint32_t WitnessOffset=96,WitnessBytes=16;
struct Registration {uint32_t streams=0,words=0,checkpoints=0;}; // Encoded descriptors, not helper executions.

// A540 PFP 005ff112 calls the compute helpers through internal ME opcode8.
// ME 005ff066 does not implement the PFP-only mode/skip/draw-state packets.
// Input is the kernel encoder's immutable state, never untrusted user PM4.
inline uint32_t parity(uint32_t value) {return (~__builtin_popcount(value))&1;}
inline GPU::Result packet(const uint32_t *words,uint32_t left,uint32_t &size,bool &keep) {
    if(!left)return GPU::Result::Invalid;
    const uint32_t h=words[0],kind=h>>28;
    const uint32_t n=h&(kind==4?0x7f:0x3fff);
    if(n>=left)return GPU::Result::Invalid;
    size=n+1;keep=true;
    if(kind==4) {
        const uint32_t reg=(h>>8)&0x3ffff;
        if(!n || reg>0x40000-n || h!=(0x40000000|n|(parity(n)<<7)|(reg<<8)|(parity(reg)<<27)))return GPU::Result::Invalid;
        return GPU::Result::Success;
    }
    const uint32_t op=(h>>16)&0x7f;
    if(kind!=7 || h!=(0x70000000|n|(parity(n)<<15)|(op<<16)|(parity(op)<<23)))return GPU::Result::Invalid;
    if(op==0x26)return n?GPU::Result::Invalid:GPU::Result::Success;
    if(op==0x30)return n<3?GPU::Result::Invalid:GPU::Result::Success;
    keep=false;
    if(op==0x6c && n==5 && words[1]==1 && !words[2] && !words[3] && !words[4] && !words[5])return GPU::Result::Success;
    if(op==0x1d && n==1 && !words[1])return GPU::Result::Success;
    if(op==0x43 && n==3 && words[1]==(1u<<18) && !words[2] && !words[3])return GPU::Result::Success;
    return GPU::Result::Invalid;
}
inline bool overlaps(const uint32_t *a,uint32_t ac,const uint32_t *b,uint32_t bc) {
    if(!ac || !bc)return false;
    const uintptr_t ab=reinterpret_cast<uintptr_t>(a),bb=reinterpret_cast<uintptr_t>(b);
    const uintptr_t ae=ab+uint64_t(ac)*4,be=bb+uint64_t(bc)*4;
    return ae<ab || be<bb || (ab<be && bb<ae);
}
// Common shader/descriptor setup plus this region's constants and geometry.
// Exclude uniform staging and every EXEC_CS; replay must not repeat writes or
// launch a second dispatch. This does not save waves or workgroup progress.
// Captured loads still reference the original IB's uploaded shader objects;
// its owner must retain that IB and every bound mapping at the same IOVAs.
inline GPU::Result measure(Span common,Span region,uint32_t capacity,uint32_t &count) {
    count=0;
    if(!common.count || !region.count)return GPU::Result::Invalid;
    const Span parts[]={common,region};uint32_t total=0;
    for(const auto &part:parts) {
        if(part.count && !part.words)return GPU::Result::Invalid;
        for(uint32_t at=0;at<part.count;) {
            uint32_t size=0;bool keep=false;
            auto result=packet(part.words+at,part.count-at,size,keep);
            if(result!=GPU::Result::Success)return result;
            if(keep) {
                if(size>capacity-total)return GPU::Result::NoResources;
                total+=size;
            }
            at+=size;
        }
    }
    if(!total)return GPU::Result::Invalid;
    count=total;return GPU::Result::Success;
}
inline GPU::Result capture(Span common,Span region,Target &out) {
    out.count=0;uint32_t total=0;
    auto result=measure(common,region,out.capacity,total);
    if(result!=GPU::Result::Success)return result;
    if(!out.words)return GPU::Result::Invalid;
    const Span parts[]={common,region};
    for(const auto &part:parts)if(overlaps(out.words,total,part.words,part.count))return GPU::Result::Invalid;
    // Validate every packet and capacity before changing any destination word.
    uint32_t written=0;
    for(const auto &part:parts)for(uint32_t at=0;at<part.count;) {
        uint32_t size=0;bool keep=false;packet(part.words+at,part.count-at,size,keep);
        if(keep)for(uint32_t i=0;i<size;++i)out.words[written++]=part.words[at+i];
        at+=size;
    }
    out.count=written;return GPU::Result::Success;
}
}} // namespace Adreno::ComputeRestore
