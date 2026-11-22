// SPDX-License-Identifier: BSD-2-Clause
#pragma once

@interface NSObject (QcomResourceFactoryDiagnostics)
- (id<MTLBuffer>)newBufferWithIOSurface:(IOSurfaceRef)surface;
- (IOSurfaceRef)iosurface;
- (uint32_t)swizzleKey;
- (BOOL)isComplete;
- (void)waitUntilComplete;
- (id<MTLTexture>)newTextureWithBytesNoCopy:(void *)bytes length:(NSUInteger)length
    descriptor:(MTLTextureDescriptor *)descriptor deallocator:(void (^)(void *, NSUInteger))deallocator;
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options atOffset:(NSUInteger)offset;
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor atOffset:(NSUInteger)offset;
@end

namespace ResourceFactoryDiagnostics {
static void waitForCleanup(id<MTLCommandQueue> queue) {
    if([(id)queue respondsToSelector:@selector(qcomWaitForRetiredCleanup)])
        [(id<QcomRetiredCleanupDiagnostics>)queue qcomWaitForRetiredCleanup];
}

static bool textureReadback(id<MTLCommandQueue> queue,id<MTLTexture> texture,uint32_t pixel) {
    const NSUInteger rowBytes=64;
    auto buffer=[queue.device newBufferWithLength:rowBytes*texture.height options:MTLResourceStorageModeShared];
    auto commands=[queue commandBuffer];
    auto blit=[commands blitCommandEncoder];
    if(!blit || !buffer.contents)return false;
    [blit copyFromTexture:texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
        sourceSize:MTLSizeMake(texture.width,texture.height,1) toBuffer:buffer destinationOffset:0
        destinationBytesPerRow:rowBytes destinationBytesPerImage:0];
    [blit endEncoding];
    [commands commit];
    [commands waitUntilCompleted];
    waitForCleanup(queue);
    if(commands.status!=MTLCommandBufferStatusCompleted) {
        fprintf(stderr,"Resource texture readback failed: %s\n",commands.error.localizedDescription.UTF8String);
        return false;
    }
    const auto *bytes=static_cast<const uint8_t *>(buffer.contents);
    for(NSUInteger row=0;row<texture.height;++row) {
        const auto *pixels=reinterpret_cast<const uint32_t *>(bytes+row*rowBytes);
        for(NSUInteger column=0;column<texture.width;++column)if(pixels[column]!=pixel)return false;
    }
    return true;
}

static bool clientTexture(id<MTLCommandQueue> queue,MTLTextureDescriptor *descriptor) {
    auto device=queue.device;
    const NSUInteger page=getpagesize();
    const uint32_t pixel=0xab1357cdu;
    __block unsigned released=0;
    __block bool correctRelease=false;
    @autoreleasepool {
        void *mapping=mmap(nullptr,page,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
        if(mapping==MAP_FAILED)return false;
        auto release=^(void *bytes,NSUInteger length) {
            ++released;
            correctRelease=bytes==mapping && length==page;
            if(correctRelease)munmap(bytes,length);
        };
        if([(id)device newTextureWithBytesNoCopy:mapping length:1 descriptor:descriptor deallocator:release])return false;
        if(released)return false;
        MTLTextureDescriptor *oversized=[descriptor copy];
        oversized.height=page;
        if([(id)device newTextureWithBytesNoCopy:mapping length:page descriptor:oversized deallocator:release])return false;
        if(released)return false;
        __attribute__((objc_precise_lifetime)) id<MTLTexture> texture=
            [(id)device newTextureWithBytesNoCopy:mapping length:page descriptor:descriptor deallocator:release];
        if(!texture){munmap(mapping,page);return false;}
        __attribute__((objc_precise_lifetime)) id<MTLTexture> view=[texture newTextureViewWithPixelFormat:texture.pixelFormat];
        if(!view || texture.buffer || texture.iosurface || released)return false;
        texture=nil;
        if(released)return false;
        for(NSUInteger row=0;row<view.height;++row) {
            auto *pixels=reinterpret_cast<uint32_t *>(static_cast<uint8_t *>(mapping)+row*64);
            for(NSUInteger column=0;column<view.width;++column)pixels[column]=pixel;
        }
        if(!textureReadback(queue,view,pixel) || released)return false;
    }
    return released==1 && correctRelease;
}

static bool surfaceBuffer(id<MTLCommandQueue> queue,MTLTextureDescriptor *descriptor) {
    auto device=queue.device;
    const NSUInteger rowBytes=64,bytes=rowBytes*descriptor.height;
    IOSurfaceRef surface=IOSurfaceCreate((__bridge CFDictionaryRef)@{
        (__bridge NSString *)kIOSurfaceWidth:@(descriptor.width),(__bridge NSString *)kIOSurfaceHeight:@(descriptor.height),
        (__bridge NSString *)kIOSurfaceBytesPerElement:@4,(__bridge NSString *)kIOSurfaceBytesPerRow:@(rowBytes),
        (__bridge NSString *)kIOSurfaceAllocSize:@(bytes),(__bridge NSString *)kIOSurfacePixelFormat:@(0x52474241u)});
    if(!surface)return false;
    __attribute__((objc_precise_lifetime)) id<MTLBuffer> buffer=[(id)device newBufferWithIOSurface:surface];
    auto texture=[device newTextureWithDescriptor:descriptor iosurface:surface plane:0];
    bool valid=buffer && texture && texture.iosurface==surface && !texture.shareable && ![texture newSharedTextureHandle] &&
        buffer.length==bytes && [(id)buffer iosurface]==surface &&
        buffer.contents==IOSurfaceGetBaseAddress(surface);
    if(valid && IOSurfaceLock(surface,0,nullptr)==KERN_SUCCESS) {
        memset(buffer.contents,0x7b,buffer.length);
        valid=IOSurfaceUnlock(surface,0,nullptr)==KERN_SUCCESS;
    } else valid=false;
    CFRelease(surface);
    return valid && textureReadback(queue,texture,0x7b7b7b7bu);
}

static bool sharedTexture(id<MTLCommandQueue> queue,MTLTextureDescriptor *descriptor) {
    auto device=queue.device;
    auto shared=[device newSharedTextureWithDescriptor:descriptor];
    if(!shared.shareable || shared.iosurface)return false;
    shared.label=@"resource-factory";
    auto handle=[shared newSharedTextureHandle];
    auto imported=[device newSharedTextureWithHandle:handle];
    if(handle.device.registryID!=device.registryID || !imported.shareable || imported.iosurface ||
        ![imported.label isEqualToString:shared.label] || shared.pixelFormat!=imported.pixelFormat ||
        shared.width!=imported.width || shared.height!=imported.height || shared.usage!=imported.usage ||
        shared.storageMode!=imported.storageMode)return false;
    auto view=[shared newTextureViewWithPixelFormat:MTLPixelFormatBGRA8Unorm];
    if(!view || view.shareable || [view newSharedTextureHandle])return false;
    uint32_t pixels[11*7];
    for(auto &pixel:pixels)pixel=0xa55a1080u;
    [shared replaceRegion:MTLRegionMake2D(0,0,11,7) mipmapLevel:0 withBytes:pixels bytesPerRow:11*sizeof(uint32_t)];
    return textureReadback(queue,imported,pixels[0]);
}

static bool placementHeap(id<MTLDevice> device,MTLTextureDescriptor *descriptor) {
    auto hd=[MTLHeapDescriptor new];
    hd.size=16384;
    hd.storageMode=MTLStorageModeShared;
    hd.type=MTLHeapTypePlacement;
    auto heap=[device newHeapWithDescriptor:hd];
    if(!heap)return false;
    auto buffer=[(id)heap newBufferWithLength:512 options:MTLResourceStorageModeShared atOffset:256];
    auto texture=[(id)heap newTextureWithDescriptor:descriptor atOffset:2048];
    return buffer.heap==heap && buffer.heapOffset==256 && texture.heap==heap && texture.heapOffset==2048;
}

static bool textureSwizzleKey(id<MTLDevice> device,MTLTextureDescriptor *descriptor) {
    MTLTextureDescriptor *swizzled=[descriptor copy];
    swizzled.swizzle=MTLTextureSwizzleChannelsMake(MTLTextureSwizzleBlue,MTLTextureSwizzleZero,
        MTLTextureSwizzleOne,MTLTextureSwizzleRed);
    const auto check=[&](MTLTextureDescriptor *d,uint32_t expected) {
        auto texture=[device newTextureWithDescriptor:d];
        return texture && [(id)d swizzleKey]==expected && [(id)texture swizzleKey]==expected;
    };
    return check(descriptor,0x05040302u) && check(swizzled,0x02010004u);
}

static bool completionWriters(id<MTLCommandQueue> firstQueue,id<MTLCommandQueue> secondQueue,
    id<MTLCommandQueue> controlQueue,id<MTLTexture> a,id<MTLTexture> b,id observer) {
    if(!a || !b || !observer || ![(id)a respondsToSelector:@selector(waitUntilComplete)] ||
        ![observer respondsToSelector:@selector(isComplete)] || ![observer isComplete])return false;
    auto event=[controlQueue.device newEvent];
    if(!event)return false;
    auto write=[&](id<MTLCommandQueue> queue,id<MTLTexture> texture,MTLClearColor color,uint64_t gate) -> id<MTLCommandBuffer> {
        auto cb=[queue commandBufferWithUnretainedReferences];
        if(gate)[cb encodeWaitForEvent:event value:gate];
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];
        auto attachment=pass.colorAttachments[0];
        attachment.texture=texture;attachment.clearColor=color;
        attachment.loadAction=MTLLoadActionClear;attachment.storeAction=MTLStoreActionStore;
        auto render=[cb renderCommandEncoderWithDescriptor:pass];
        if(!render)return nil;
        [render endEncoding];return cb;
    };
    auto signal=[&](uint64_t value) {
        auto cb=[controlQueue commandBuffer];
        [cb encodeSignalEvent:event value:value];[cb commit];[cb waitUntilCompleted];
        return cb.status==MTLCommandBufferStatusCompleted;
    };

    // An enqueued reservation has no producer event. A committed command
    // behind the reservation cannot publish a GPU resource event either.
    auto reservation=write(controlQueue,a,MTLClearColorMake(0,0,1,1),0);
    auto behind=write(controlQueue,b,MTLClearColorMake(0,0,1,1),0);
    if(!reservation || !behind)return false;
    [reservation enqueue];[behind commit];
    if(![observer isComplete])return false;
    [observer waitUntilComplete];
    if(reservation.status!=MTLCommandBufferStatusEnqueued || behind.status!=MTLCommandBufferStatusCommitted)return false;
    [reservation commit];[behind waitUntilCompleted];
    if(behind.status!=MTLCommandBufferStatusCompleted)return false;

    auto first=write(firstQueue,a,MTLClearColorMake(1,0,0,1),1);
    auto second=write(secondQueue,b,MTLClearColorMake(0,1,0,1),2);
    if(!first || !second)return false;
    auto callback=dispatch_semaphore_create(0);
    [second addScheduledHandler:^(__unused id<MTLCommandBuffer> commands) {
        [observer waitUntilComplete];
        dispatch_semaphore_signal(callback);
    }];
    [first commit];
    const bool firstAliasPending=![observer isComplete];
    [second commit];
    auto waited=dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT,0),^{
        [observer waitUntilComplete];dispatch_semaphore_signal(waited);
    });
    const bool firstSignal=signal(1);
    [first waitUntilCompleted];
    const bool heldSecond=![observer isComplete] &&
        dispatch_semaphore_wait(waited,dispatch_time(DISPATCH_TIME_NOW,20*NSEC_PER_MSEC))!=0;
    const bool secondSignal=signal(2);
    const auto deadline=dispatch_time(DISPATCH_TIME_NOW,2*NSEC_PER_SEC);
    const bool returned=heldSecond && dispatch_semaphore_wait(waited,deadline)==0;
    const bool callbackReturned=dispatch_semaphore_wait(callback,deadline)==0;
    if(!firstAliasPending || !firstSignal || !secondSignal || !returned || !callbackReturned ||
        first.status!=MTLCommandBufferStatusCompleted || ![observer isComplete])return false;
    [second waitUntilCompleted];
    return second.status==MTLCommandBufferStatusCompleted && textureReadback(controlQueue,b,0xff00ff00u);
}

static bool resourceCompletion(id<MTLCommandQueue> firstQueue,id<MTLCommandQueue> secondQueue,
    id<MTLCommandQueue> controlQueue) {
    auto device=controlQueue.device;
    auto d=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:4 height:4 mipmapped:NO];
    d.storageMode=MTLStorageModeShared;
    d.usage=MTLTextureUsageRenderTarget|MTLTextureUsagePixelFormatView;
    __attribute__((objc_precise_lifetime)) id<MTLBuffer> backing=[device newBufferWithLength:256 options:MTLResourceStorageModeShared];
    __attribute__((objc_precise_lifetime)) id<MTLTexture> texture=[backing newTextureWithDescriptor:d offset:0 bytesPerRow:64];
    __attribute__((objc_precise_lifetime)) id<MTLTexture> view=[texture newTextureViewWithPixelFormat:d.pixelFormat];
    if(!completionWriters(firstQueue,secondQueue,controlQueue,texture,view,backing)) {
        fputs("Buffer-backed texture completion failed\n",stderr);return false;
    }
    IOSurfaceRef surface=IOSurfaceCreate((__bridge CFDictionaryRef)@{
        (__bridge NSString *)kIOSurfaceWidth:@4,(__bridge NSString *)kIOSurfaceHeight:@4,
        (__bridge NSString *)kIOSurfaceBytesPerElement:@4,(__bridge NSString *)kIOSurfaceBytesPerRow:@64,
        (__bridge NSString *)kIOSurfaceAllocSize:@256,(__bridge NSString *)kIOSurfacePixelFormat:@(0x52474241u)});
    if(!surface)return false;
    __attribute__((objc_precise_lifetime)) id<MTLTexture> a=[device newTextureWithDescriptor:d iosurface:surface plane:0];
    __attribute__((objc_precise_lifetime)) id<MTLTexture> b=[device newTextureWithDescriptor:d iosurface:surface plane:0];
    CFRelease(surface);
    if(!completionWriters(firstQueue,secondQueue,controlQueue,a,b,b)) {
        fputs("IOSurface alias completion failed\n",stderr);return false;
    }
    puts("RESOURCE_COMPLETION backing=pass iosurface=pass queues=2 enqueue=pass callback=pass readback=pass");
    return true;
}

static int run(id<MTLDevice> device) {
    auto descriptor=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:11 height:7 mipmapped:NO];
    descriptor.storageMode=MTLStorageModeShared;
    descriptor.usage=MTLTextureUsageShaderRead|MTLTextureUsagePixelFormatView;
    if([device minimumLinearTextureAlignmentForPixelFormat:descriptor.pixelFormat]!=64)return 1;
    if(!textureSwizzleKey(device,descriptor)){fputs("Texture swizzle key mismatch\n",stderr);return 1;}
    @autoreleasepool {
        auto firstQueue=[device newCommandQueue],secondQueue=[device newCommandQueue],controlQueue=[device newCommandQueue];
        if(!firstQueue || !secondQueue || !controlQueue)return 1;
        if(!resourceCompletion(firstQueue,secondQueue,controlQueue))return 1;
        // Native work and handlers have completed. The detached arrays can
        // still own textures and command buffers until the cleanup barriers.
        waitForCleanup(firstQueue);waitForCleanup(secondQueue);waitForCleanup(controlQueue);
    }
    auto queue=[device newCommandQueue];
    if(!queue){fputs("Factory queue creation after resource completion failed\n",stderr);return 1;}
    if(!clientTexture(queue,descriptor)){fputs("Client-backed texture import failed\n",stderr);return 1;}
    if(!surfaceBuffer(queue,descriptor)){fputs("IOSurface buffer import failed\n",stderr);return 1;}
    if(!placementHeap(device,descriptor)){fputs("Placement heap compatibility failed\n",stderr);return 1;}
    if(!sharedTexture(queue,descriptor)){fputs("Shared texture handle round trip failed\n",stderr);return 1;}
    descriptor.pixelFormat=MTLPixelFormatRGBA8Unorm_sRGB;
    if(!sharedTexture(queue,descriptor)){fputs("Shared sRGB texture handle round trip failed\n",stderr);return 1;}
    puts("Resource factories and shared texture handle round trip passed");
    return 0;
}
}
