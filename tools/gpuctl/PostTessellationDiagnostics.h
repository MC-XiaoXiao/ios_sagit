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
    uint8_t pixels[width*height*4];
    [target getBytes:pixels bytesPerRow:width*4 fromRegion:MTLRegionMake2D(0,0,width,height) mipmapLevel:0];
    const auto *inside=pixels+(8*width+20)*4;
    const auto *outside=pixels+(8*width+7)*4;
    if(inside[0] || inside[1]!=255 || inside[2] || inside[3]!=255 ||
        outside[0] || outside[1] || outside[2] || outside[3]!=255) {
        fprintf(stderr,"SceneKit tessellation pixels inside=%u,%u,%u,%u outside=%u,%u,%u,%u\n",
            inside[0],inside[1],inside[2],inside[3],outside[0],outside[1],outside[2],outside[3]);return 1;
    }
    puts("STOCK_POST_TESSELLATION SceneKit_debug=pass triangle=3 patch_start=1 control_point_layout=pass readback=pass");
    return 0;
}
