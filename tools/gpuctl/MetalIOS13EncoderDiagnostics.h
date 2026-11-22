// SPDX-License-Identifier: BSD-2-Clause
#pragma once

@protocol QcomIOS13Queue <MTLCommandQueue>
- (NSUInteger)maxCommandBufferCount;
- (dispatch_queue_t)commitQueue;
- (void)setSubmissionQueue:(dispatch_queue_t)queue;
- (dispatch_queue_t)completionQueue;
- (void)setCompletionQueue:(dispatch_queue_t)queue;
- (void)finish;
@end

@protocol QcomIOS13CommandBuffer <MTLCommandBuffer>
- (NSUInteger)getListIndex;
- (void)setListIndex:(NSUInteger)index;
- (uint64_t)globalTraceObjectID;
- (NSMutableDictionary *)userDictionary;
@end

@protocol QcomIOS13ComputePipeline <MTLComputePipelineState>
@property (nonatomic) NSUInteger resourceIndex;
@property (readonly) uint64_t uniqueIdentifier;
- (uint32_t)getComputeKernelTelemetryID;
@end

@protocol QcomIOS13RenderPipeline <MTLRenderPipelineState>
@property (nonatomic) NSUInteger resourceIndex;
@property (readonly) uint64_t uniqueIdentifier;
- (uint32_t)getVertexShaderTelemetryID;
- (uint32_t)getFragmentShaderTelemetryID;
@end

@protocol QcomIOS13Visibility
- (BOOL)qcomVisibilityQueriesEnabled;
@end

@protocol QcomIOS13Blit <MTLBlitCommandEncoder>
- (void)copyFromTexture:(id<MTLTexture>)source sourceSlice:(NSUInteger)sourceSlice sourceLevel:(NSUInteger)sourceLevel
    sourceOrigin:(MTLOrigin)sourceOrigin sourceSize:(MTLSize)size toTexture:(id<MTLTexture>)destination
    destinationSlice:(NSUInteger)destinationSlice destinationLevel:(NSUInteger)destinationLevel
    destinationOrigin:(MTLOrigin)destinationOrigin options:(MTLBlitOption)options;
@end

static bool metalIOS13SparseCapabilities(id<MTLDevice> device) {
    for(const auto type:{MTLTextureType2D,MTLTextureTypeCube}) {
        const auto tile=[device sparseTileSizeWithTextureType:type pixelFormat:MTLPixelFormatRGBA8Unorm sampleCount:1];
        if(tile.width || tile.height || tile.depth || device.sparseTileSizeInBytes)return false;
    }
    auto counterBuffer=[device newBufferWithLength:32 options:MTLResourceStorageModeShared];
    auto descriptor=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:4 height:4 mipmapped:NO];
    auto texture=[device newTextureWithDescriptor:descriptor];
    if(!counterBuffer.contents || !texture)return false;
    memset(counterBuffer.contents,0xa5,counterBuffer.length);
    auto queue=[device newCommandQueue];
    auto command=[queue commandBuffer];
    auto compute=[command computeCommandEncoder];
    if(!compute || ![compute respondsToSelector:@selector(setImageblockWidth:height:)])return false;
    bool rejected=false;
    @try {
        [compute setImageblockWidth:8 height:8];
    } @catch(NSException *exception) {
        rejected=[exception.name isEqualToString:@"APINotSupported"] && [exception.reason isEqualToString:@"API is not supported"];
    }
    [compute endEncoding];
    auto blit=[command blitCommandEncoder];
    if(!rejected || ![blit respondsToSelector:@selector(getTextureAccessCounters:region:mipLevel:slice:resetCounters:countersBuffer:countersBufferOffset:)] ||
        ![blit respondsToSelector:@selector(resetTextureAccessCounters:region:mipLevel:slice:)])return false;
    const auto region=MTLRegionMake2D(0,0,1,1);
    [blit getTextureAccessCounters:texture region:region mipLevel:0 slice:0 resetCounters:YES countersBuffer:counterBuffer countersBufferOffset:8];
    [blit resetTextureAccessCounters:texture region:region mipLevel:0 slice:0];
    [blit fillBuffer:counterBuffer range:NSMakeRange(0,4) value:0x5a];
    [blit endEncoding];
    if(!completed(command))return false;
    const auto *bytes=static_cast<const uint8_t *>(counterBuffer.contents);
    for(NSUInteger i=0;i<counterBuffer.length;++i)if(bytes[i]!=(i<4?0x5a:0xa5))return false;
    return true;
}

static bool metalIOS13FixedSamplePositions(id<MTLDevice> device) {
    if(device.programmableSamplePositionsSupported)return false;
    auto queue=[device newCommandQueue];if(!queue)return false;
    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:4 height:4 mipmapped:NO];
    td.storageMode=MTLStorageModeShared;td.usage=MTLTextureUsageRenderTarget;
    auto result=[device newTextureWithDescriptor:td];if(!result)return false;
    td.textureType=MTLTextureType2DMultisample;td.storageMode=MTLStorageModePrivate;
    for(NSUInteger samples:{1u,2u,4u}) {
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];
        auto color=pass.colorAttachments[0];
        td.sampleCount=samples;
        color.texture=samples==1?result:[device newTextureWithDescriptor:td];
        if(!color.texture)return false;
        if(samples>1)color.resolveTexture=result;
        color.loadAction=MTLLoadActionClear; color.clearColor=MTLClearColorMake(samples==1,samples==2,samples==4,1);
        color.storeAction=samples==1?MTLStoreActionStore:MTLStoreActionMultisampleResolve;
        MTLSamplePosition positions[4];
        [device getDefaultSamplePositions:positions count:samples];
        // Metal.framework accepts count 0, 2 or 4 for this selector.
        [pass setSamplePositions:samples==1?nullptr:positions count:samples==1?0:samples];
        auto cb=[queue commandBuffer];auto valid=[cb renderCommandEncoderWithDescriptor:pass];
        if(!valid)return false;
        [valid endEncoding];if(!completed(cb))return false;
        uint8_t pixel[4];const uint8_t expected[]={uint8_t(samples==1?255:0),uint8_t(samples==2?255:0),uint8_t(samples==4?255:0),255};
        [result getBytes:pixel bytesPerRow:4 fromRegion:MTLRegionMake2D(0,0,1,1) mipmapLevel:0];
        if(memcmp(pixel,expected,sizeof(expected)))return false;
        if(samples==1)continue;
        const auto first=positions[0];positions[0]=positions[1];positions[1]=first;
        [pass setSamplePositions:positions count:samples];
        auto invalid=[queue commandBuffer];
        if([invalid renderCommandEncoderWithDescriptor:pass])return false;
        [invalid commit];[invalid waitUntilCompleted];
        if(invalid.status!=MTLCommandBufferStatusError ||
            ![invalid.error.localizedDescription containsString:@"sample-positions"])return false;
    }
    return true;
}

static int metalIOS13EncoderTest(id<MTLDevice> device) {
    if(!metalIOS13FixedSamplePositions(device)) {
        fputs("iOS 13 fixed sample positions mismatch\n",stderr);return 1;
    }
    if(!metalIOS13SparseCapabilities(device)) {
        fputs("iOS 13 sparse, imageblock or texture access counter behavior mismatch\n",stderr);
        return 1;
    }
    NSError *error=nil;
    auto library=diagnosticLibrary(device);
    auto kernel=[device newComputePipelineStateWithFunction:[library newFunctionWithName:@"add"] error:&error];
    auto producer=[device newCommandQueue];
    auto queue=(id<QcomIOS13Queue>)[device newCommandQueueWithMaxCommandBufferCount:4];
    if(!library || !kernel || !producer || ![queue respondsToSelector:@selector(finish)] || queue.maxCommandBufferCount!=4) {
        fprintf(stderr,"iOS 13 encoder setup failed: %s\n",error.localizedDescription.UTF8String ?: "missing queue or pipeline");return 1;
    }
    auto target=dispatch_queue_create("metalctl.encoder-submit",DISPATCH_QUEUE_SERIAL);
    auto callbacks=dispatch_queue_create("metalctl.encoder-complete",DISPATCH_QUEUE_SERIAL);
    [queue setSubmissionQueue:target];[queue setCompletionQueue:callbacks];
    if(queue.commitQueue!=target || queue.completionQueue!=callbacks)return 1;
    [queue finish];
    auto fence=[device newFence];
    auto input=[device newBufferWithLength:256 options:MTLResourceStorageModeShared];
    auto output=[device newBufferWithLength:256 options:MTLResourceStorageModeShared];
    auto heapDescriptor=[MTLHeapDescriptor new];heapDescriptor.size=65536;
    heapDescriptor.storageMode=MTLStorageModePrivate;
    auto heap=[device newHeapWithDescriptor:heapDescriptor];
    auto first=[producer commandBuffer];
    auto fill=[first blitCommandEncoder];
    if(!fence || !input.contents || !output.contents || !heap || !fill)return 1;
    memset(input.contents,0x14,input.length);memset(output.contents,0x5a,output.length);
    [fill fillBuffer:input range:NSMakeRange(0,256) value:0x31];[fill endEncoding];
    auto signal=[first resourceStateCommandEncoder];
    if(signal.device!=device)return 1;
    signal.label=@"resource fence producer";
    if(![signal.label isEqualToString:@"resource fence producer"])return 1;
    [signal updateFence:fence];[signal endEncoding];[first commit];

    auto second=(id<QcomIOS13CommandBuffer>)[queue commandBuffer];
    auto wait=[second resourceStateCommandEncoder];
    if(!wait || ![second respondsToSelector:@selector(userDictionary)])return 1;
    [wait waitForFence:fence];[wait endEncoding];
    [second setListIndex:19];second.userDictionary[@"phase"]=@"dispatch";
    const auto identity=second.globalTraceObjectID;
    if(!identity || second.globalTraceObjectID!=identity || second.getListIndex!=19 ||
        ![second.userDictionary[@"phase"] isEqual:@"dispatch"])return 1;
    auto compute=[second computeCommandEncoderWithDispatchType:MTLDispatchTypeConcurrent];
    if(!compute || compute.dispatchType!=MTLDispatchTypeSerial || kernel.staticThreadgroupMemoryLength!=0 ||
        [kernel imageblockMemoryLengthForDimensions:MTLSizeMake(8,8,1)]!=0)return 1;
    auto computeSPI=(id<QcomIOS13ComputePipeline>)kernel;
    if(![computeSPI respondsToSelector:@selector(uniqueIdentifier)])return 1;
    computeSPI.resourceIndex=17;
    if(computeSPI.resourceIndex!=17 || !computeSPI.uniqueIdentifier || computeSPI.uniqueIdentifier==identity ||
        ![computeSPI getComputeKernelTelemetryID])return 1;
    [compute setComputePipelineState:kernel];[compute useHeap:heap];
    const id<MTLResource> inputs[]={input};
    [compute useResources:inputs count:1 usage:MTLResourceUsageRead];
    [compute useResource:output usage:MTLResourceUsageWrite];
    [compute setBuffer:input offset:0 atIndex:0];[compute setBuffer:output offset:0 atIndex:1];
    [compute dispatchThreadgroups:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];[compute endEncoding];
    auto descriptorOutput=[device newBufferWithLength:output.length options:MTLResourceStorageModeShared];
    auto passDescriptor=[MTLComputePassDescriptor computePassDescriptor];
    passDescriptor.dispatchType=MTLDispatchTypeConcurrent;
    auto descriptorCompute=[second computeCommandEncoderWithDescriptor:passDescriptor];
    if(!descriptorOutput || !descriptorCompute || descriptorCompute.dispatchType!=MTLDispatchTypeSerial)return 1;
    [descriptorCompute setComputePipelineState:kernel];
    [descriptorCompute setBuffer:input offset:0 atIndex:0];
    [descriptorCompute setBuffer:descriptorOutput offset:0 atIndex:1];
    [descriptorCompute dispatchThreadgroups:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
    [descriptorCompute endEncoding];
    dispatch_sync(target,^{[second commit];[queue finish];});
    if(first.status!=MTLCommandBufferStatusCompleted)[first waitUntilCompleted];
    if(first.error || second.status!=MTLCommandBufferStatusCompleted) {
        fprintf(stderr,"Resource state fence test failed: %s / %s\n",first.error.localizedDescription.UTF8String ?: "-",
            second.error.localizedDescription.UTF8String ?: "-");return 1;
    }
    for(NSUInteger i=0;i<64;++i)if(static_cast<const uint32_t *>(output.contents)[i]!=0x31313138) {
        fprintf(stderr,"Resource state fence GPU data mismatch at %lu\n",(unsigned long)i);return 1;
    }

    if(memcmp(descriptorOutput.contents,output.contents,output.length)) {
        fputs("Concurrent compute descriptor fallback GPU data mismatch\n",stderr);
        return 1;
    }
    auto invalidDispatch=[queue commandBuffer];
    if([invalidDispatch computeCommandEncoderWithDispatchType:MTLDispatchType(2)])return 1;
    [invalidDispatch commit];[invalidDispatch waitUntilCompleted];
    if(invalidDispatch.status!=MTLCommandBufferStatusError)return 1;

    auto expired=[queue commandBufferWithUnretainedReferences];
    auto borrow=[expired computeCommandEncoder];
    if(!borrow)return 1;
    __weak id<MTLBuffer> weakBuffer=nil;
    @autoreleasepool {
        auto transient=[device newBufferWithLength:64 options:MTLResourceStorageModeShared];
        if(!transient)return 1;
        weakBuffer=transient;[borrow useResource:transient usage:MTLResourceUsageRead];
    }
    if(weakBuffer)return 1;
    [borrow endEncoding];[expired commit];[expired waitUntilCompleted];
    if(expired.status!=MTLCommandBufferStatusError || expired.error.code!=MTLCommandBufferErrorInvalidResource)return 1;

    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:64 height:64 mipmapped:NO];
    td.storageMode=MTLStorageModeShared;td.usage=MTLTextureUsageRenderTarget;
    auto color=[device newTextureWithDescriptor:td];
    td.pixelFormat=MTLPixelFormatDepth32Float_Stencil8;td.storageMode=MTLStorageModePrivate;
    auto depth=[device newTextureWithDescriptor:td],selected=[device newTextureWithDescriptor:td];
    auto pd=[MTLRenderPipelineDescriptor new];pd.vertexFunction=[library newFunctionWithName:@"position"];
    pd.fragmentFunction=[library newFunctionWithName:@"color"];pd.colorAttachments[0].pixelFormat=color.pixelFormat;
    pd.depthAttachmentPixelFormat=pd.stencilAttachmentPixelFormat=td.pixelFormat;
    if([device supportsVertexAmplificationCount:0] || ![device supportsVertexAmplificationCount:1] ||
        [device supportsVertexAmplificationCount:2] || device.programmableSamplePositionsSupported)return 1;
    pd.maxVertexAmplificationCount=1;
    auto pipeline=[device newRenderPipelineStateWithDescriptor:pd error:&error];
    MTLRenderPipelineDescriptor *multiview=[pd copy];multiview.maxVertexAmplificationCount=2;
    if([device newRenderPipelineStateWithDescriptor:multiview error:nullptr])return 1;
    auto ds=[MTLDepthStencilDescriptor new];ds.depthCompareFunction=MTLCompareFunctionAlways;ds.depthWriteEnabled=YES;
    auto state=[device newDepthStencilStateWithDescriptor:ds];
    const float points[]={-1,-1,0.25f,1,3,-1,0.75f,1,-1,3,0.25f,1};
    auto vertices=[device newBufferWithBytes:points length:sizeof(points) options:MTLResourceStorageModeShared];
    auto readDepth=[device newBufferWithLength:3*64*256 options:MTLResourceStorageModeShared];
    auto readStencil=[device newBufferWithLength:64*64 options:MTLResourceStorageModeShared];
    if(!color || !depth || !selected || !pipeline || !state || !vertices || !readDepth.contents || !readStencil.contents) {
        fprintf(stderr,"iOS 13 render test setup failed: %s\n",error.localizedDescription.UTF8String ?: "-");return 1;
    }
    if([pipeline imageblockMemoryLengthForDimensions:MTLSizeMake(8,8,1)]!=0)return 1;
    auto renderSPI=(id<QcomIOS13RenderPipeline>)pipeline;
    if(![renderSPI respondsToSelector:@selector(uniqueIdentifier)])return 1;
    renderSPI.resourceIndex=23;
    if(renderSPI.resourceIndex!=23 || !renderSPI.uniqueIdentifier || renderSPI.uniqueIdentifier==computeSPI.uniqueIdentifier ||
        ![renderSPI getVertexShaderTelemetryID] || ![renderSPI getFragmentShaderTelemetryID])return 1;
    auto draw=[queue commandBuffer];if(!draw)return 1;
    // A depth-only copy into another packed depth/stencil attachment must
    // preserve the destination stencil's previous GPU-produced value.
    auto prime=[MTLRenderPassDescriptor renderPassDescriptor];prime.stencilAttachment.texture=selected;
    prime.stencilAttachment.loadAction=MTLLoadActionClear;prime.stencilAttachment.clearStencil=83;
    prime.stencilAttachment.storeAction=MTLStoreActionStore;
    auto initialize=[draw renderCommandEncoderWithDescriptor:prime];if(!initialize)return 1;[initialize endEncoding];
    auto visibility=[device newBufferWithLength:64 options:MTLResourceStorageModeShared];
    if(!visibility.contents)return 1;
    memset(visibility.contents,0xb7,visibility.length);
    for(unsigned phase=0;phase<3;++phase) {
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture=color;pass.colorAttachments[0].loadAction=MTLLoadActionClear;
        pass.colorAttachments[0].storeAction=MTLStoreActionUnknown;pass.depthAttachment.texture=depth;pass.stencilAttachment.texture=depth;
        pass.depthAttachment.loadAction=pass.stencilAttachment.loadAction=MTLLoadActionClear;
        pass.depthAttachment.clearDepth=1;pass.stencilAttachment.clearStencil=37;
        pass.depthAttachment.storeAction=pass.stencilAttachment.storeAction=MTLStoreActionUnknown;
        pass.visibilityResultBuffer=visibility;
        auto encoder=[draw renderCommandEncoderWithDescriptor:pass];if(!encoder)return 1;
        [encoder setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:16];
        [encoder setRenderPipelineState:pipeline];[encoder setDepthStencilState:state];
        [encoder useHeap:heap stages:MTLRenderStageVertex];
        [encoder useResource:vertices usage:MTLResourceUsageRead stages:MTLRenderStageVertex];
        [encoder setVertexBuffer:vertices offset:0 atIndex:0];
        const MTLVertexAmplificationViewMapping identity{};
        [encoder setVertexAmplificationCount:1 viewMappings:phase?&identity:nullptr];
        [encoder setDepthClipMode:MTLDepthClipModeClip];[encoder setDepthBias:0 slopeScale:phase==1?2:0 clamp:0.125f];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [encoder setColorStoreAction:MTLStoreActionStore atIndex:0];
        [encoder setDepthStoreAction:MTLStoreActionStore];[encoder setStencilStoreAction:MTLStoreActionStore];
        [encoder setColorStoreActionOptions:MTLStoreActionOptionNone atIndex:0];[encoder endEncoding];
        auto blit=(id<QcomIOS13Blit>)[draw blitCommandEncoder];
        if(![blit respondsToSelector:@selector(copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toTexture:destinationSlice:destinationLevel:destinationOrigin:options:)])return 1;
        const auto origin=MTLOriginMake(0,0,0);const auto size=MTLSizeMake(64,64,1);
        [blit optimizeContentsForGPUAccess:color];[blit optimizeContentsForCPUAccess:color slice:0 level:0];
        [blit copyFromTexture:depth sourceSlice:0 sourceLevel:0 sourceOrigin:origin sourceSize:size
            toTexture:selected destinationSlice:0 destinationLevel:0 destinationOrigin:origin options:MTLBlitOptionDepthFromDepthStencil];
        [blit copyFromTexture:selected sourceSlice:0 sourceLevel:0 sourceOrigin:origin sourceSize:size
            toBuffer:readDepth destinationOffset:phase*64*256 destinationBytesPerRow:256 destinationBytesPerImage:0
            options:MTLBlitOptionDepthFromDepthStencil];
        if(phase==2)[blit copyFromTexture:selected sourceSlice:0 sourceLevel:0 sourceOrigin:origin sourceSize:size
            toBuffer:readStencil destinationOffset:0 destinationBytesPerRow:64 destinationBytesPerImage:0
            options:MTLBlitOptionStencilFromDepthStencil];
        [blit endEncoding];
    }
    if(!completed(draw))return 1;
    const auto *depths=static_cast<const float *>(readDepth.contents);
    constexpr unsigned center=32*64+32;
    const float firstDepth=depths[center],biased=depths[4096+center],lastDepth=depths[8192+center];
    unsigned char pixel[4];[color getBytes:pixel bytesPerRow:4 fromRegion:MTLRegionMake2D(32,32,1,1) mipmapLevel:0];
    if(!(firstDepth>0.25f && firstDepth<0.5f && biased>firstDepth+0.0001f && biased<1.0f && lastDepth==firstDepth) ||
        static_cast<const uint8_t *>(readStencil.contents)[center]!=83 || pixel[0]!=64 || pixel[1]!=128 || pixel[2]!=191 || pixel[3]!=255) {
        fprintf(stderr,"Late store/depth bias/plane copy GPU mismatch: depth=%g/%g/%g stencil=%u rgba=%u,%u,%u,%u\n",
            firstDepth,biased,lastDepth,static_cast<const uint8_t *>(readStencil.contents)[center],pixel[0],pixel[1],pixel[2],pixel[3]);return 1;
    }
    if(![(id<QcomIOS13Visibility>)device qcomVisibilityQueriesEnabled]) {
        for(const auto mode:{MTLVisibilityResultModeBoolean,MTLVisibilityResultModeCounting}) {
            auto rejected=[queue commandBuffer];
            auto pass=[MTLRenderPassDescriptor renderPassDescriptor];
            pass.visibilityResultBuffer=visibility;
            pass.colorAttachments[0].texture=color;
            pass.colorAttachments[0].storeAction=MTLStoreActionStore;
            auto encoder=[rejected renderCommandEncoderWithDescriptor:pass];
            if(!encoder)return 1;
            [encoder setVisibilityResultMode:mode offset:16];
            [encoder endEncoding];
            [rejected commit];[rejected waitUntilCompleted];
            if(rejected.status!=MTLCommandBufferStatusError ||
                ![rejected.error.localizedDescription containsString:@"Active visibility queries are unsupported"])return 1;
        }
    }
    const auto *visibilityBytes=static_cast<const uint8_t *>(visibility.contents);
    for(NSUInteger i=0;i<visibility.length;++i)if(visibilityBytes[i]!=0xb7) {
        fprintf(stderr,"Disabled visibility wrote byte %lu\n",(unsigned long)i);return 1;
    }
    puts("iOS 13 Metal encoders: queue finish, native fence, resource lifetime, late stores, depth bias, planar copy, identity vertex amplification, sparse capability ABI and concurrent fallback passed");
    return 0;
}
