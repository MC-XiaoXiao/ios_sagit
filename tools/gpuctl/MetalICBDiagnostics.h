// SPDX-License-Identifier: BSD-2-Clause
#pragma once

static int indirectCommandBufferTest(id<MTLDevice> device) {
    auto failed=[](const char *phase,id<MTLCommandBuffer> commands=nil) {
        fprintf(stderr,"ICB phase=%s status=%lu code=%ld error=%s\n",phase,(unsigned long)commands.status,
            (long)commands.error.code,commands.error.localizedDescription.UTF8String ?: "-");
        return 1;
    };
    NSError *error=nil;
    auto library=diagnosticLibrary(device);
    auto queue=[device newCommandQueue];
    auto pd=[MTLRenderPipelineDescriptor new];
    pd.vertexFunction=[library newFunctionWithName:@"position"];
    pd.fragmentFunction=[library newFunctionWithName:@"color"];
    pd.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;pd.supportIndirectCommandBuffers=YES;
    auto pipeline=[device newRenderPipelineStateWithDescriptor:pd error:&error];
    auto cd=[MTLComputePipelineDescriptor new];cd.computeFunction=[library newFunctionWithName:@"add"];
    cd.supportIndirectCommandBuffers=YES;
    auto computePipeline=[device newComputePipelineStateWithDescriptor:cd options:MTLPipelineOptionNone reflection:nullptr error:&error];
    if(!library || !queue || !pipeline.supportIndirectCommandBuffers || !computePipeline.supportIndirectCommandBuffers ||
        ![device respondsToSelector:@selector(newIndirectCommandBufferWithDescriptor:maxCommandCount:options:)]) {
        fprintf(stderr,"ICB pipeline setup failed: %s\n",error.localizedDescription.UTF8String ?: "-");return 1;
    }

    auto rd=[MTLIndirectCommandBufferDescriptor new];
    rd.commandTypes=MTLIndirectCommandTypeDraw|MTLIndirectCommandTypeDrawIndexed;
    rd.inheritBuffers=NO;rd.inheritPipelineState=NO;rd.maxVertexBufferBindCount=1;
    auto source=[device newIndirectCommandBufferWithDescriptor:rd maxCommandCount:4 options:MTLResourceStorageModePrivate];
    auto copied=[device newIndirectCommandBufferWithDescriptor:rd maxCommandCount:4 options:MTLResourceStorageModeShared];
    if(source.size!=4 || copied.size!=4 || source.device!=device || copied.device!=device)return failed("render-table");
    auto quad=[&](float left,float right) {
        const float p[]={left,-1,0,1, right,-1,0,1, left,1,0,1,
            right,-1,0,1, right,1,0,1, left,1,0,1};
        return [device newBufferWithBytes:p length:sizeof(p) options:MTLResourceStorageModeShared];
    };
    const uint16_t indexValues[]={0,1,2,3,4,5};
    auto left=quad(-1,0),right=quad(0,1);
    auto indices=[device newBufferWithBytes:indexValues length:sizeof(indexValues) options:MTLResourceStorageModeShared];
    auto leftCommand=[source indirectRenderCommandAtIndex:0],rightCommand=[source indirectRenderCommandAtIndex:1];
    if(!left || !right || !indices || !leftCommand || !rightCommand)return failed("render-resources");
    [leftCommand setRenderPipelineState:pipeline];[leftCommand setVertexBuffer:left offset:0 atIndex:0];
    [leftCommand drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6 instanceCount:1 baseInstance:0];
    [rightCommand setRenderPipelineState:pipeline];[rightCommand setVertexBuffer:right offset:0 atIndex:0];
    [rightCommand drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:6 indexType:MTLIndexTypeUInt16
        indexBuffer:indices indexBufferOffset:0 instanceCount:1 baseVertex:0 baseInstance:0];
    MTLIndirectCommandBufferExecutionRange selection={1,2};
    auto rangeUpload=[device newBufferWithBytes:&selection length:sizeof(selection) options:MTLResourceStorageModeShared];
    auto range=[device newBufferWithLength:16 options:MTLResourceStorageModePrivate];
    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:64 height:16 mipmapped:NO];
    td.storageMode=MTLStorageModeShared;td.usage=MTLTextureUsageRenderTarget;
    auto texture=[device newTextureWithDescriptor:td];
    if(!rangeUpload || !range || !texture)return failed("render-range-resources");
    auto encodePass=[&](id<MTLCommandBuffer> buffer) {
        auto descriptor=[MTLRenderPassDescriptor renderPassDescriptor];
        descriptor.colorAttachments[0].texture=texture;descriptor.colorAttachments[0].storeAction=MTLStoreActionStore;
        descriptor.colorAttachments[0].loadAction=MTLLoadActionClear;descriptor.colorAttachments[0].clearColor=MTLClearColorMake(0,0,0,1);
        auto encoder=[buffer renderCommandEncoderWithDescriptor:descriptor];
        [encoder useResource:left usage:MTLResourceUsageRead stages:MTLRenderStageVertex];
        [encoder useResource:right usage:MTLResourceUsageRead stages:MTLRenderStageVertex];
        [encoder useResource:indices usage:MTLResourceUsageRead stages:MTLRenderStageVertex];
        return encoder;
    };
    auto checkPixels=[&](bool drawLeft,bool drawRight) {
        uint8_t pixels[64*16*4];
        [texture getBytes:pixels bytesPerRow:256 fromRegion:MTLRegionMake2D(0,0,64,16) mipmapLevel:0];
        for(unsigned i=0;i<64*16;++i) {
            bool expected=(i%64<32)?drawLeft:drawRight;
            const auto *pixel=pixels+4*i;
            if(pixel[0]!=(expected?64:0) || pixel[1]!=(expected?128:0) || pixel[2]!=(expected?191:0) || pixel[3]!=255) {
                fprintf(stderr,"ICB render at %u,%u returned %u,%u,%u,%u\n",i%64,i/64,pixel[0],pixel[1],pixel[2],pixel[3]);return false;
            }
        }
        return true;
    };
    auto first=[queue commandBuffer];
    auto blit=[first blitCommandEncoder];if(!blit)return failed("blit",first);
    [blit fillBuffer:range range:NSMakeRange(0,16) value:0xa5];
    [blit copyFromBuffer:rangeUpload sourceOffset:0 toBuffer:range destinationOffset:4 size:sizeof(selection)];
    [blit copyIndirectCommandBuffer:source sourceRange:NSMakeRange(0,2) destination:copied destinationIndex:1];
    [blit resetCommandsInBuffer:copied withRange:NSMakeRange(2,1)];
    [blit optimizeIndirectCommandBuffer:copied withRange:NSMakeRange(1,2)];[blit endEncoding];
    auto render=encodePass(first);if(!render)return failed("private-range-pass",first);
    [render executeCommandsInBuffer:copied indirectBuffer:range indirectBufferOffset:4];[render endEncoding];
    if(!completed(first) || !checkPixels(true,false))return failed("private-range-render",first);
    auto second=[queue commandBuffer];render=encodePass(second);if(!render)return failed("indexed-pass",second);
    [render executeCommandsInBuffer:source withRange:NSMakeRange(1,1)];[render endEncoding];
    if(!completed(second) || !checkPixels(false,true))return failed("indexed-render",second);
    [rightCommand reset];
    [source resetWithRange:NSMakeRange(0,1)];
    auto empty=[queue commandBuffer];render=encodePass(empty);if(!render)return failed("empty-pass",empty);
    [render executeCommandsInBuffer:source withRange:NSMakeRange(0,4)];[render endEncoding];
    if(!completed(empty) || !checkPixels(false,false))return failed("reset-empty-render",empty);

    auto kd=[MTLIndirectCommandBufferDescriptor new];
    kd.commandTypes=MTLIndirectCommandTypeConcurrentDispatch;
    kd.inheritPipelineState=YES;kd.inheritBuffers=NO;kd.maxKernelBufferBindCount=2;
    auto kernels=[device newIndirectCommandBufferWithDescriptor:kd maxCommandCount:4 options:MTLResourceStorageModePrivate];
    auto input=[device newBufferWithLength:128*4 options:MTLResourceStorageModeShared];
    auto output=[device newBufferWithLength:128*4 options:MTLResourceStorageModeShared];
    if(kernels.size!=4 || !input.contents || !output.contents)return failed("compute-resources");
    auto *values=static_cast<uint32_t *>(input.contents);
    for(unsigned i=0;i<128;++i)values[i]=i*17;
    memset(output.contents,0x5a,output.length);
    for(unsigned i=0;i<2;++i) {
        auto record=[kernels indirectComputeCommandAtIndex:i+1];if(!record)return failed("compute-slot");
        [record setKernelBuffer:input offset:i*64*4 atIndex:0];[record setKernelBuffer:output offset:i*64*4 atIndex:1];
        if(i)[record setBarrier];
        [record concurrentDispatchThreadgroups:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
    }
    auto dispatch=[queue commandBuffer];auto compute=[dispatch computeCommandEncoder];if(!compute)return failed("compute-encoder",dispatch);
    [compute setComputePipelineState:computePipeline];[compute useResource:input usage:MTLResourceUsageRead];
    [compute useResource:output usage:MTLResourceUsageWrite];
    [compute executeCommandsInBuffer:kernels withRange:NSMakeRange(1,3)];[compute endEncoding];
    if(!completed(dispatch))return failed("compute-dispatch",dispatch);
    const auto *observed=static_cast<const uint32_t *>(output.contents);
    for(unsigned i=0;i<128;++i)if(observed[i]!=values[i]+7) {
        fprintf(stderr,"ICB compute mismatch at %u: %u\n",i,observed[i]);return 1;
    }

    auto rejected=[queue commandBuffer];
    compute=[rejected computeCommandEncoder];if(!compute)return failed("range-negative-encoder",rejected);
    [compute executeCommandsInBuffer:kernels withRange:NSMakeRange(3,2)];[compute endEncoding];
    [rejected commit];[rejected waitUntilCompleted];
    if(rejected.status!=MTLCommandBufferStatusError || rejected.error.code!=MTLCommandBufferErrorInvalidResource)
        return failed("reject-range",rejected);
    puts("CPU indirect command buffers: GPU render and compute readback, private execution range, copy/reset and bounds passed");
    return 0;
}
