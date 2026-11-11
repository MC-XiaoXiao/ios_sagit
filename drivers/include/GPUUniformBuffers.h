// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

#define QGPU_MAX_UNIFORM_RANGES 8u
// All offsets/counts are dwords. Actual resource addresses are kernel-owned.
typedef struct QGPUUniformRange { uint32_t buffer,source,destination,words; } QGPUUniformRange;
typedef struct QGPUUniformConstants {
    uint32_t mask,flagBase,rangeCount;
    QGPUUniformRange ranges[QGPU_MAX_UNIFORM_RANGES];
} QGPUUniformConstants;

static inline uint32_t qgpu_uniform_memory_words(uint32_t base,uint32_t mask) {
    // Reserve a vec4 for the per-binding eligibility mask. A5xx indirect
    // constant uploads need the following promotion region aligned to 64B.
    return mask?(base+4u+15u)&~15u:base;
}

#ifdef __cplusplus
namespace GPU { namespace UniformBuffers {
constexpr uint32_t PolicySelector=0x1009,PolicyVersion=1;
constexpr uint32_t StatisticsSelector=0x100a;
struct Statistics {
    uint32_t version=1,bytes=sizeof(Statistics);
    uint64_t bindings=0,fallbacks=0,ranges=0,stagedBytes=0;
};
static_assert(sizeof(Statistics)==40,"owned uniform submission statistics");
constexpr uint32_t StageBytes=4096,ConstantBytes=2048,MaxScratchBytes=16*1024*1024;
struct StageLayout {uint32_t offset=0,bytes=0;};
struct JobLayout {StageLayout stages[3];uint32_t total=0,bytes=0;};
inline bool layout(uint32_t existing,uint32_t stages,JobLayout &out) {
    out={};if(existing>MaxScratchBytes || stages>7)return false;
    JobLayout next;next.total=existing;
    for(unsigned stage=0;stage<3;++stage)if(stages&(1u<<stage)) {
        const auto offset=next.total?((next.total+StageBytes-1)&~(StageBytes-1)):StageBytes;
        if(offset>MaxScratchBytes-StageBytes)return false;
        next.stages[stage]={offset,StageBytes};next.total=offset+StageBytes;next.bytes+=StageBytes;
    }
    out=next;return true;
}
template<class P> inline bool valid(const P &p,uint32_t base,uint32_t prefix) {
    const auto &u=p.ubo;
    if(u.mask>255 || (u.mask&~p.bufferMask) || (u.mask&p.writeMask) || u.rangeCount>QGPU_MAX_UNIFORM_RANGES ||
        (u.mask?(u.flagBase!=base || prefix!=qgpu_uniform_memory_words(base,u.mask)):
            (u.flagBase || u.rangeCount)))return false;
    for(unsigned i=0;i<QGPU_MAX_UNIFORM_RANGES;++i) {
        const auto &r=u.ranges[i];
        if(i>=u.rangeCount){if(r.buffer || r.source || r.destination || r.words)return false;continue;}
        if(r.buffer>=8 || !(u.mask&(1u<<r.buffer)) || !r.words ||
            ((r.source|r.destination|r.words)&15) || r.source>UINT32_MAX/4 ||
            r.words>UINT32_MAX/4-r.source || r.destination<prefix ||
            r.destination>p.constlen*4 || r.words>p.constlen*4-r.destination)return false;
    }
    return true;
}
} }
#endif
