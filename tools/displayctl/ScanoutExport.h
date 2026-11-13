// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace ScanoutExport {
constexpr size_t MaxBytes=4*1024*1024,ChunkBytes=768,MaxReadBytes=64*ChunkBytes;
inline uint32_t crc32(const void *data,size_t bytes) {
    auto *p=static_cast<const uint8_t *>(data);uint32_t crc=~0u;
    for(size_t i=0;i<bytes;++i) {
        crc^=p[i];
        for(unsigned bit=0;bit<8;++bit)crc=(crc>>1)^(0xedb88320u&uint32_t(0-int32_t(crc&1)));
    }
    return ~crc;
}
inline bool range(size_t total,uint64_t offset,uint64_t count) {
    return total && total<=MaxBytes && count && count<=MaxReadBytes && offset<total && count<=total-offset;
}
inline bool decimal(const char *text,uint64_t &out) {
    if(!text || !*text)return false;
    uint64_t n=0;
    for(auto *p=text;*p;++p) {
        if(*p<'0' || *p>'9' || n>(UINT64_MAX-unsigned(*p-'0'))/10)return false;
        n=n*10+unsigned(*p-'0');
    }
    out=n;return true;
}
}
