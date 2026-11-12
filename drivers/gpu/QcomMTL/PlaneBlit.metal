#include <metal_stdlib>
using namespace metal;
#include "GPUPlaneCopyParameters.inc"

kernel void plane_copy_linear(device const uint *source [[buffer(0)]],
    device uint *destination [[buffer(1)]],constant CopyParameters &p [[buffer(2)]],
    uint i [[thread_position_in_grid]]) {
    const uint flags=0u;
    uint cpp=p.cpp;
#include "PlaneCopyBody.inc"
}

