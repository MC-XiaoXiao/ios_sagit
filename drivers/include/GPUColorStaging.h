// SPDX-License-Identifier: MIT
#pragma once
#include "GPUShaderProtocol.h"

namespace GPU { namespace ColorStaging {
constexpr uint32_t Capacity=QGPU_COMPUTE_IMAGE_COUNT,Unstaged=UINT32_MAX;
// Encoding/storage budget, not an A540 tiling-performance threshold. At most
// 8groups *64subresources *2directions =1024 ordered copies per dispatch.
constexpr uint32_t MaxSubresources=64;
inline bool boundedSubresources(uint32_t levels,uint32_t slices) {
    return levels && slices && slices<=MaxSubresources && levels<=MaxSubresources/slices;
}
struct View {
    Shader::Texture root{};
    uint32_t level=0,slice=0;
};
struct Group {
    Shader::Texture source{},linear{};
    uint32_t bytes=0;
    bool write=false,bound=false;
};
struct Plan {
    Group groups[Capacity]{};
    Shader::Texture images[Capacity]{};
    uint32_t group[Capacity]{},count=0;
    uint64_t bytes=0;
};
inline bool sameRoot(Shader::Texture a,Shader::Texture b) {
    // A swizzle changes a view, never its physical allocation.
    a.swizzle=b.swizzle=0;return __builtin_memcmp(&a,&b,sizeof(a))==0;
}
inline bool select(const Shader::Texture &root,const View &view,const Shader::Texture &image,Shader::Texture &out) {
    auto source=root;source.swizzle=0;
    return Shader::textureView(source,view.level,image.mipLevels?image.mipLevels:1,view.slice,
        Shader::textureSlices(image),bool(image.layers),image.format,out,image.swizzle,bool(image.cube));
}
// Prepare one linear resource per owning tiled texture, not per image slot.
// Rebased/swizzled/format-compatible aliases therefore see the same bytes
// within the dispatch. All mips/slices are copied in before execution; a
// writing group is copied back after its real completion, including pixels
// the shader left untouched. This is an explicit DRAM fallback, not GMEM.
inline bool prepare(const Shader::Texture (&images)[Capacity],const View (&views)[Capacity],
    uint32_t active,uint32_t raw,uint32_t writes,Plan &out) {
    out={};for(uint32_t i=0;i<Capacity;++i){out.images[i]=images[i];out.group[i]=Unstaged;}
    if((active|raw|writes)>255 || (raw&~active) || (writes&~raw))return false;
    for(uint32_t i=0;i<Capacity;++i)if((raw&(1u<<i)) && Shader::colorTiledLayout(images[i])) {
        if(images[i].format==Shader::RG32Float)return false; // raw float2 helper is not implemented
        const auto &root=views[i].root;Shader::Texture selected;Shader::TextureLayout layout;
        if(!Shader::colorTiledLayout(root) || !boundedSubresources(root.mipLevels?root.mipLevels:1,Shader::textureSlices(root)) ||
            !Shader::textureLayout(root,layout) ||
            !select(root,views[i],images[i],selected) || __builtin_memcmp(&selected,&images[i],sizeof(selected)))return false;
        uint32_t g=0;for(;g<out.count;++g)if(sameRoot(root,out.groups[g].source))break;
        if(g==out.count) {
            if(g==Capacity)return false;
            auto &group=out.groups[g];group.source=root;group.linear=root;group.linear.offset=group.linear.minSliceStride=group.linear.layerStride=group.linear.swizzle=0;
            const uint32_t cpp=Shader::formatBytes(root.format),alignment=64*cpp;
            group.linear.pitch=(root.width*cpp+alignment-1)&~(alignment-1);
            if(!Shader::textureLayout(group.linear,layout))return false;
            group.bytes=layout.bytes;out.bytes+=layout.bytes;++out.count;
        }
        out.groups[g].write|=bool(writes&(1u<<i));
    }
    // Sampler/fetch aliases must also refer to the same staging allocation.
    // Keep the native same-dispatch TP/store alias checks effective.
    for(uint32_t i=0;i<Capacity;++i)if((active&(1u<<i)) && Shader::colorTiledLayout(images[i])) {
        for(uint32_t g=0;g<out.count;++g)if(sameRoot(views[i].root,out.groups[g].source)) {
            Shader::Texture selected;
            if(!select(views[i].root,views[i],images[i],selected) || __builtin_memcmp(&selected,&images[i],sizeof(selected)) ||
                !select(out.groups[g].linear,views[i],images[i],out.images[i]))return false;
            out.group[i]=g;break;
        }
    }
    // Distinct overlapping owners require a common physical-layout model.
    // Reject that case before allocation/copy rather than hide a heap alias.
    for(uint32_t a=0;a<out.count;++a)for(uint32_t b=0;b<a;++b)
        if((out.groups[a].write || out.groups[b].write) && Shader::overlap(out.groups[a].source,out.groups[b].source))return false;
    for(uint32_t g=0;g<out.count;++g)for(uint32_t i=0;i<Capacity;++i)
        if((active&(1u<<i)) && out.group[i]==Unstaged &&
            (out.groups[g].write || (writes&(1u<<i))) && Shader::overlap(out.groups[g].source,images[i]))return false;
    return true;
}
inline bool bind(Plan &plan,uint32_t group,const Shader::Binding &storage) {
    if(group>=plan.count || plan.groups[group].bound || !storage.resource || storage.reserved || storage.bytes<plan.groups[group].bytes ||
        (storage.offset&4095) || !range(MaxBufferBytes,storage.offset,storage.bytes))return false;
    for(uint32_t i=0;i<plan.count;++i)if(storage.resource==plan.groups[i].source.resource ||
        (plan.groups[i].bound && storage.resource==plan.groups[i].linear.resource))return false;
    plan.groups[group].bound=true;
    auto &root=plan.groups[group].linear;root.resource=storage.resource;root.offset=storage.offset;
    for(uint32_t i=0;i<Capacity;++i)if(plan.group[i]==group) {
        plan.images[i].resource=storage.resource;plan.images[i].offset+=storage.offset;
    }
    return true;
}
} }
