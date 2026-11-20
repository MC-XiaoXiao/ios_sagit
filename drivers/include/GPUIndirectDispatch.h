// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <GPUShaderProtocol.h>

namespace GPU { namespace IndirectDispatch {
constexpr uint32_t ArgumentBytes=3*sizeof(uint32_t);
constexpr uint32_t ScratchOffset=2816;
constexpr uint32_t ResultSelector=0x100f;

// Family fences report physical completion. This queue-owned result reports
// a rejected grid to its Metal command buffer without faulting the device.
struct RetiredResult { uint64_t token=0;uint32_t invalidGrid=0,reserved=0; };
static_assert(sizeof(RetiredResult)==16,"indirect result ABI");
class Results {
    RetiredResult entries[MaxJobs]{};
    unsigned next=0;
public:
    void append(uint64_t token,bool invalidGrid) {
        entries[next]={token,uint32_t(invalidGrid),0};next=(next+1)%MaxJobs;
    }
    bool copy(uint64_t token,RetiredResult &out) const {
        if(!token)return false;
        for(const auto &entry:entries)if(entry.token==token){out=entry;return true;}
        return false;
    }
};

inline bool argumentRange(uint64_t length,uint64_t base,uint64_t offset) {
    constexpr uint64_t last=uint64_t(UINT32_MAX)+1-ArgumentBytes;
    return GPU::range(length,offset,ArgumentBytes) && base<=last &&
        offset<=last-base && !((base|offset)&3u);
}
inline bool validArguments(const Shader::Binding &arguments,uint64_t length) {
    return arguments.resource && !arguments.reserved && arguments.bytes==ArgumentBytes &&
        argumentRange(length,0,arguments.offset);
}

// Passed to the trusted one-invocation shader as immutable GPU constants.
struct Limits { uint32_t localX,localY,localZ,maxGroupsX,maxGroupsYZ,maxTotalGroups; };
static_assert(sizeof(Limits)==24,"indirect preparation parameter layout");

// Each job owns one record. Every dispatch waits for its consumer before
// reusing it. The validation error persists for the duration of the job.
struct alignas(64) Record {
    uint32_t geometry[QGPU_DISPATCH_CONSTANT_WORDS];
    uint32_t groups[3],dimensions,active,error;
    alignas(64) uint32_t driver[32];
};
static_assert(__builtin_offsetof(Record,groups)==64 && __builtin_offsetof(Record,active)==80 &&
    __builtin_offsetof(Record,error)==84 && __builtin_offsetof(Record,driver)==128 && sizeof(Record)==256,
    "indirect preparation shader and packet layout");
static_assert(QGPU_DISPATCH_CONSTANT_BASE%16==0 && QGPU_DISPATCH_CONSTANT_WORDS==16 && ScratchOffset%64==0,
    "A5xx indirect constants load a complete aligned 64-byte bank");

inline bool limits(const Shader::Dispatch &d,const Shader::Program &p,Limits &out) {
    uint64_t elements=0;unsigned dimensions=0;
    if(d.tileDimensions || d.groups[0]!=1 || d.groups[1]!=1 || d.groups[2]!=1 ||
        d.grid[0] || d.grid[1] || d.grid[2] || !Shader::dispatchFootprint(d,p,elements,dimensions))return false;
    out={d.local[0],d.local[1],d.local[2],Shader::MaxComputeGroups,
        (p.flags&QGPU_VARIABLE_LOCAL_SIZE)?Shader::MaxComputeGroups:1u,
        uint32_t(Shader::MaxComputeInvocations/(uint64_t(d.local[0])*d.local[1]*d.local[2]))};
    for(unsigned i=0;i<Shader::MaxBindings;++i)if(p.bufferMask&(1u<<i)) {
        uint64_t minimum=0;
        if(!Shader::bindingBytes(p,i,elements,0,minimum) || d.buffers[i].bytes<minimum)return false;
        if(!(p.flags&QGPU_BOUNDED_BUFFERS) && minimum) {
            const auto groups=uint32_t(d.buffers[i].bytes/minimum);
            if(out.maxGroupsX>groups)out.maxGroupsX=groups;
        }
    }
    return true;
}
} }
