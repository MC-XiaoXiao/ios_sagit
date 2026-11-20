// SPDX-License-Identifier: BSD-2-Clause
#include <metal_stdlib>
using namespace metal;

struct IndirectLimits {
    uint localX;
    uint localY;
    uint localZ;
    uint maxGroupsX;
    uint maxGroupsYZ;
    uint maxTotalGroups;
};

// Record words and immutable limits match GPUIndirectDispatch.h. Only the
// driver binds the actual job-private record. Snapshot each count once and
// publish only a geometry that satisfies the same limits as a direct dispatch.
kernel void prepare_indirect_dispatch(device const uint *arguments [[buffer(0)]],
    device uint *record [[buffer(1)]], constant IndirectLimits &limits [[buffer(2)]]) {
#include "IndirectDispatchPrepare.inc"
}
