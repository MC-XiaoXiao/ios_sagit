// SPDX-License-Identifier: BSD-2-Clause
#pragma once

@interface NSObject (QcomProvokingVertexDiagnostic)
- (void)setProvokingVertexMode:(NSUInteger)mode;
@end

static int provokingVertexTest(id<MTLDevice> device) {
    NSString *source=@R"MSL(
#include <metal_stdlib>
using namespace metal;
struct RasterVertex { float4 position [[position]]; float4 color [[user(v0), flat]]; };
vertex RasterVertex provoking_vertex(uint i [[vertex_id]],device const float4 *vertices [[buffer(0)]]) {
    RasterVertex result;
    result.position=vertices[i*2];
    result.color=vertices[i*2+1];
    return result;
}
fragment float4 provoking_fragment(RasterVertex v [[stage_in]]) { return v.color; }
)MSL";
    NSError *error=nil;
    auto library=[device newLibraryWithSource:source options:nil error:&error];
    auto pd=[MTLRenderPipelineDescriptor new];
    pd.vertexFunction=[library newFunctionWithName:@"provoking_vertex"];
    pd.fragmentFunction=[library newFunctionWithName:@"provoking_fragment"];
    pd.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;
    auto pipeline=library?[device newRenderPipelineStateWithDescriptor:pd error:&error]:nil;
    if(!pipeline) {
        fprintf(stderr,"Provoking vertex pipeline: %s\n",error.localizedDescription.UTF8String ?: "-");return 1;
    }
    constexpr unsigned size=12;
    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:size height:size mipmapped:NO];
    td.storageMode=MTLStorageModeShared;td.usage=MTLTextureUsageRenderTarget;
    auto output=[device newTextureWithDescriptor:td];
    auto queue=[device newCommandQueue];
    const float vertices[]={
        -1,-1,0,1, 1,0,0,1,
         1,-1,0,1, 0,1,0,1,
        -1, 1,0,1, 0,0,1,1,
         1, 1,0,1, 1,1,0,1
    };
    const uint16_t indexValues[]={0,1,2,3};
    auto indices=[device newBufferWithBytes:indexValues length:sizeof(indexValues) options:MTLResourceStorageModeShared];
    if(!output || !queue || !indices)return 1;
    for(auto primitive:{MTLPrimitiveTypeTriangle,MTLPrimitiveTypeTriangleStrip}) {
        const NSUInteger count=primitive==MTLPrimitiveTypeTriangle?3:4;
        for(bool indexed:{false,true}) {
            auto pass=[MTLRenderPassDescriptor renderPassDescriptor];
            pass.colorAttachments[0].texture=output;
            pass.colorAttachments[0].loadAction=MTLLoadActionClear;
            pass.colorAttachments[0].storeAction=MTLStoreActionStore;
            auto command=[queue commandBuffer];auto render=[command renderCommandEncoderWithDescriptor:pass];
            auto setter=(NSObject *)render;
            if(![setter respondsToSelector:@selector(setProvokingVertexMode:)])return 1;
            [render setRenderPipelineState:pipeline];
            [render setVertexBytes:vertices length:sizeof(vertices) atIndex:0];
            for(unsigned band=0;band<3;++band) {
                if(band==1)[setter setProvokingVertexMode:1];
                if(band==2)[setter setProvokingVertexMode:0];
                [render setScissorRect:MTLScissorRect{band*4,0,4,size}];
                if(indexed)[render drawIndexedPrimitives:primitive indexCount:count indexType:MTLIndexTypeUInt16 indexBuffer:indices indexBufferOffset:0];
                else [render drawPrimitives:primitive vertexStart:0 vertexCount:count];
            }
            [render endEncoding];if(!completed(command))return 1;
            uint8_t pixels[size*size*4];
            [output getBytes:pixels bytesPerRow:size*4 fromRegion:MTLRegionMake2D(0,0,size,size) mipmapLevel:0];
            struct Sample { unsigned x,y;uint8_t rgba[4]; };
            const Sample expected[]={
                {2,10,{255,0,0,255}}, {6,10,{0,0,255,255}}, {9,10,{255,0,0,255}},
                {6, 1,{255,255,0,255}}
            };
            const unsigned samples=primitive==MTLPrimitiveTypeTriangle?3:4;
            for(unsigned i=0;i<samples;++i) {
                const auto &s=expected[i];const auto *p=pixels+4*(s.y*size+s.x);
                if(memcmp(p,s.rgba,4)) {
                    fprintf(stderr,"Provoking vertex primitive=%lu indexed=%d at (%u,%u) rgba=%u,%u,%u,%u expected=%u,%u,%u,%u\n",
                        (unsigned long)primitive,indexed,s.x,s.y,p[0],p[1],p[2],p[3],s.rgba[0],s.rgba[1],s.rgba[2],s.rgba[3]);
                    return 1;
                }
            }
        }
    }
    puts("PROVOKING_VERTEX triangles=pass strips=pass direct=pass indexed=pass modes=first,last,first");
    return 0;
}

@interface NSObject (QcomPrimitiveRestartDiagnostic)
- (void)setPrimitiveRestartEnabled:(BOOL)enabled;
@end

static int primitiveRestartTest(id<MTLDevice> device) {
    NSString *source=@R"MSL(
#include <metal_stdlib>
using namespace metal;
struct Inputs { float4 position [[attribute(0)]]; };
vertex float4 restart_vertex(Inputs in [[stage_in]]) { return in.position; }
fragment float4 restart_fragment() { return float4(1,0,0,1); }
)MSL";
    NSError *error=nil;
    auto library=[device newLibraryWithSource:source options:nil error:&error];
    auto pd=[MTLRenderPipelineDescriptor new];
    pd.vertexFunction=[library newFunctionWithName:@"restart_vertex"];
    pd.fragmentFunction=[library newFunctionWithName:@"restart_fragment"];
    pd.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;
    auto vd=[MTLVertexDescriptor vertexDescriptor];
    vd.attributes[0].format=MTLVertexFormatFloat4;
    vd.layouts[0].stride=16;
    pd.vertexDescriptor=vd;
    auto pipeline=library?[device newRenderPipelineStateWithDescriptor:pd error:&error]:nil;
    if(!pipeline) {
        fprintf(stderr,"Primitive restart pipeline: %s\n",error.localizedDescription.UTF8String ?: "-");return 1;
    }
    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:8 height:8 mipmapped:NO];
    td.storageMode=MTLStorageModeShared;td.usage=MTLTextureUsageRenderTarget;
    auto output=[device newTextureWithDescriptor:td];
    auto queue=[device newCommandQueue];
    const uint16_t indexValues[]={0,1,UINT16_MAX};
    auto indices=[device newBufferWithBytes:indexValues length:sizeof(indexValues) options:MTLResourceStorageModeShared];
    auto vertices=[device newBufferWithLength:65536*16 options:MTLResourceStorageModeShared];
    const float bottom[]={-1,-1,0,1, 1,-1,0,1};
    const float top[]={-1,1,0,1};
    auto shortVertices=[device newBufferWithBytes:bottom length:sizeof(bottom) options:MTLResourceStorageModeShared];
    if(!output || !queue || !indices || !vertices.contents || !shortVertices)return 1;
    auto *positions=static_cast<uint8_t *>(vertices.contents);
    memcpy(positions,bottom,sizeof(bottom));
    memcpy(positions+UINT16_MAX*16,top,sizeof(top));

    enum Mode { Default, Enabled, Disabled };
    struct Configuration { MTLPrimitiveType primitive;Mode mode;bool draws; };
    const Configuration cases[]={
        {MTLPrimitiveTypeTriangle,Default,true}, {MTLPrimitiveTypeTriangle,Enabled,false},
        {MTLPrimitiveTypeTriangle,Disabled,true}, {MTLPrimitiveTypeTriangleStrip,Default,false},
        {MTLPrimitiveTypeTriangleStrip,Enabled,false}, {MTLPrimitiveTypeTriangleStrip,Disabled,true}
    };
    auto encode=[&](const Configuration &c,id<MTLBuffer> vertexBuffer,bool exerciseCache=false) -> id<MTLCommandBuffer> {
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture=output;
        pass.colorAttachments[0].loadAction=MTLLoadActionClear;
        pass.colorAttachments[0].clearColor=MTLClearColorMake(0,0,0,0);
        pass.colorAttachments[0].storeAction=MTLStoreActionStore;
        auto command=[queue commandBuffer];auto render=[command renderCommandEncoderWithDescriptor:pass];
        auto setter=(NSObject *)render;
        if(![setter respondsToSelector:@selector(setPrimitiveRestartEnabled:)])return nil;
        [render setRenderPipelineState:pipeline];[render setVertexBuffer:vertexBuffer offset:0 atIndex:0];
        if(c.mode!=Default)[setter setPrimitiveRestartEnabled:c.mode==Enabled];
        [render drawIndexedPrimitives:c.primitive indexCount:3 indexType:MTLIndexTypeUInt16 indexBuffer:indices indexBufferOffset:0];
        if(exerciseCache) {
            [setter setPrimitiveRestartEnabled:NO];
            [render drawIndexedPrimitives:c.primitive indexCount:3 indexType:MTLIndexTypeUInt16 indexBuffer:indices indexBufferOffset:0];
        }
        [render endEncoding];return command;
    };
    for(const auto &c:cases) {
        auto command=encode(c,vertices);
        if(!command || !completed(command))return 1;
        uint8_t pixel[4];
        [output getBytes:pixel bytesPerRow:4 fromRegion:MTLRegionMake2D(1,6,1,1) mipmapLevel:0];
        if(pixel[0]!=(c.draws?255:0) || pixel[1] || pixel[2] || pixel[3]!=(c.draws?255:0)) {
            fprintf(stderr,"Primitive restart primitive=%lu mode=%d rgba=%u,%u,%u,%u expects_triangle=%d\n",
                (unsigned long)c.primitive,int(c.mode),pixel[0],pixel[1],pixel[2],pixel[3],c.draws);
            return 1;
        }
    }
    auto shortEnabled=encode(cases[1],shortVertices);
    if(!shortEnabled || !completed(shortEnabled))return 1;
    auto shortDisabled=encode(cases[1],shortVertices,true);
    if(!shortDisabled)return 1;
    [shortDisabled commit];[shortDisabled waitUntilCompleted];
    if(shortDisabled.status!=MTLCommandBufferStatusError) {
        fprintf(stderr,"Primitive restart reused an invalid vertex footprint, status=%lu\n",(unsigned long)shortDisabled.status);
        return 1;
    }
    puts("PRIMITIVE_RESTART list=pass strip=pass bounds=pass reused_index_range=pass");
    return 0;
}
