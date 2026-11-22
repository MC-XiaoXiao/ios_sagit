// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "TessellationTestShader.h"

static int tessellationTest(id<MTLDevice> device) {
    NSError *error=nil;
    auto library=[device newLibraryWithSource:[NSString stringWithUTF8String:TessellationTestShader] options:nil error:&error];
    if(!library){fprintf(stderr,"Tessellation MSL compilation failed: %s\n",error.localizedDescription.UTF8String ?: "-");return 1;}
    auto descriptor=[MTLRenderPipelineDescriptor new];
    descriptor.vertexFunction=[library newFunctionWithName:@"patch_position"];
    descriptor.fragmentFunction=[library newFunctionWithName:@"patch_color"];
    descriptor.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;
    descriptor.maxTessellationFactor=16;
    descriptor.tessellationFactorScaleEnabled=YES;
    descriptor.tessellationPartitionMode=MTLTessellationPartitionModeInteger;
    auto pipeline=[device newRenderPipelineStateWithDescriptor:descriptor error:&error];
    if(!pipeline || descriptor.vertexFunction.patchType!=MTLPatchTypeTriangle ||
        descriptor.vertexFunction.patchControlPointCount!=3) {
        fprintf(stderr,"Tessellation pipeline failed: %s\n",error.localizedDescription.UTF8String ?: "-");return 1;
    }
    constexpr NSUInteger width=64,height=64;
    auto textureDescriptor=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
        width:width height:height mipmapped:NO];
    textureDescriptor.storageMode=MTLStorageModeShared;
    textureDescriptor.usage=MTLTextureUsageRenderTarget;
    auto target=[device newTextureWithDescriptor:textureDescriptor];
    auto queue=[device newCommandQueue];
    auto factors=[device newBufferWithLength:16 options:MTLResourceStorageModePrivate];
    if(!target || !queue || !factors)return 1;
    constexpr MTLTriangleTessellationFactorsHalf sources[]={
        {{0x3c00,0x3c00,0x3c00},0x3c00},
        {{0x3c00,0x3c00,0x3c00},0x3c00},
        {},
        {{0x4000,0x3c00,0x3c00},0x3c00},
    };
    unsigned lit[3]{};
    for(unsigned phase=0;phase<4;++phase) {
        const auto &source=sources[phase];
        auto upload=[device newBufferWithBytes:&source length:sizeof(source) options:MTLResourceStorageModeShared];
        auto buffer=[queue commandBuffer];
        auto blit=[buffer blitCommandEncoder];
        if(!upload || !blit)return 1;
        [blit copyFromBuffer:upload sourceOffset:0 toBuffer:factors destinationOffset:4 size:sizeof(source)];
        [blit endEncoding];
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture=target;
        pass.colorAttachments[0].loadAction=MTLLoadActionClear;
        pass.colorAttachments[0].storeAction=MTLStoreActionStore;
        pass.colorAttachments[0].clearColor=MTLClearColorMake(0,0,0,1);
        auto render=[buffer renderCommandEncoderWithDescriptor:pass];
        if(!render)return 1;
        [render setRenderPipelineState:pipeline];
        [render setTessellationFactorBuffer:factors offset:4 instanceStride:0];
        [render setTessellationFactorScale:phase==1?2.0f:1.0f];
        [render drawPatches:3 patchStart:3 patchCount:1 patchIndexBuffer:nil patchIndexBufferOffset:0 instanceCount:1 baseInstance:0];
        [render endEncoding];
        if(phase==3) {
            [buffer commit];[buffer waitUntilCompleted];
            if(buffer.status!=MTLCommandBufferStatusError || ![buffer.error.localizedDescription containsString:@"equal integral"])return 1;
            break;
        }
        if(!completed(buffer))return 1;
        uint8_t pixels[width*height*4];
        [target getBytes:pixels bytesPerRow:width*4 fromRegion:MTLRegionMake2D(0,0,width,height) mipmapLevel:0];
        for(unsigned p=0;p<sizeof(pixels);p+=4) {
            bool shaded=pixels[p]!=0;
            if(pixels[p]!=(shaded?64:0) || pixels[p+1]!=(shaded?128:0) ||
                pixels[p+2]!=(shaded?191:0) || pixels[p+3]!=255) {
                fprintf(stderr,"Patch pixel mismatch phase=%u at %u\n",phase,p/4);return 1;
            }
            lit[phase]+=shaded;
        }
    }
    if(lit[0]<1000 || lit[1]<400 || lit[1]+100>lit[0] || lit[2]) {
        fprintf(stderr,"Patch coverage: factor1=%u factor2=%u culled=%u\n",lit[0],lit[1],lit[2]);return 1;
    }
    auto indirect=[MTLIndirectCommandBufferDescriptor new];
    indirect.commandTypes=MTLIndirectCommandTypeDrawPatches;
    if([device newIndirectCommandBufferWithDescriptor:indirect maxCommandCount:1 options:0])return 1;
    indirect.commandTypes=MTLIndirectCommandTypeConcurrentDispatchThreads;
    if([device newIndirectCommandBufferWithDescriptor:indirect maxCommandCount:1 options:0])return 1;
    indirect.commandTypes=MTLIndirectCommandTypeDraw;
    auto drawCommands=[device newIndirectCommandBufferWithDescriptor:indirect maxCommandCount:1 options:0];
    indirect.commandTypes=MTLIndirectCommandTypeConcurrentDispatch;
    indirect.inheritPipelineState=YES;
    indirect.inheritBuffers=YES;
    auto computeCommands=[device newIndirectCommandBufferWithDescriptor:indirect maxCommandCount:1 options:0];
    if(!drawCommands || !computeCommands)return 1;
    @try {
        [[drawCommands indirectRenderCommandAtIndex:0] drawPatches:3 patchStart:0 patchCount:1
            patchIndexBuffer:nil patchIndexBufferOffset:0 instanceCount:1 baseInstance:0
            tessellationFactorBuffer:factors tessellationFactorBufferOffset:4 tessellationFactorBufferInstanceStride:0];
        return 1;
    } @catch(NSException *exception) {
        if(![exception.name isEqualToString:NSInvalidArgumentException])return 1;
    }
    auto computeDesc=[MTLComputePipelineDescriptor new];
    computeDesc.supportIndirectCommandBuffers=YES;
    computeDesc.computeFunction=[diagnosticLibrary(device) newFunctionWithName:@"add"];
    auto computePipeline=[device newComputePipelineStateWithDescriptor:computeDesc options:MTLPipelineOptionNone
        reflection:nullptr error:&error];
    auto source=[device newBufferWithLength:64*4 options:MTLResourceStorageModeShared];
    auto output=[device newBufferWithLength:64*4 options:MTLResourceStorageModeShared];
    if(!computePipeline || !source.contents || !output.contents)return 1;
    memset(source.contents,0,source.length);memset(output.contents,0xff,output.length);
    auto operation=[computeCommands indirectComputeCommandAtIndex:0];
    if(!operation || ![operation respondsToSelector:@selector(concurrentDispatchThreads:threadsPerThreadgroup:)])return 1;
    [operation concurrentDispatchThreadgroups:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
    [operation concurrentDispatchThreads:MTLSizeMake(0,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
    auto commands=[queue commandBuffer];auto compute=[commands computeCommandEncoder];
    if(!compute)return 1;
    [compute setComputePipelineState:computePipeline];
    [compute setBuffer:source offset:0 atIndex:0];[compute setBuffer:output offset:0 atIndex:1];
    [compute useResource:source usage:MTLResourceUsageRead];[compute useResource:output usage:MTLResourceUsageWrite];
    [compute executeCommandsInBuffer:computeCommands withRange:NSMakeRange(0,1)];[compute endEncoding];
    if(!completed(commands))return 1;
    const auto *values=static_cast<const uint32_t *>(output.contents);
    for(unsigned i=0;i<64;++i)if(values[i]!=7)return 1;
    printf("A540 patches: ordered private factors, GPU pixels factor1=%u factor2=%u culled=%u, ICB rejections valid\n",
        lit[0],lit[1],lit[2]);
    return 0;
}
