#include <metal_stdlib>
using namespace metal;
#include "GPUPlaneCopyParameters.inc"

kernel void plane_copy_from_linear_1(device const uint *source [[buffer(0)]],
    device uint *destination [[buffer(1)]],constant CopyParameters &p [[buffer(2)]],
    uint i [[thread_position_in_grid]]) {
    const uint flags=2u;
    const uint cpp=1u;
#include "PlaneCopyBody.inc"
}

kernel void plane_copy_from_linear_2(device const uint *source [[buffer(0)]],
    device uint *destination [[buffer(1)]],constant CopyParameters &p [[buffer(2)]],
    uint i [[thread_position_in_grid]]) {
    const uint flags=2u;
    const uint cpp=2u;
#include "PlaneCopyBody.inc"
}

kernel void plane_copy_from_linear_4(device const uint *source [[buffer(0)]],
    device uint *destination [[buffer(1)]],constant CopyParameters &p [[buffer(2)]],
    uint i [[thread_position_in_grid]]) {
    const uint flags=2u;
    const uint cpp=4u;
#include "PlaneCopyBody.inc"
}

kernel void plane_copy_from_linear_8(device const uint *source [[buffer(0)]],
    device uint *destination [[buffer(1)]],constant CopyParameters &p [[buffer(2)]],
    uint i [[thread_position_in_grid]]) {
    const uint flags=2u;
    const uint cpp=8u;
#include "PlaneCopyBody.inc"
}

kernel void plane_copy_from_linear_16(device const uint *source [[buffer(0)]],
    device uint *destination [[buffer(1)]],constant CopyParameters &p [[buffer(2)]],
    uint i [[thread_position_in_grid]]) {
    const uint flags=2u;
    const uint cpp=16u;
#include "PlaneCopyBody.inc"
}

