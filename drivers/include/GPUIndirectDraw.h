// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "GPUShaderProtocol.h"

namespace GPU::IndirectDraw {
constexpr unsigned PrimitivesBytes=4*sizeof(uint32_t),IndexedBytes=5*sizeof(uint32_t);
enum class Result { Empty, Draw, Invalid };

inline unsigned argumentBytes(bool indexed) {return indexed?IndexedBytes:PrimitivesBytes;}

inline bool argumentRange(uint64_t length,uint64_t backingOffset,uint64_t offset,bool indexed) {
    const auto bytes=argumentBytes(indexed);
    return (offset&3)==0 && (backingOffset&3)==0 && backingOffset<=UINT32_MAX-bytes &&
        offset<=UINT32_MAX-bytes-backingOffset && range(length,offset,bytes);
}

// The argument words come from one completed GPU copy, never from a mapping
// owned by the application. The template carries an entire index-buffer view.
inline Result resolve(Shader::Draw &draw,const uint32_t (&words)[5]) {
    if(!words[0] || !words[1])return Result::Empty;
    draw.count=words[0];draw.instances=words[1];
    if(draw.indexSize) {
        if(draw.indexSize!=2 && draw.indexSize!=4)return Result::Invalid;
        const uint64_t skipped=uint64_t(words[2])*draw.indexSize, bytes=uint64_t(draw.count)*draw.indexSize;
        if(!range(draw.indices.bytes,skipped,bytes) || skipped+bytes>UINT32_MAX-draw.indices.offset)
            return Result::Invalid;
        draw.indices.offset+=uint32_t(skipped);draw.indices.bytes=uint32_t(bytes);
        __builtin_memcpy(&draw.baseVertex,&words[3],sizeof(draw.baseVertex));
        draw.baseInstance=words[4];
    } else {
        draw.start=words[2];draw.baseInstance=words[3];
    }
    return Shader::validDraw(draw)?Result::Draw:Result::Invalid;
}

inline bool vertexBindings(const Shader::Draw &draw,const Shader::Program &vertex) {
    const uint64_t elements=draw.indexSize?0:uint64_t(draw.start)+draw.count;
    const uint64_t instances=uint64_t(draw.baseInstance)+draw.instances;
    uint32_t fetch=0;
    // The kernel still checks indexed vertex fetches against a second
    // immutable index snapshot made after all actual GPU producers retire.
    if(!(draw.indexSize?Shader::vertexLayout(vertex,draw,fetch):Shader::vertexFootprint(vertex,draw,elements,fetch)))return false;
    for(unsigned i=0;i<Shader::MaxBindings;++i)if((vertex.bufferMask|fetch)&(1u<<i)) {
        uint64_t needed=0;
        if(!Shader::bindingBytes(vertex,i,elements,instances,needed) || !draw.buffers[i].resource || needed>draw.buffers[i].bytes)return false;
    }
    return true;
}
}
