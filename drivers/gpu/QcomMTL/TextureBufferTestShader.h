// SPDX-License-Identifier: BSD-2-Clause
#pragma once

inline constexpr char TextureBufferTestShader[]=R"MSL(
#include <metal_stdlib>
using namespace metal;
kernel void texture_buffer_copy(texture_buffer<uint> source [[texture(0)]],
    texture_buffer<uint,access::write> destination [[texture(1)]],
    device uint4 *output [[buffer(0)]], uint i [[thread_position_in_grid]]) {
    uint width=source.get_width();
    uint index=i==0u?0u:i==1u?width-1u:i==2u?width:0xffffffffu;
    uint4 value=source.read(index);
    output[i]=value;
    destination.write(value^uint4(0xdeadbeefu),index);
}
kernel void texture_buffer_width(texture_buffer<uint> source [[texture(0)]],device uint *output [[buffer(0)]]) {
    output[0]=source.get_width();
}
)MSL";
