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
        default:return 0;
    }
}
}
