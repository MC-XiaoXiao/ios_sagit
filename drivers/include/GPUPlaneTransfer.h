// SPDX-License-Identifier: MIT
#pragma once
#include "GPUShaderProtocol.h"
#include "GPUPlaneTiling.h"

namespace GPU { namespace Plane {
// GPU blits need logical row geometry even when the bytes are tiled. Keep
// the ordinary CPU textureTransfer entry strict; callers of this helper must
// route tagged storage through textureEndpoint and the GPU copy kernels.
inline bool transferGeometry(const Shader::Texture &t,uint64_t x,uint64_t y,uint64_t z,
    uint64_t width,uint64_t height,uint64_t depth,uint64_t pitch,uint64_t imagePitch,Shader::TextureTransfer &out) {
    Shader::TextureLayout layout;out={};
    if(!Shader::textureStorageLayout(t,layout,false))return false;
    auto logical=t;if(!logical.depth)logical.minSliceStride=0;
    return Shader::textureTransfer(logical,x,y,z,width,height,depth,pitch,imagePitch,out);
}
enum CopyFlag : uint32_t { SourceTiled=1,DestinationTiled=2 };
using uint=uint32_t;
#include "GPUPlaneCopyParameters.inc"
static_assert(sizeof(CopyParameters)==64,"plane-copy constant ABI");
struct Endpoint {
    Shader::Binding binding{};
    uint32_t pitch=0,x=0,y=0,cpp=0,bias=0;
    bool tiled=false;
};
struct CopyPlan {
    CopyParameters parameters{};
    Endpoint source{},destination{};
    bool snapshot=false;
};
// A full16MiB binding contains4,194,304 words.64-thread groups would
// require65,536 groups, one beyond the admitted A5xx one-dimensional count.
inline bool copyLaunch(uint32_t threads,uint32_t &groups,uint32_t &local) {
    groups=local=0;
    if(!threads || threads>MaxBufferBytes/4)return false;
    local=threads>64u*Shader::MaxComputeGroups?128u:64u;
    groups=(threads+local-1)/local;return groups<=Shader::MaxComputeGroups;
}
inline bool bufferEndpoint(uint32_t resource,uint64_t offset,uint64_t resourceBytes,uint64_t pitch,
    uint64_t width,uint64_t height,uint32_t cpp,Endpoint &out) {
    out={};
    if(!resource || !width || !height || width>16384 || height>16384 || resourceBytes>MaxBufferBytes ||
        (cpp!=1 && cpp!=2 && cpp!=4 && cpp!=8 && cpp!=16) || width>MaxBufferBytes/cpp || pitch<width*cpp)return false;
    const uint64_t row=width*cpp;
    if(height==1)pitch=row;
    if(pitch>UINT32_MAX || !stridedRange(resourceBytes,offset,row,pitch,height))return false;
    const uint64_t first=offset&~uint64_t(3),bias=offset&3;
    const uint64_t span=((height-1)*pitch+row+bias+3)&~uint64_t(3);
    if(!range(resourceBytes,first,span))return false;
    out={{resource,uint32_t(first),uint32_t(span),0},uint32_t(pitch),0,0,cpp,uint32_t(bias),false};return true;
}
// Both endpoints describe one selected mip/slice. Linear regions bake the
// origin into the bounded binding; tiled origins stay pixel coordinates for
// the word-owned GPU address conversion. Neither path maps CPU pixel bytes.
inline bool textureEndpoint(const Shader::Texture &t,uint64_t x,uint64_t y,
    uint64_t width,uint64_t height,Endpoint &out) {
    out={};uint64_t owned=0;uint32_t bytes=0;
    const auto cpp=Shader::formatBytes(t.format)*Shader::textureSamples(t);
    if(!width || !height || x>t.width || width>t.width-x || y>t.height || height>t.height-y ||
        t.layers || t.cube || t.depth || t.mipLevels>1)return false;
    if(Shader::planeFormat(t.format)) {
        if(!Shader::planeSize(t,t.format,owned) || !layout(t.width,t.height,cpp,t.pitch,bytes) || owned!=bytes)return false;
    } else {
        if(!Shader::colorFormat(t.format) || Shader::compressedFormat(t.format) || t.samples ||
            !Shader::textureSize(t,owned))return false;
        if(!Shader::textureTileMode(t))
            return range(MaxBufferBytes,t.offset,owned) &&
                bufferEndpoint(t.resource,uint64_t(t.offset)+y*t.pitch+x*cpp,uint64_t(t.offset)+owned,
                    t.pitch,width,height,cpp,out);
        if(!layout(t.width,t.height,cpp,t.pitch,bytes) || owned!=bytes)return false;
    }
    if(!range(MaxBufferBytes,t.offset,owned))return false;
    out={{t.resource,t.offset,bytes,0},t.pitch,uint32_t(x),uint32_t(y),cpp,0,true};return true;
}
inline bool copyPlan(const Endpoint &source,const Endpoint &destination,uint32_t width,uint32_t height,CopyPlan &out) {
    out={};
    if(!width || !height || !source.binding.resource || !destination.binding.resource || source.cpp!=destination.cpp ||
        !source.pitch || !destination.pitch || source.bias>3 || destination.bias>3 ||
        (source.cpp!=1 && source.cpp!=2 && source.cpp!=4 && source.cpp!=8 && source.cpp!=16) ||
        ((source.binding.offset|destination.binding.offset|source.binding.bytes|destination.binding.bytes)&3) ||
        !source.binding.bytes || !destination.binding.bytes || source.binding.reserved || destination.binding.reserved ||
        !range(MaxBufferBytes,source.binding.offset,source.binding.bytes) ||
        !range(MaxBufferBytes,destination.binding.offset,destination.binding.bytes))return false;
    const auto cpp=source.cpp;
    const uint32_t groupWidth=cpp<4?2:1,groupHeight=cpp==1?2:1,wordsPerGroup=cpp<4?1:cpp/4;
    uint64_t columns=1,threads=destination.binding.bytes/4;
    if(destination.tiled) {
        columns=(uint64_t(destination.x)+width+groupWidth-1)/groupWidth-destination.x/groupWidth;
        const auto rows=(uint64_t(destination.y)+height+groupHeight-1)/groupHeight-destination.y/groupHeight;
        threads=columns*rows*wordsPerGroup;
    }
    if(!threads || threads>MaxBufferBytes/4)return false;
    out.source=source;out.destination=destination;
    out.parameters={width,height,cpp,(source.tiled?SourceTiled:0u)|(destination.tiled?DestinationTiled:0u),
        source.pitch,destination.pitch,source.x,source.y,destination.x,destination.y,source.bias,destination.bias,
        uint32_t(columns),uint32_t(threads),0,0};
    const auto &a=source.binding,&b=destination.binding;
    out.snapshot=a.resource==b.resource && uint64_t(a.offset)<uint64_t(b.offset)+b.bytes && uint64_t(b.offset)<uint64_t(a.offset)+a.bytes;
    return true;
}
inline bool toBuffer(const Shader::Texture &source,uint64_t x,uint64_t y,uint64_t width,uint64_t height,
    uint32_t resource,uint64_t offset,uint64_t resourceBytes,uint64_t pitch,CopyPlan &out) {
    out={};Endpoint from,to;
    return textureEndpoint(source,x,y,width,height,from) &&
        bufferEndpoint(resource,offset,resourceBytes,pitch,width,height,from.cpp,to) &&
        copyPlan(from,to,uint32_t(width),uint32_t(height),out);
}
inline bool fromBuffer(uint32_t resource,uint64_t offset,uint64_t resourceBytes,uint64_t pitch,
    const Shader::Texture &destination,uint64_t x,uint64_t y,uint64_t width,uint64_t height,CopyPlan &out) {
    out={};Endpoint from,to;
    return textureEndpoint(destination,x,y,width,height,to) &&
        bufferEndpoint(resource,offset,resourceBytes,pitch,width,height,to.cpp,from) &&
        copyPlan(from,to,uint32_t(width),uint32_t(height),out);
}
// A constrained clear fills a bounded linear GPU temporary, then uses the
// same word-owned conversion as an upload. No CPU pixel contents are needed.
inline bool clearBytes(const Shader::Texture &destination,uint64_t width,uint64_t height,uint32_t &bytes) {
    bytes=0;Endpoint target;
    if(!textureEndpoint(destination,0,0,width,height,target))return false;
    const uint64_t total=width*height*target.cpp;
    if(total>MaxBufferBytes)return false;
    bytes=uint32_t((total+3)&~uint64_t(3));return true;
}
inline bool clearCopy(const Shader::Texture &destination,uint64_t width,uint64_t height,
    uint32_t temporary,uint64_t offset,uint64_t resourceBytes,CopyPlan &out) {
    out={};uint32_t bytes=0;
    if(!temporary || temporary==destination.resource || !clearBytes(destination,width,height,bytes) ||
        (offset&3) || !range(resourceBytes,offset,bytes))return false;
    return fromBuffer(temporary,offset,resourceBytes,width*Shader::formatBytes(destination.format)*Shader::textureSamples(destination),
        destination,0,0,width,height,out) && !out.snapshot;
}
inline bool between(const Shader::Texture &source,uint64_t sourceX,uint64_t sourceY,
    const Shader::Texture &destination,uint64_t destinationX,uint64_t destinationY,uint64_t width,uint64_t height,CopyPlan &out) {
    out={};Endpoint from,to;
    return source.format==destination.format && source.samples==destination.samples &&
        textureEndpoint(source,sourceX,sourceY,width,height,from) &&
        textureEndpoint(destination,destinationX,destinationY,width,height,to) &&
        copyPlan(from,to,uint32_t(width),uint32_t(height),out);
}
// A known alias receives an independent GPU-owned linear snapshot. Both
// passes remain ordinary ordered dispatches; no CPU reads pixel contents.
inline bool snapshotPlans(const CopyPlan &original,uint32_t resource,uint64_t offset,uint64_t resourceBytes,
    CopyPlan &read,CopyPlan &write) {
    read={};write={};Endpoint temporary;const auto &p=original.parameters;
    if(!bufferEndpoint(resource,offset,resourceBytes,uint64_t(p.width)*p.cpp,p.width,p.height,p.cpp,temporary) ||
        !copyPlan(original.source,temporary,p.width,p.height,read) ||
        !copyPlan(temporary,original.destination,p.width,p.height,write) || read.snapshot || write.snapshot) {
        read={};write={};return false;
    }
    return true;
}
} }
