// SPDX-License-Identifier: BSD-2-Clause
#pragma once

static constexpr char TessellationTestShader[] = R"MSL(
#include <metal_stdlib>
using namespace metal;

[[patch(triangle, 3)]]
vertex float4 patch_position(float3 coordinate [[position_in_patch]], uint patch [[patch_id]]) {
    float x = -0.9 + 1.8 * coordinate.y + 0.9 * coordinate.z + float(patch) - 3.0;
    float y = -0.9 + 1.8 * coordinate.z + 3.0 * coordinate.x * coordinate.y;
    return float4(x, y, 0, 1);
}

fragment float4 patch_color() {
    return float4(0.25, 0.5, 0.75, 1);
}
)MSL";
