// SPDX-License-Identifier: BSD-2-Clause
#pragma once

static int stockPostTessellationTest(id<MTLDevice> device,const char *libraryPath) {
    auto path=[NSString stringWithUTF8String:libraryPath];
    if(!path.length)return 1;
    NSError *error=nil;
    auto stock=[device newLibraryWithURL:[NSURL fileURLWithPath:path] error:&error];
    if(!stock){fprintf(stderr,"SceneKit tessellation archive: %s\n",error.localizedDescription.UTF8String ?: "-");return 1;}
    auto vertex=[stock newFunctionWithName:@"debug_post_tessellation_vert"];
    if(!vertex || vertex.patchType!=MTLPatchTypeTriangle || vertex.patchControlPointCount!=3) {
        fputs("SceneKit triangle patch metadata unavailable\n",stderr);return 1;
    }
    NSString *source=@"#include <metal_stdlib>\nusing namespace metal;\n"
        "fragment float4 stock_patch_color() { return float4(0.0,1.0,0.0,1.0); }";
    auto fragmentLibrary=[device newLibraryWithSource:source options:nil error:&error];
    auto fragment=[fragmentLibrary newFunctionWithName:@"stock_patch_color"];
    if(!fragment){fprintf(stderr,"Tessellation test fragment: %s\n",error.localizedDescription.UTF8String ?: "-");return 1;}
    auto layout=[MTLVertexDescriptor vertexDescriptor];
    constexpr NSUInteger controlPointBuffer=12;
    layout.attributes[0].format=MTLVertexFormatFloat3;
    layout.attributes[0].bufferIndex=controlPointBuffer;
    layout.attributes[0].offset=4;
    layout.layouts[controlPointBuffer].stride=16;
    layout.layouts[controlPointBuffer].stepRate=1;
    layout.layouts[controlPointBuffer].stepFunction=MTLVertexStepFunctionPerPatchControlPoint;
    auto descriptor=[MTLRenderPipelineDescriptor new];
    descriptor.vertexFunction=vertex;
    descriptor.fragmentFunction=fragment;
    descriptor.vertexDescriptor=layout;
    descriptor.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;
    descriptor.maxTessellationFactor=16;
    descriptor.tessellationPartitionMode=MTLTessellationPartitionModeInteger;
    auto pipeline=[device newRenderPipelineStateWithDescriptor:descriptor error:&error];
    if(!pipeline){fprintf(stderr,"SceneKit tessellation pipeline: %s\n",error.localizedDescription.UTF8String ?: "-");return 1;}

    constexpr NSUInteger width=32,height=16;
    auto color=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
        width:width height:height mipmapped:NO];
    color.storageMode=MTLStorageModeShared;
    color.usage=MTLTextureUsageRenderTarget;
    auto target=[device newTextureWithDescriptor:color];
    auto queue=[device newCommandQueue];
    constexpr MTLTriangleTessellationFactorsHalf factor{{0x4000,0x4000,0x4000},0x4000};
    auto factors=[device newBufferWithBytes:&factor length:sizeof(factor) options:MTLResourceStorageModeShared];
    // A dummy word precedes each packed float3. Patch zero is off screen.
    constexpr float points[][4]={
        {99,-3,-1,0.5},{99,-3,1,0.5},{99,-4,0,0.5},
        {99,-0.74,-0.85,0.5},{99,0.30,-0.85,0.5},{99,-0.22,0.85,0.5},
    };
    auto controlPoints=[device newBufferWithBytes:points length:sizeof(points) options:MTLResourceStorageModeShared];
    if(!target || !queue || !factors || !controlPoints)return 1;
    constexpr float projection[]={0.75,0,0,0,0,1,0,0,0,0,1,0,0.10,0,0,1};
    constexpr float model[]={1,0,0,0,0,1,0,0,0,0,1,0,0.50,0,0,1};
    // SCNSceneBuffer.viewProjectionTransform is at byte 192.
    float scene[704/sizeof(float)]={};
    memcpy(scene+192/sizeof(float),projection,sizeof(projection));
    auto pass=[MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture=target;
    pass.colorAttachments[0].loadAction=MTLLoadActionClear;
    pass.colorAttachments[0].storeAction=MTLStoreActionStore;
    pass.colorAttachments[0].clearColor=MTLClearColorMake(0,0,0,1);
    auto commands=[queue commandBuffer];
    auto render=[commands renderCommandEncoderWithDescriptor:pass];
    if(!render)return 1;
    [render setRenderPipelineState:pipeline];
    [render setVertexBytes:scene length:sizeof(scene) atIndex:0];
    [render setVertexBytes:model length:sizeof(model) atIndex:1];
    [render setVertexBuffer:controlPoints offset:0 atIndex:controlPointBuffer];
    [render setTessellationFactorBuffer:factors offset:0 instanceStride:0];
    [render drawPatches:3 patchStart:1 patchCount:1 patchIndexBuffer:nil patchIndexBufferOffset:0 instanceCount:1 baseInstance:0];
    [render endEncoding];
    if(!completed(commands))return 1;
    const auto readback=[&]() {
        uint8_t pixels[width*height*4];
        [target getBytes:pixels bytesPerRow:width*4 fromRegion:MTLRegionMake2D(0,0,width,height) mipmapLevel:0];
        const auto *inside=pixels+(8*width+20)*4;
        const auto *outside=pixels+(8*width+7)*4;
        if(inside[0] || inside[1]!=255 || inside[2] || inside[3]!=255 ||
            outside[0] || outside[1] || outside[2] || outside[3]!=255) {
            fprintf(stderr,"SceneKit tessellation pixels inside=%u,%u,%u,%u outside=%u,%u,%u,%u\n",
                inside[0],inside[1],inside[2],inside[3],outside[0],outside[1],outside[2],outside[3]);return false;
        }
        return true;
    };
    if(!readback())return 1;
    puts("STOCK_POST_TESSELLATION SceneKit_debug=pass triangle=3 patch_start=1 control_point_layout=pass readback=pass");
    for(unsigned bytes:{2u,4u}) {
        descriptor.tessellationControlPointIndexType=bytes==2?MTLTessellationControlPointIndexTypeUInt16:
            MTLTessellationControlPointIndexTypeUInt32;
        auto indexed=[device newRenderPipelineStateWithDescriptor:descriptor error:&error];
        if(!indexed) {
            fprintf(stderr,"SceneKit indexed tessellation %u: %s\n",bytes,error.localizedDescription.UTF8String ?: "-");
            return 1;
        }
        for(unsigned phase=0;phase<3;++phase) {
            const bool remap=phase!=0, invalid=phase==2;
            // patchStart=1 plus a nonzero offset selects the last remap
            // entry. The selected control indices reorder visible points.
            const uint32_t patchMap[]={99,99,0};
            const uint32_t visible=invalid?6u:5u;
            const uint32_t index32[]={99,remap?visible:0,remap?3u:1,remap?4u:2,
                                      remap?0:visible,remap?1u:3,remap?2u:4};
            uint16_t index16[7];
            for(unsigned i=0;i<7;++i)index16[i]=uint16_t(index32[i]);
            const auto *indexBytes=bytes==2?static_cast<const void *>(index16):static_cast<const void *>(index32);
            auto upload=[device newBufferWithBytes:indexBytes length:7*bytes options:MTLResourceStorageModeShared];
            auto privateIndices=[device newBufferWithLength:7*bytes options:MTLResourceStorageModePrivate];
            auto mapUpload=remap?[device newBufferWithBytes:patchMap length:sizeof(patchMap) options:MTLResourceStorageModeShared]:nil;
            auto privateMap=remap?[device newBufferWithLength:sizeof(patchMap) options:MTLResourceStorageModePrivate]:nil;
            if(!upload || !privateIndices || (remap && (!mapUpload || !privateMap)))return 1;
            commands=[queue commandBuffer];
            auto blit=[commands blitCommandEncoder];
            if(!blit)return 1;
            [blit copyFromBuffer:upload sourceOffset:0 toBuffer:privateIndices destinationOffset:0 size:7*bytes];
            if(remap)[blit copyFromBuffer:mapUpload sourceOffset:0 toBuffer:privateMap destinationOffset:0 size:sizeof(patchMap)];
            [blit endEncoding];
            render=[commands renderCommandEncoderWithDescriptor:pass];
            if(!render)return 1;
            [render setRenderPipelineState:indexed];
            [render setVertexBytes:scene length:sizeof(scene) atIndex:0];
            [render setVertexBytes:model length:sizeof(model) atIndex:1];
            [render setVertexBuffer:controlPoints offset:0 atIndex:controlPointBuffer];
            [render setTessellationFactorBuffer:factors offset:0 instanceStride:0];
            [render drawIndexedPatches:3 patchStart:1 patchCount:1 patchIndexBuffer:privateMap
                patchIndexBufferOffset:remap?4:0 controlPointIndexBuffer:privateIndices
                controlPointIndexBufferOffset:bytes instanceCount:1 baseInstance:0];
            [render endEncoding];
            if(invalid) {
                [commands commit];[commands waitUntilCompleted];
                if(commands.status!=MTLCommandBufferStatusError ||
                    ![commands.error.localizedDescription containsString:@"Indexed patch control points exceed"])return 1;
            } else if(!completed(commands) || !readback())return 1;
        }
    }
    puts("STOCK_INDEXED_TESSELLATION SceneKit_debug=pass uint16=pass uint32=pass patch_start=pass private_remap=pass bounds=pass");
    return 0;
}
