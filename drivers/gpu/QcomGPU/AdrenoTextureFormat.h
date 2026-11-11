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
}
