// SPDX-License-Identifier: BSD-2-Clause
#pragma once

static int metalIndirectDrawTest(id<MTLDevice> device) {
    NSError *error=nil;
    auto library=diagnosticLibrary(device);
    auto kernel=[device newComputePipelineStateWithFunction:[library newFunctionWithName:@"add"] error:&error];
    auto queue=[device newCommandQueue];
    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:64 height:64 mipmapped:NO];
    td.storageMode=MTLStorageModeShared;td.usage=MTLTextureUsageRenderTarget;
    auto color=[device newTextureWithDescriptor:td];
    td.pixelFormat=MTLPixelFormatDepth32Float;td.storageMode=MTLStorageModeMemoryless;
    auto transient=[device newTextureWithDescriptor:td];
    auto pd=[MTLRenderPipelineDescriptor new];
    pd.vertexFunction=[library newFunctionWithName:@"instanced_position"];pd.fragmentFunction=[library newFunctionWithName:@"color"];
    pd.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;pd.depthAttachmentPixelFormat=MTLPixelFormatDepth32Float;
    auto pipeline=[device newRenderPipelineStateWithDescriptor:pd error:&error];
    auto ds=[MTLDepthStencilDescriptor new];ds.depthCompareFunction=MTLCompareFunctionLess;ds.depthWriteEnabled=YES;
    auto state=[device newDepthStencilStateWithDescriptor:ds];
    const float positions[]={2,2,0,1, 2,2,0,1, 2,2,0,1, -1,-1,0.25f,1, 3,-1,0.25f,1, -1,3,0.25f,1};
    const float instances[]={4,4,0,0, 0,0,0,0, 4,4,0,0};
    const uint16_t indices16[]={0,0,0,4,5,6};
    const uint32_t indices32[]={0,0,0,0,4,5,6};
    auto vertices=[device newBufferWithBytes:positions length:sizeof(positions) options:MTLResourceStorageModeShared];
    auto offsets=[device newBufferWithBytes:instances length:sizeof(instances) options:MTLResourceStorageModeShared];
    auto index16=[device newBufferWithBytes:indices16 length:sizeof(indices16) options:MTLResourceStorageModeShared];
    auto index32=[device newBufferWithBytes:indices32 length:sizeof(indices32) options:MTLResourceStorageModeShared];
    uint32_t parameters[64]{};
    const uint32_t records[][5]={
        {3,1,3,1,0}, {3,1,2,UINT32_MAX,1}, {3,1,3,UINT32_MAX,1},
        {0,1,UINT32_MAX,UINT32_MAX,0}, {UINT32_MAX,0,UINT32_MAX,UINT32_MAX,UINT32_MAX},
        // The vertex shader can use robust buffer accesses. Exercise an
        // invalid argument range independent of the shader's bounds behavior.
        {3,1,UINT32_MAX,1,0},
    };
    for(unsigned i=0;i<sizeof(records)/sizeof(records[0]);++i)memcpy(parameters+4+i*8,records[i],sizeof(records[i]));
    // The compiled GPU kernel adds seven to each input word. The actual
    // argument buffer is private, initialized to poison before that kernel.
    for(auto &word:parameters)word-=7;
    auto input=[device newBufferWithBytes:parameters length:sizeof(parameters) options:MTLResourceStorageModeShared];
    auto arguments=[device newBufferWithLength:sizeof(parameters) options:MTLResourceStorageModePrivate];
    if(!kernel || !queue || !color || !transient || !pipeline || !state || !vertices || !offsets || !index16 || !index32 ||
        !input || !arguments || arguments.contents) {
        fprintf(stderr,"Indirect draw setup failed: %s\n",error.localizedDescription.UTF8String ?: "-");return 1;
    }
    auto renderPass=[&](id<MTLCommandBuffer> commands) {
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture=color;pass.colorAttachments[0].loadAction=MTLLoadActionClear;
        pass.colorAttachments[0].clearColor=MTLClearColorMake(0,0,0,1);pass.colorAttachments[0].storeAction=MTLStoreActionStore;
        pass.depthAttachment.texture=transient;pass.depthAttachment.loadAction=MTLLoadActionClear;
        pass.depthAttachment.clearDepth=1;pass.depthAttachment.storeAction=MTLStoreActionDontCare;
        auto draw=[commands renderCommandEncoderWithDescriptor:pass];
        [draw setRenderPipelineState:pipeline];[draw setDepthStencilState:state];
        [draw setVertexBuffer:vertices offset:0 atIndex:0];[draw setVertexBuffer:offsets offset:0 atIndex:1];
        return draw;
    };
    auto failed=[&](const char *phase,id<MTLCommandBuffer> commands) {
        fprintf(stderr,"Indirect draw phase=%s status=%lu code=%ld detail=%s\n",phase,(unsigned long)commands.status,
            (long)commands.error.code,commands.error.localizedDescription.UTF8String ?: "-");
        return 1;
    };
    auto commands=[queue commandBuffer];
    auto fill=[commands blitCommandEncoder];if(!fill)return failed("initial-blit",commands);
    [fill fillBuffer:arguments range:NSMakeRange(0,arguments.length) value:0x55];[fill endEncoding];
    auto compute=[commands computeCommandEncoder];if(!compute)return failed("argument-producer",commands);
    [compute setComputePipelineState:kernel];[compute setBuffer:input offset:0 atIndex:0];[compute setBuffer:arguments offset:0 atIndex:1];
    [compute dispatchThreadgroups:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];[compute endEncoding];
    auto draw=renderPass(commands);
    if(!draw || ![draw respondsToSelector:@selector(drawPrimitives:indirectBuffer:indirectBufferOffset:)] ||
        ![draw respondsToSelector:@selector(drawIndexedPrimitives:indexType:indexBuffer:indexBufferOffset:indirectBuffer:indirectBufferOffset:)])
        return failed("render-setup",commands);
    auto scissor=[&](unsigned section){[draw setScissorRect:MTLScissorRect{section*8,8,8,8}];};
    scissor(0);
    [draw drawPrimitives:MTLPrimitiveTypeTriangle indirectBuffer:arguments indirectBufferOffset:16];
    scissor(1);
    [draw drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexType:MTLIndexTypeUInt16 indexBuffer:index16 indexBufferOffset:2
        indirectBuffer:arguments indirectBufferOffset:48];
    scissor(2);
    [draw drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexType:MTLIndexTypeUInt32 indexBuffer:index32 indexBufferOffset:4
        indirectBuffer:arguments indirectBufferOffset:80];
    scissor(3);
    [draw drawPrimitives:MTLPrimitiveTypeTriangle indirectBuffer:arguments indirectBufferOffset:112];
    scissor(4);
    [draw drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexType:MTLIndexTypeUInt16 indexBuffer:index16 indexBufferOffset:2
        indirectBuffer:arguments indirectBufferOffset:144];
    scissor(5);
    [draw drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:3 vertexCount:3 instanceCount:1 baseInstance:1];
    [draw endEncoding];
    if(!completed(commands))return failed("GPU-arguments-and-draws",commands);
    uint8_t pixels[64*64*4];
    [color getBytes:pixels bytesPerRow:64*4 fromRegion:MTLRegionMake2D(0,0,64,64) mipmapLevel:0];
    for(unsigned y=0;y<64;++y)for(unsigned x=0;x<64;++x) {
        const bool expectDraw=y>=8 && y<16 && (x<24 || (x>=40 && x<48));
        const auto *pixel=pixels+(y*64+x)*4;
        if(pixel[0]!=(expectDraw?64:0) || pixel[1]!=(expectDraw?128:0) || pixel[2]!=(expectDraw?191:0) || pixel[3]!=255) {
            fprintf(stderr,"Indirect draw readback mismatch at %u,%u: %u,%u,%u,%u\n",x,y,pixel[0],pixel[1],pixel[2],pixel[3]);return 1;
        }
    }
    auto rejected=[queue commandBuffer];
    auto invalid=renderPass(rejected);if(!invalid)return failed("invalid-render-setup",rejected);
    [invalid drawPrimitives:MTLPrimitiveTypeTriangle indirectBuffer:arguments indirectBufferOffset:176];
    [invalid endEncoding];
    auto sibling=[queue commandBuffer];
    auto independent=[device newBufferWithLength:64 options:MTLResourceStorageModeShared];
    auto siblingBlit=[sibling blitCommandEncoder];
    if(!independent || !siblingBlit)return failed("concurrent-sibling-setup",sibling);
    [siblingBlit fillBuffer:independent range:NSMakeRange(0,independent.length) value:0x62];
    [siblingBlit endEncoding];
    [rejected commit];[sibling commit];
    [rejected waitUntilCompleted];[sibling waitUntilCompleted];
    if(sibling.status!=MTLCommandBufferStatusCompleted ||
        static_cast<const uint8_t *>(independent.contents)[0]!=0x62)return failed("concurrent-sibling",sibling);
    if(rejected.status!=MTLCommandBufferStatusError || rejected.error.code!=MTLCommandBufferErrorInvalidResource)
        return failed("reject-unsigned-overflow",rejected);
    auto healthy=[queue commandBuffer];
    auto verify=[healthy blitCommandEncoder];if(!verify)return failed("queue-recovery-setup",healthy);
    [verify fillBuffer:input range:NSMakeRange(0,input.length) value:0x38];[verify endEncoding];
    if(!completed(healthy) || static_cast<const uint8_t *>(input.contents)[0]!=0x38)return failed("queue-recovery",healthy);
    puts("Metal indirect draw: private GPU arguments, indexed starts, base vertex/instance, zero work, memoryless depth, and queue recovery passed");
    return 0;
}
