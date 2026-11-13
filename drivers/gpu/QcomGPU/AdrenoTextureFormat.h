// SPDX-License-Identifier: MIT
// A5xx formats from Mesa24.3.4 a5xx.xml / fd5_format.c.
// Copyright (c)2016 Rob Clark; see tools/gpu-compiler/NOTICE.txt.
#pragma once
#include <GPUShaderProtocol.h>
namespace Adreno {
inline uint32_t astcTextureFormat(uint32_t format) {
    switch(GPU::Shader::linearFormat(format)) {
        case GPU::Shader::ASTC4x4:return 0xc1;
        case GPU::Shader::ASTC5x5:return 0xc3;
        case GPU::Shader::ASTC6x6:return 0xc5;
        case GPU::Shader::ASTC8x8:return 0xc8;
        case GPU::Shader::ASTC10x10:return 0xcc;
        case GPU::Shader::ASTC12x12:return 0xce;
        case GPU::Shader::ASTC5x4:return 0xc2;
        case GPU::Shader::ASTC6x5:return 0xc4;
        case GPU::Shader::ASTC8x5:return 0xc6;
        case GPU::Shader::ASTC8x6:return 0xc7;
        case GPU::Shader::ASTC10x5:return 0xc9;
        case GPU::Shader::ASTC10x6:return 0xca;
        case GPU::Shader::ASTC10x8:return 0xcb;
        case GPU::Shader::ASTC12x10:return 0xcd;
        default:return 0;
    }
}
inline uint32_t compressedTextureFormat(uint32_t format) {
    using namespace GPU::Shader;
    switch(linearFormat(format)) {
        case ETC2RGB8:return 0xb0;
        case ETC2RGB8A1:return 0xb2;
        case EACRGBA8:return 0xb1;
        case EACR11Unorm:return 0xad;
        case EACR11Snorm:return 0xae;
        case EACRG11Unorm:return 0xab;
        case EACRG11Snorm:return 0xac;
        default:return astcTextureFormat(format);
    }
}
// Missing components are logical sampled channels, independent of bytes per
// compressed block. Apply this after the caller's view swizzle.
inline uint32_t textureChannel(uint32_t format,unsigned channel) {
    using namespace GPU::Shader;
    const unsigned count=format==EACR11Unorm || format==EACR11Snorm?1:
        format==EACRG11Unorm || format==EACRG11Snorm || format==RG32Float?2:
        linearFormat(format)==ETC2RGB8?3:4;
    if(channel>=count)return channel==3?5:4;
    return channel;
}
}
