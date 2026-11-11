// SPDX-License-Identifier: MIT
// A540 allocation/register model follows Mesa 24.3.4 ir3_get_private_mem()
// and fd5_emit_shader_obj() (Freedreno, Rob Clark and contributors).
#pragma once
#include <GPUUserProtocol.h>
#include <GPUShaderInterface.h>

namespace GPU { namespace PrivateMemory {
constexpr uint32_t Alignment=512, FibersPerSP=1024, SPCores=4;
constexpr uint64_t LiveLimit=uint64_t(QGPU_MAX_PRIVATE_BYTES)*FibersPerSP*SPCores*MaxJobs;
struct Plan {uint32_t perFiber=0,perSP=0,bytes=0,parameter=0,size=0;};
inline bool plan(uint32_t stage,uint32_t perFiber,Plan &out) {
    out={};
    if(stage>2 || (perFiber && (perFiber>QGPU_MAX_PRIVATE_BYTES || perFiber%Alignment)))return false;
    if(!perFiber)return true;
    const auto perSP=(perFiber*FibersPerSP+PageBytes-1)&~(PageBytes-1);
    out={perFiber,perSP,perSP*SPCores,(perFiber>>9)|((perSP>>11)<<8),perSP>>12};
    return true;
}
struct Layout {uint32_t offset=0,bytes=0,total=0;};
inline bool append(uint32_t existing,uint32_t perFiber,Layout &out) {
    out={};Plan p;
    if(!plan(0,perFiber,p) || existing>MaxBufferBytes)return false;
    if(!perFiber){out.total=existing;return true;}
    const auto offset=existing?((existing+PageBytes-1)&~(PageBytes-1)):PageBytes;
    if(offset>MaxBufferBytes || p.bytes>MaxBufferBytes-offset)return false;
    out={offset,p.bytes,offset+p.bytes};return true;
}
// VS and FS can be live together. Never alias their per-SP banks, even when
// compute/raster boundaries are serialized in the same native submission.
struct Request {
    uint32_t perFiber[3]{};
    bool include(uint32_t stage,uint32_t bytes) {
        Plan p;if(!plan(stage,bytes,p))return false;
        if(bytes>perFiber[stage])perFiber[stage]=bytes;return true;
    }
    uint64_t bytes() const {
        uint64_t total=0;for(auto size:perFiber)total+=uint64_t(size)*FibersPerSP*SPCores;return total;
    }
};
struct JobLayout {Layout stages[3];uint32_t bytes=0,total=0;};
inline bool layout(uint32_t existing,const Request &request,JobLayout &out) {
    out={};JobLayout next;next.total=existing;
    for(unsigned stage=0;stage<3;++stage) {
        if(!append(next.total,request.perFiber[stage],next.stages[stage]))return false;
        next.total=next.stages[stage].total;next.bytes+=next.stages[stage].bytes;
    }
    out=next;return true;
}
} }
