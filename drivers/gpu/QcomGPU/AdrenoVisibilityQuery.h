// SPDX-License-Identifier: MIT
// A5xx sample capture/accumulation follows Mesa 24.3.4 fd5_query.c,
// Copyright (c) 2017 Rob Clark. See tools/gpu-compiler/NOTICE.txt.
#pragma once
#include "AdrenoSubmit.h"
#include <GPUVisibilityQueries.h>
#include <A5xxRegs.h>
namespace Adreno {
class VisibilityQuery {
    Encoder &e;uint64_t scratch,result;
    GPU::Result sample(uint64_t address) {
        const uint32_t destination[]={uint32_t(address),uint32_t(address>>32)},event=0x15; // ZPASS_DONE
        if(e.reg(REG_A5XX_RB_SAMPLE_COUNT_CONTROL,A5XX_RB_SAMPLE_COUNT_CONTROL_COPY)!=GPU::Result::Success ||
            e.regs(REG_A5XX_RB_SAMPLE_COUNT_ADDR_LO,destination,2)!=GPU::Result::Success ||
            e.packet(0x46,&event,1)!=GPU::Result::Success)return GPU::Result::NoResources;
        return GPU::Result::Success;
    }
public:
    VisibilityQuery(Encoder &encoder,uint64_t privateScratch,uint64_t destination):e(encoder),scratch(privateScratch),result(destination){}
    bool valid() const {
        return !(scratch&15) && !(result&7) && deviceRange(scratch,GPU::Visibility::ScratchBytes) &&
            deviceRange(result,GPU::Visibility::ResultBytes) &&
            (result>=scratch?result-scratch>=GPU::Visibility::ScratchBytes:scratch-result>=GPU::Visibility::ResultBytes);
    }
    GPU::Result begin() {return valid()?sample(scratch):GPU::Result::Invalid;}
    GPU::Result end() {
        if(!valid())return GPU::Result::Invalid;
        const auto stop=scratch+16;
        // RB capture is asynchronous. The sentinel and wait are the exact
        // fd5_query completion protocol, not a CPU guess or admission stamp.
        const uint32_t sentinel[]={uint32_t(stop),uint32_t(stop>>32),UINT32_MAX,UINT32_MAX};
        if(e.packet(0x3d,sentinel,4)!=GPU::Result::Success || e.packet(0x12,nullptr,0)!=GPU::Result::Success ||
            sample(stop)!=GPU::Result::Success)return GPU::Result::NoResources;
        const uint32_t wait[]={0x14,uint32_t(stop),uint32_t(stop>>32),UINT32_MAX,UINT32_MAX,16};
        const uint32_t sum[]={uint32_t((1u<<29)|(1u<<30)|4u),uint32_t(result),uint32_t(result>>32),
            uint32_t(result),uint32_t(result>>32),uint32_t(stop),uint32_t(stop>>32),uint32_t(scratch),uint32_t(scratch>>32)};
        if(e.packet(0x3c,wait,6)!=GPU::Result::Success || e.packet(0x73,sum,9)!=GPU::Result::Success ||
            e.packet(0x12,nullptr,0)!=GPU::Result::Success ||
            e.reg(REG_A5XX_RB_SAMPLE_COUNT_CONTROL,0)!=GPU::Result::Success)return GPU::Result::NoResources;
        // Do not leave a DMA-capable RB capture address armed after this
        // job's private scratch can retire. Later unrelated ZPASS events
        // must not write through the stale context register.
        return GPU::Result::Success;
    }
};
}
