#include <metal_stdlib>
using namespace metal;

struct ResolveParameters {
    uint width;
    uint height;
    uint sourcePitch;
    uint destinationPitch;
    uint samples;
    uint depthFilter;
    uint depthPitch;
    uint stencilFilter;
    uint depthFormat;
};

kernel void resolve_depth(device const uint *source [[buffer(0)]],
                          device uint *destination [[buffer(1)]],
                          constant ResolveParameters &p [[buffer(3)]],
                          uint2 pixel [[thread_position_in_grid]]) {
    if (pixel.x >= p.width || pixel.y >= p.height) return;
    uint x=pixel.x,y=pixel.y,cpp=4u*p.samples,pitch=p.sourcePitch,result=0u;
#include "GPUPlaneOffset.inc"
    uint base = result / 4u;
    uint bits = source[base];
    float selected = as_type<float>(bits);
    for (uint sample = 1u; sample < p.samples; ++sample) {
        uint next = source[base + sample];
        float value = as_type<float>(next);
        if ((p.depthFilter == 1u && value < selected) || (p.depthFilter == 2u && value > selected)) {
            bits = next;
            selected = value;
        }
    }
    cpp=4u;pitch=p.destinationPitch;
#include "GPUPlaneOffset.inc"
    destination[result / 4u] = bits;
}

// One invocation owns both D16 lanes of a destination word. Preserve the
// unused right-hand lane at odd widths; adjacent invocations never race RMW.
kernel void resolve_depth16(device const uint *source [[buffer(0)]],
                            device uint *destination [[buffer(1)]],
                            constant ResolveParameters &p [[buffer(3)]],
                            uint2 word [[thread_position_in_grid]]) {
    if (word.x >= (p.width + 1u) / 2u || word.y >= p.height) return;
    uint x=word.x*2u,y=word.y,cpp=2u,pitch=p.destinationPitch,result=0u;
#include "GPUPlaneOffset.inc"
    uint index=result/4u;
    uint packed=destination[index];
    for (uint lane=0u;lane<2u;++lane) {
        x=word.x*2u+lane;
        if (x<p.width) {
            cpp=2u*p.samples;pitch=p.sourcePitch;
#include "GPUPlaneOffset.inc"
            uint base=result;
            uint selected=(source[base/4u]>>((base&3u)*8u))&65535u;
            for (uint sample=1u;sample<p.samples;++sample) {
                uint offset=base+sample*2u;
                uint value=(source[offset/4u]>>((offset&3u)*8u))&65535u;
                if ((p.depthFilter==1u && value<selected) || (p.depthFilter==2u && value>selected)) selected=value;
            }
            uint shift=lane*16u;
            packed=(packed&~(65535u<<shift))|(selected<<shift);
        }
    }
    destination[index]=packed;
}

kernel void resolve_stencil(device const uint *source [[buffer(0)]],
                            device uint *destination [[buffer(1)]],
                            device const uint *depth [[buffer(2)]],
                            constant ResolveParameters &p [[buffer(3)]],
                            uint2 word [[thread_position_in_grid]]) {
    if (word.x >= (p.width + 1u) / 2u || word.y >= (p.height + 1u) / 2u) return;
    uint x=word.x*2u,y=word.y*2u,cpp=1u,pitch=p.destinationPitch,result=0u;
#include "GPUPlaneOffset.inc"
    uint index = result / 4u;
    uint packed = destination[index];
    // Each invocation owns the complete destination word, including the
    // partial final2x2 pixel group. Its Morton low bits own exactly one raw
    // word, so neighboring invocations cannot race on stencil byte RMW.
    for (uint lane = 0u; lane < 4u; ++lane) {
        x=word.x*2u+(lane&1u);y=word.y*2u+(lane>>1u);
        if (x < p.width && y < p.height) {
            uint selectedSample = 0u;
            if (p.stencilFilter == 1u) {
                cpp=(p.depthFormat==52u?2u:4u)*p.samples;pitch=p.depthPitch;
#include "GPUPlaneOffset.inc"
                uint base = result;
                uint first=depth[base/4u];
                float selected = p.depthFormat==52u?float((first>>((base&3u)*8u))&65535u):as_type<float>(first);
                for (uint sample = 1u; sample < p.samples; ++sample) {
                    uint offset=base+sample*(p.depthFormat==52u?2u:4u);
                    uint bits=depth[offset/4u];
                    float value=p.depthFormat==52u?float((bits>>((offset&3u)*8u))&65535u):as_type<float>(bits);
                    if ((p.depthFilter == 1u && value < selected) || (p.depthFilter == 2u && value > selected)) {
                        selected = value;
                        selectedSample = sample;
                    }
                }
            }
            cpp=p.samples;pitch=p.sourcePitch;
#include "GPUPlaneOffset.inc"
            uint offset = result + selectedSample;
            uint value = (source[offset / 4u] >> ((offset & 3u) * 8u)) & 255u;
            uint shift = lane * 8u;
            packed = (packed & ~(255u << shift)) | (value << shift);
        }
    }
    destination[index] = packed;
}
