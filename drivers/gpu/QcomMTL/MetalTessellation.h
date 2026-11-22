// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <GPUShaderInterface.h>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace GPU::MetalTessellation {
constexpr uint32_t ControlPoints=3, MaxFactor=16, MaxPatchEnd=1u<<24;
constexpr uint32_t VertexAttribute=0;
constexpr uint32_t VertexBuffer=QGPU_METAL_BUFFER_BINDING_COUNT-1;

struct TriangleFactors { uint16_t edge[3], inside; };
struct Vertex { float barycentric[3], patch; };
struct PatchReferences {
    uint32_t patch, controlPoints[ControlPoints];
};
static_assert(sizeof(PatchReferences)==16);

enum class FactorResult { Draw, Culled, Unsupported };

inline float halfValue(uint16_t bits) {
    _Float16 value;
    memcpy(&value,&bits,sizeof(bits));
    return float(value);
}

inline FactorResult uniformTriangleFactor(const TriangleFactors &factors, float scale, unsigned maximum,
    bool powerOfTwo, unsigned &segments) {
    const float effectiveScale=float(static_cast<_Float16>(scale));
    float edge[3];
    for(unsigned i=0;i<3;++i) {
        edge[i]=halfValue(factors.edge[i])*effectiveScale;
        if(!(edge[i]>0))return FactorResult::Culled;
    }
    const float inside=halfValue(factors.inside)*effectiveScale;
    const float uniform=edge[0];
    if(edge[1]!=uniform || edge[2]!=uniform || inside!=uniform || !std::isfinite(uniform) ||
        uniform<1 || uniform>maximum || uniform!=std::floor(uniform))return FactorResult::Unsupported;
    segments=unsigned(uniform);
    if(powerOfTwo && (segments&(segments-1)))return FactorResult::Unsupported;
    return FactorResult::Draw;
}

inline Vertex *expandTriangle(unsigned segments, uint32_t patch, bool clockwise, Vertex *out) {
    const float inverse=1.0f/float(segments);
    const auto vertex=[=](unsigned x,unsigned y) {
        return Vertex{{float(segments-x-y)*inverse,float(x)*inverse,float(y)*inverse},float(patch)};
    };
    const auto triangle=[&](Vertex a,Vertex b,Vertex c) {
        *out++=a;
        *out++=clockwise?c:b;
        *out++=clockwise?b:c;
    };
    for(unsigned y=0;y<segments;++y)for(unsigned x=0;x<segments-y;++x) {
        triangle(vertex(x,y),vertex(x+1,y),vertex(x,y+1));
        if(x+1<segments-y)triangle(vertex(x+1,y),vertex(x+1,y+1),vertex(x,y+1));
    }
    return out;
}
}
