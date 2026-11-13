// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <GPURenderPass.h>

namespace MetalClearElision {
// Both672-byte V2 descriptions exist in source builds: the original has two
// reserved words; the binning extension names word0 as flags (bit0) and keeps
// word1 reserved. Do not require the uncommitted extension to build the
// committed Metal adapter, or accept unknown words in either description.
template<class Pass> inline auto validReserved(const Pass &p,int) -> decltype(p.flags,bool()) {
    return !(p.flags&~uint32_t(1)) && !p.reserved;
}
template<class Pass> inline bool validReserved(const Pass &p,long) {
    return !p.reserved[0] && !p.reserved[1];
}
// This only classifies unused clear operations. It does not make MSAA a
// supported GMEM pass: the backend's RenderPass::valid stays single-sample.
// Encoder construction already checked backing ownership, aliasing and clear
// values. Keep its original operations for commit-time resource validation.
inline bool multisampleColorPass(const GPU::RenderPass::Description &p) {
    using namespace GPU;
    if(!p.registry || p.version!=RenderPass::Version || !validReserved(p,0) ||
       !p.width || !p.height || p.width>MaxTextureDimension || p.height>MaxTextureDimension ||
       !p.colorMask || p.colorMask>255)return false;
    uint32_t samples=0;
    for(unsigned i=0;i<QGPU_COLOR_TARGET_COUNT;++i) {
        const auto &a=p.colors[i];const auto &t=a.texture;
        if(!(p.colorMask&(1u<<i))) {
            const RenderPass::Attachment empty{};
            if(__builtin_memcmp(&a,&empty,sizeof(a)))return false;
            continue;
        }
        uint64_t bytes=0;
        if(!t.resource || t.width!=p.width || t.height!=p.height || (t.samples!=2 && t.samples!=4) ||
           (samples && samples!=t.samples) || t.layers || t.layerStride || t.cube || t.mipLevels || t.swizzle || t.depth ||
           !Shader::renderableColorFormat(t.format) || Shader::formatBytes(t.format)<4 ||
           !Shader::textureBytes(t,bytes) || a.load>RenderPass::Clear || a.store!=RenderPass::Discard)return false;
        if(a.load!=RenderPass::Clear && (a.clear[0] || a.clear[1] || a.clear[2] || a.clear[3]))return false;
        samples=t.samples;
    }
    return samples!=0;
}
// The prefix contains only the encoder's validated load-action clears. Any
// recorded draw, tile dispatch, barrier or visibility initialization after
// drawBegin keeps the original GPU operations. Eligible entries still retain
// their original CPU reference validation and lifetime. Scope fences follow.
inline uint64_t emptyDiscardPrefix(const GPU::RenderPass::Description &pass,
    uint64_t begin,uint64_t drawBegin,uint64_t end,bool depthStencil,uint32_t resolveMask) {
    if(depthStencil || resolveMask || begin>=drawBegin || drawBegin!=end ||
        (!GPU::RenderPass::valid(pass) && !multisampleColorPass(pass)))return 0;
    bool clear=false;
    for(unsigned i=0;i<QGPU_COLOR_TARGET_COUNT;++i)if(pass.colorMask&(1u<<i)) {
        if(pass.colors[i].store!=GPU::RenderPass::Discard)return 0;
        clear|=pass.colors[i].load==GPU::RenderPass::Clear;
    }
    return clear?drawBegin-begin:0;
}
}
