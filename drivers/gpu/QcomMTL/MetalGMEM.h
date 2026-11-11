// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <GPURenderPass.h>

namespace MetalGMEM {
enum Mode : uint32_t { Automatic=0,Bypass=1,Replay=2,Binned=3 };
enum Reason : uint32_t {
    Unsupported,ForcedBypass,Empty,Incompatible,CommandCapacity,ForcedReplay,
    ForcedBinning,ReplayAmplification,EdgeTransfer,ExternalTraffic,TileLifetime,
    ReasonCount
};
inline const char *reasonName(Reason reason) {
    const char *names[]={"unsupported","forced-bypass","empty","incompatible",
        "command-capacity","forced-replay","forced-binning","replay-amplification",
        "edge-transfer","external-traffic","tile-lifetime"};
    return reason<ReasonCount?names[reason]:"unknown";
}
struct Workload {
    uint32_t draws=0;
    uint64_t writeBytes=0,readBytes=0,vertices=0;
    // Scissors bound potential traffic, not measured coverage or GPU time.
    void add(const GPU::Shader::Draw &draw,uint32_t framebufferReadMask) {
        ++draws;vertices+=uint64_t(draw.count)*draw.instances;
        const uint64_t pixels=uint64_t(draw.scissor[2])*draw.scissor[3];
        for(unsigned i=0;i<QGPU_COLOR_TARGET_COUNT;++i) {
            const auto &target=GPU::Shader::colorTarget(draw,i);
            if(!target.resource)continue;
            const auto state=GPU::Shader::colorState(draw,i);
            const uint64_t bytes=pixels*GPU::Shader::formatBytes(target.format);
            if(state.writeMask)writeBytes+=bytes;
            if((framebufferReadMask&(1u<<i)) || (state.writeMask && state.blend))readBytes+=bytes;
        }
    }
};
struct Decision {
    Reason reason=Incompatible;
    bool tiled=false;
    uint32_t tiles=0;
    uint64_t loadBytes=0,storeBytes=0,clearBytes=0,discardBytes=0,rootWords=0;
};
inline Decision choose(const GPU::RenderPass::Description &pass,const Workload &work,
    Mode mode,uint32_t commandWords) {
    using namespace GPU::RenderPass;
    Decision out;
    if(mode==Bypass){out.reason=ForcedBypass;return out;}
    if(!work.draws){out.reason=Empty;return out;}
    TileLayout tile;
    if(!tileLayout(pass,tile))return out;
    out.tiles=tile.columns*tile.rows;out.rootWords=rootWords(pass,tile,work.draws);
    if(out.rootWords>commandWords){out.reason=CommandCapacity;return out;}
    for(unsigned i=0;i<QGPU_COLOR_TARGET_COUNT;++i)if(pass.colorMask&(1u<<i)) {
        const auto &a=pass.colors[i];
        const uint64_t bytes=uint64_t(pass.width)*pass.height*GPU::Shader::formatBytes(a.texture.format);
        if(a.load==Load)out.loadBytes+=bytes;
        if(a.load==Clear)out.clearBytes+=bytes;
        if(a.store==Store)out.storeBytes+=bytes;else out.discardBytes+=bytes;
    }
    if(mode==Replay || mode==Binned) {
        out.reason=mode==Binned?ForcedBinning:ForcedReplay;out.tiled=true;return out;
    }
    // A540's retained wallpaper capture took ~23ms when replayed over27
    // tiles. No measured A540 crossover or validated automatic VSC policy
    // exists yet. Automatic selection must not amplify geometry processing.
    if(out.tiles!=1){out.reason=ReplayAmplification;return out;}
    // The exact right-edge store needs a temporary resolve and2D copy.
    if((pass.width&31) && out.storeBytes){out.reason=EdgeTransfer;return out;}
    const uint64_t external=out.loadBytes+out.storeBytes;
    const uint64_t bypass=out.clearBytes+work.writeBytes+work.readBytes;
    if(bypass<=external){out.reason=ExternalTraffic;return out;}
    out.reason=TileLifetime;out.tiled=true;return out;
}
}
