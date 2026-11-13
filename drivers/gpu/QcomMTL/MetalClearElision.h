// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <GPURenderPass.h>

namespace MetalClearElision {
// The prefix contains only the encoder's validated load-action clears. Any
// recorded draw, tile dispatch, barrier or visibility initialization after
// drawBegin keeps the original GPU operations. Eligible entries still retain
// their original CPU reference validation and lifetime. Scope fences follow.
inline uint64_t emptyDiscardPrefix(const GPU::RenderPass::Description &pass,
    uint64_t begin,uint64_t drawBegin,uint64_t end,bool depthStencil,uint32_t resolveMask) {
    if(depthStencil || resolveMask || begin>=drawBegin || drawBegin!=end ||
        !GPU::RenderPass::valid(pass))return 0;
    bool clear=false;
    for(unsigned i=0;i<QGPU_COLOR_TARGET_COUNT;++i)if(pass.colorMask&(1u<<i)) {
        if(pass.colors[i].store!=GPU::RenderPass::Discard)return 0;
        clear|=pass.colors[i].load==GPU::RenderPass::Clear;
    }
    return clear?drawBegin-begin:0;
}
}
