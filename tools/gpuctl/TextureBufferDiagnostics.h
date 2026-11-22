// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "TextureBufferTestShader.h"

static int textureBufferTest(id<MTLDevice> device) {
    NSString *source=[NSString stringWithUTF8String:TextureBufferTestShader];
    NSError *error=nil;
    auto library=[device newLibraryWithSource:source options:nil error:&error];
    auto pipeline=library?[device newComputePipelineStateWithFunction:[library newFunctionWithName:@"texture_buffer_copy"] error:&error]:nil;
    auto widthPipeline=pipeline?[device newComputePipelineStateWithFunction:[library newFunctionWithName:@"texture_buffer_width"] error:&error]:nil;
    if(!widthPipeline) {
        fprintf(stderr,"Texture buffer pipeline: %s\n",error.localizedDescription.UTF8String);
        return 1;
    }

    constexpr NSUInteger width=16385;
    constexpr uint32_t canary=0xa5a5a5a5u,first=0xfedcba98u,last=0x01000003u,transform=0xdeadbeefu;
    const NSUInteger alignment=[device minimumTextureBufferAlignmentForPixelFormat:MTLPixelFormatR32Uint];
    if(!alignment || (alignment&(alignment-1)) || [device minimumTextureBufferAlignmentForPixelFormat:MTLPixelFormatRGBA8Unorm])return 1;
    const NSUInteger pitch=(width*4+alignment-1)&~(alignment-1),length=pitch+2*alignment;
    auto sourceBuffer=[device newBufferWithLength:length options:MTLResourceStorageModeShared];
    auto destinationBuffer=[device newBufferWithLength:length options:MTLResourceStorageModeShared];
    auto outputBuffer=[device newBufferWithLength:16*sizeof(uint32_t) options:MTLResourceStorageModeShared];
    auto descriptor=[MTLTextureDescriptor textureBufferDescriptorWithPixelFormat:MTLPixelFormatR32Uint width:width
        resourceOptions:MTLResourceStorageModeShared usage:MTLTextureUsageShaderRead];
    auto input=[sourceBuffer newTextureWithDescriptor:descriptor offset:alignment bytesPerRow:pitch];
    descriptor.usage=MTLTextureUsageShaderWrite;
    auto output=[destinationBuffer newTextureWithDescriptor:descriptor offset:alignment bytesPerRow:pitch];
    auto standalone=[device newTextureWithDescriptor:descriptor];
    if(!input || !output || !standalone || standalone.buffer || output.buffer!=destinationBuffer || output.bufferOffset!=alignment ||
        output.bufferBytesPerRow!=pitch || output.textureType!=MTLTextureTypeTextureBuffer || output.width!=width ||
        [destinationBuffer newTextureWithDescriptor:descriptor offset:alignment+4 bytesPerRow:pitch] ||
        [destinationBuffer newTextureWithDescriptor:descriptor offset:3*alignment bytesPerRow:pitch])return 1;

    auto *sourceWords=static_cast<uint32_t *>(sourceBuffer.contents),*destinationWords=static_cast<uint32_t *>(destinationBuffer.contents);
    auto *observed=static_cast<uint32_t *>(outputBuffer.contents);
    if(!sourceWords || !destinationWords || !observed)return 1;
    for(NSUInteger i=0;i<length/4;++i)sourceWords[i]=destinationWords[i]=canary;
    sourceWords[alignment/4]=first;
    sourceWords[alignment/4+width-1]=last;

    auto queue=[device newCommandQueue];
    auto command=[queue commandBuffer];
    auto encoder=[command computeCommandEncoder];
    [encoder setComputePipelineState:pipeline];
    [encoder setTexture:input atIndex:0];[encoder setTexture:output atIndex:1];
    [encoder setBuffer:outputBuffer offset:0 atIndex:0];
    [encoder dispatchThreadgroups:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(4,1,1)];
    [encoder endEncoding];
    if(!completed(command))return 1;

    const uint32_t values[]={first,0,0,1,last,0,0,1,0,0,0,1,0,0,0,1};
    if(memcmp(observed,values,sizeof(values))) {
        fprintf(stderr,"Texture buffer readback first=%08x last=%08x oob=%08x alpha=%u\n",observed[0],observed[4],observed[8],observed[11]);
        return 1;
    }
    for(NSUInteger i=0;i<length/4;++i) {
        const auto expected=i==alignment/4?first^transform:i==alignment/4+width-1?last^transform:canary;
        if(destinationWords[i]!=expected) {
            fprintf(stderr,"Texture buffer writeback word=%lu actual=%08x expected=%08x\n",(unsigned long)i,destinationWords[i],expected);
            return 1;
        }
    }

    command=[queue commandBuffer];encoder=[command computeCommandEncoder];
    [encoder setComputePipelineState:widthPipeline];
    [encoder setTexture:input atIndex:0];[encoder setBuffer:outputBuffer offset:0 atIndex:0];
    [encoder dispatchThreadgroups:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(1,1,1)];
    [encoder endEncoding];
    if(!completed(command) || observed[0]!=width)return 1;
    printf("TEXTURE_BUFFER_TEST format=R32Uint width=%lu read=pass write=pass query=pass out_of_bounds=pass alias=pass\n",(unsigned long)width);
    return 0;
}
