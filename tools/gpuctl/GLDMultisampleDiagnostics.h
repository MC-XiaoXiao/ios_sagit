// SPDX-License-Identifier: BSD-2-Clause
#pragma once

static int gldMultisampleTest(id<MTLDevice> device,const char *libraryPath) {
    NSString *path=libraryPath?[NSString stringWithUTF8String:libraryPath]:
        @"/System/Library/Extensions/AppleMetalGLRenderer.bundle/default.metallib";
    if(!path.length)return 1;
    NSString *source=@R"MSL(
#include <metal_stdlib>
using namespace metal;
vertex float4 gld_ms_vertex(device const float4 *positions [[buffer(0)]],uint i [[vertex_id]]) {
    return positions[i];
}
fragment float4 gld_ms_color(float4 p [[position]],uint sample [[sample_id]]) {
    uint value=8u+uint(p.x)*32u+uint(p.y)*64u+sample*16u;
    return float4(float(value)/255.0,0.0,0.0,1.0);
}
)MSL";
    NSError *error=nil;
    auto stock=[device newLibraryWithURL:[NSURL fileURLWithPath:path] error:&error];
    if(!stock){fprintf(stderr,"GLD archive: %s\n",error.localizedDescription.UTF8String ?: "-");return 1;}
    auto initialize=[device newLibraryWithSource:source options:nil error:&error];
    auto queue=[device newCommandQueue];
    if(!initialize || !queue)return 1;

    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:2 height:2 mipmapped:NO];
    td.storageMode=MTLStorageModeShared;td.usage=MTLTextureUsageRenderTarget;
    id<MTLTexture> outputs[4];
    for(auto &output:outputs){output=[device newTextureWithDescriptor:td];if(!output)return 1;}
    const float positions[]={-1,-1,0,1,3,-1,0,1,-1,3,0,1};
    const float coordinates[]={0.25f,0.75f,0.25f,0.75f,0.25f,0.75f};
    const auto geometry=[&](id<MTLRenderCommandEncoder> encoder) {
        [encoder setVertexBytes:positions length:sizeof(positions) atIndex:0];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [encoder endEncoding];
    };
    for(unsigned samples:{2u,4u}) {
        auto pd=[MTLRenderPipelineDescriptor new];
        pd.rasterSampleCount=samples;
        pd.vertexFunction=[initialize newFunctionWithName:@"gld_ms_vertex"];
        pd.fragmentFunction=[initialize newFunctionWithName:@"gld_ms_color"];
        pd.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;
        auto initializationPipeline=[device newRenderPipelineStateWithDescriptor:pd error:&error];
        if(!initializationPipeline){fprintf(stderr,"GLD MSAA initialization pipeline: %s\n",error.localizedDescription.UTF8String ?: "-");return 1;}
        MTLTextureDescriptor *ms=[td copy];ms.textureType=MTLTextureType2DMultisample;ms.sampleCount=samples;
        ms.storageMode=MTLStorageModePrivate;ms.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead;
        auto input=[device newTextureWithDescriptor:ms];if(!input)return 1;
        auto prepare=[MTLRenderPassDescriptor renderPassDescriptor];
        prepare.colorAttachments[0].texture=input;
        prepare.colorAttachments[0].loadAction=MTLLoadActionClear;
        prepare.colorAttachments[0].storeAction=MTLStoreActionStore;
        auto command=[queue commandBuffer];auto render=[command renderCommandEncoderWithDescriptor:prepare];
        if(!render)return 1;
        [render setRenderPipelineState:initializationPipeline];geometry(render);if(!completed(command))return 1;

        pd.rasterSampleCount=1;pd.vertexFunction=[stock newFunctionWithName:@"texturedVertex2D"];
        for(unsigned i=0;i<4;++i)pd.colorAttachments[i].pixelFormat=MTLPixelFormatRGBA8Unorm;
        for(bool linear:{false,true}) {
            NSString *name=linear?@"texturedFragment2DFloatMultisampleLinear":@"texturedFragment2DFloatMultisamplePoint";
            pd.fragmentFunction=[stock newFunctionWithName:name];
            auto pipeline=[device newRenderPipelineStateWithDescriptor:pd error:&error];
            if(!pipeline){fprintf(stderr,"%s pipeline: %s\n",name.UTF8String,error.localizedDescription.UTF8String ?: "-");return 1;}
            auto pass=[MTLRenderPassDescriptor renderPassDescriptor];
            for(unsigned i=0;i<4;++i) {
                auto attachment=pass.colorAttachments[i];
                attachment.texture=outputs[i];attachment.loadAction=MTLLoadActionClear;attachment.storeAction=MTLStoreActionStore;
            }
            command=[queue commandBuffer];render=[command renderCommandEncoderWithDescriptor:pass];if(!render)return 1;
            [render setRenderPipelineState:pipeline];[render setFragmentTexture:input atIndex:0];
            [render setVertexBytes:coordinates length:sizeof(coordinates) atIndex:1];
            geometry(render);if(!completed(command))return 1;
            const int expected=8+8*int(samples-1)+(linear?56:0);
            for(unsigned slot=0;slot<4;++slot) {
                uint8_t pixels[16];
                [outputs[slot] getBytes:pixels bytesPerRow:8 fromRegion:MTLRegionMake2D(0,0,2,2) mipmapLevel:0];
                for(unsigned i=0;i<sizeof(pixels);i+=4)
                    if(abs(int(pixels[i])-expected)>1 || pixels[i+1] || pixels[i+2] || pixels[i+3]!=255) {
                        fprintf(stderr,"GLD MSAA readback samples=%u linear=%d slot=%u pixel=%u rgba=%u,%u,%u,%u expected_red=%d\n",
                            samples,linear,slot,i/4,pixels[i],pixels[i+1],pixels[i+2],pixels[i+3],expected);return 1;
                    }
            }
        }
    }
    puts("GLD_MSAA point=pass linear=pass msaa=2,4 mrt=4 stock_air=pass");
    return 0;
}
