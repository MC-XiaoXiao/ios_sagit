// SPDX-License-Identifier: MIT
// A5xx binning state follows Mesa Freedreno, Rob Clark (MIT).
// See tools/gpu-compiler/NOTICE.txt for the permission notice and source pin.
#pragma once
#include "AdrenoSubmit.h"
#include <A5xxRegs.h>

namespace Adreno {
constexpr uint32_t GMEMDrawPhaseOffset=48;
// CPU encodes different immutable IBs for binning and tile rendering. Neither
// IB predicates DRAW packets or changes executable memory while the GPU runs.
__attribute__((noinline,minsize)) inline GPU::Result gmemDraw(Encoder &encoder,uint64_t scratch,
    uint32_t *draw,uint32_t words,bool prepass=false) {
    if(!draw || (words!=3 && words!=7) || !deviceRange(scratch,GPU::PageBytes))return GPU::Result::Invalid;
    if(prepass) {
        static constexpr uint32_t state[]={
            REG_A5XX_GRAS_CNTL,0,REG_A5XX_RB_RENDER_CONTROL0,0,REG_A5XX_RB_RENDER_CONTROL1,0,
            REG_A5XX_RB_RENDER_CNTL,8|A5XX_RB_RENDER_CNTL_BINNING_PASS|A5XX_RB_RENDER_CNTL_DISABLE_COLOR_PIPE,
            REG_A5XX_GRAS_SC_CNTL,8|A5XX_GRAS_SC_CNTL_BINNING_PASS,
            REG_A5XX_RB_FS_OUTPUT_CNTL,0,
            REG_A5XX_SP_FS_OUTPUT_CNTL,A5XX_SP_FS_OUTPUT_CNTL_DEPTH_REGID(252)|A5XX_SP_FS_OUTPUT_CNTL_SAMPLEMASK_REGID(252)};
        const auto status=encoder.packet(0x5c,state,sizeof(state)/sizeof(state[0]));
        if(status!=GPU::Result::Success)return status;
    }
    draw[0]=(draw[0]&~0x300u)|(prepass?0u:0x100u);
    return encoder.packet(0x38,draw,words);
}
}
