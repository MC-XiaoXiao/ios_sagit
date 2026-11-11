// SPDX-License-Identifier: MIT
#pragma once
#include "AdrenoSubmit.h"
#include <GPUShaderProtocol.h>

namespace Adreno {
struct UniformRangePlan {
    uint32_t packet[3]{};
    uint64_t source=0,destination=0;
    uint32_t bytes=0,clearBytes=0;
    bool active=false;
};
inline unsigned uniformPhysicalSlot(unsigned stage,unsigned logical) {
    return logical+(stage==GPU::Shader::Fragment?QGPU_FRAGMENT_BUFFER_BASE:0);
}
inline void uniformRangePacket(const GPU::Shader::Program &program,const QGPUUniformRange &range,
    uint64_t source,uint32_t (&packet)[3]) {
    const unsigned block=program.stage==GPU::Shader::Compute?13:program.stage==GPU::Shader::Vertex?8:12;
    packet[0]=range.destination/4|(2u<<16)|(block<<18)|((range.words/4)<<22);
    packet[1]=uint32_t(source)|1u;packet[2]=uint32_t(source>>32);
}
// Addresses and lengths have already been authorized and retained by native
// admission. CPU code only plans GPU reads; it never snapshots source bytes.
template<class Bindings> inline bool planUniformRange(const GPU::Shader::Program &program,unsigned index,
    const Bindings &bindings,uint32_t allowed,uint64_t scratch,uint32_t capacity,UniformRangePlan &out) {
    out={};
    if(!GPU::Shader::validInterface(program) || index>=program.ubo.rangeCount)return false;
    const auto &range=program.ubo.ranges[index];
    if(!(allowed&(1u<<range.buffer)))return true;
    const unsigned slot=uniformPhysicalSlot(program.stage,range.buffer);
    const uint64_t offset=uint64_t(range.source)*4,wanted=uint64_t(range.words)*4;
    const uint64_t base=bindings.addresses[slot],length=bindings.bytes[slot];
    uint64_t source=0,bytes=0;
    if(offset<length) {
        if(base>UINT64_MAX-offset)return false;
        source=base+offset;bytes=length-offset;if(bytes>wanted)bytes=wanted;
        // Only complete words are consumed by the promoted 32-bit loads.
        bytes&=~uint64_t(3);
        if(bytes && ((source&3) || !deviceRange(source,bytes)))return false;
    }
    out.active=true;
    if(bytes==wanted && !(source&15)) {uniformRangePacket(program,range,source,out.packet);return true;}
    const uint64_t destination=uint64_t(range.destination)*4;
    if(capacity<GPU::UniformBuffers::StageBytes || (scratch&(GPU::PageBytes-1)) ||
        destination>GPU::UniformBuffers::ConstantBytes || wanted>GPU::UniformBuffers::ConstantBytes-destination ||
        !deviceRange(scratch,GPU::UniformBuffers::StageBytes) ||
        (bytes && source<scratch+GPU::UniformBuffers::StageBytes && scratch<source+bytes))return false;
    out.source=source;out.bytes=uint32_t(bytes);out.destination=scratch+destination;out.clearBytes=uint32_t(wanted);
    uniformRangePacket(program,range,out.destination,out.packet);return true;
}
template<class Bindings> inline bool uniformPointer(const GPU::Shader::Program &program,unsigned logical,
    const Bindings &bindings,uint64_t zero,uint64_t &out) {
    out=0;if(logical>=8)return false;
    if(!(program.ubo.mask&(1u<<logical)))return true;
    const auto slot=uniformPhysicalSlot(program.stage,logical);
    const uint64_t address=bindings.addresses[slot],bytes=bindings.bytes[slot];
    // Guarded invalid reads may still issue an offset-zero instruction. An
    // absent/short binding therefore uses an owned read-only zero word.
    if(bytes<4){out=zero;return !(zero&3) && deviceRange(zero,4);}
    if((address&3) || !deviceRange(address,bytes))return false;
    out=address;return true;
}
}
