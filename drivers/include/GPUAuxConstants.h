// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// Compiler-generated, immutable data only. Offsets are dwords, except bytes.
// A5xx embeds 64-bit UBO pointers in its ordinary constant register file.
#define QGPU_MAX_AUX_BYTES 8192u
#define QGPU_MAX_AUX_RANGES 8u
typedef struct QGPUAuxRange { uint32_t source, destination, words; } QGPUAuxRange;
typedef struct QGPUAuxConstants {
    uint32_t bytes, pointerBase, pointerCount, constantIndex, rangeCount;
    QGPUAuxRange ranges[QGPU_MAX_AUX_RANGES];
} QGPUAuxConstants;

#ifdef __cplusplus
namespace GPU { namespace AuxConstants {
inline bool overlaps(uint32_t a,uint32_t n,uint32_t b,uint32_t m) {
    return n && m && (a>=b?a-b<m:b-a<n);
}
template<class P> inline bool valid(const P &p,uint32_t prefix) {
    const auto &a=p.aux;
    if(p.constlen>128 || a.bytes>QGPU_MAX_AUX_BYTES || (a.bytes&3) ||
        a.rangeCount>QGPU_MAX_AUX_RANGES || a.pointerCount>(p.ubo.mask?9u:2u))return false;
    if(!a.bytes && (a.constantIndex || a.rangeCount || (!p.ubo.mask && (a.pointerBase || a.pointerCount))))return false;
    if(!a.pointerCount && (a.pointerBase || a.constantIndex))return false;
    const uint32_t table=((a.pointerCount+1)&~1u)*2,limit=p.constlen*4;
    if(a.pointerCount && ((!a.bytes && !p.ubo.mask) || (a.bytes && a.constantIndex>=a.pointerCount) || (a.pointerBase&3) ||
        a.pointerBase>limit || table>limit-a.pointerBase || a.pointerBase<prefix ||
        overlaps(a.pointerBase,table,p.driverBase,p.driverCount) ||
        overlaps(a.pointerBase,table,p.immediateBase,p.immediateCount)))return false;
    // Ranges are copied into the complete direct constant packet. They need
    // vec4 alignment, not fd5 indirect constant-BO upload alignment.
    for(unsigned i=0;i<QGPU_MAX_AUX_RANGES;++i) {
        const auto &r=a.ranges[i];
        if(i>=a.rangeCount) {if(r.source || r.destination || r.words)return false;continue;}
        if(!r.words || (r.source&3) || (r.destination&3) || (r.words&3) ||
            r.source>a.bytes/4 || r.words>a.bytes/4-r.source ||
            r.destination>limit || r.words>limit-r.destination || r.destination<prefix ||
            overlaps(r.destination,r.words,p.driverBase,p.driverCount) ||
            overlaps(r.destination,r.words,p.immediateBase,p.immediateCount) ||
            overlaps(r.destination,r.words,a.pointerBase,table))return false;
        for(unsigned j=0;j<i;++j)
            if(overlaps(r.destination,r.words,a.ranges[j].destination,a.ranges[j].words))return false;
    }
    if(p.ubo.rangeCount>8 || p.ubo.rangeCount+a.rangeCount>8)return false;
    for(unsigned i=0;i<p.ubo.rangeCount;++i) {
        const auto &r=p.ubo.ranges[i];
        if(overlaps(r.destination,r.words,p.driverBase,p.driverCount) ||
            overlaps(r.destination,r.words,p.immediateBase,p.immediateCount) ||
            overlaps(r.destination,r.words,a.pointerBase,table))return false;
        for(unsigned j=0;j<a.rangeCount;++j)
            if(overlaps(r.destination,r.words,a.ranges[j].destination,a.ranges[j].words))return false;
        for(unsigned j=0;j<i;++j)
            if(overlaps(r.destination,r.words,p.ubo.ranges[j].destination,p.ubo.ranges[j].words))return false;
    }
    if(a.pointerCount && p.ubo.mask) {
        const auto count=32u-unsigned(__builtin_clz(p.ubo.mask));
        if(count>a.pointerCount || (a.bytes && a.constantIndex<count))return false;
    }
    return !a.bytes || a.pointerCount || a.rangeCount;
}
} }
#endif
