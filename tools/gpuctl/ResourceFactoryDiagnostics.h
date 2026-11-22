// SPDX-License-Identifier: BSD-2-Clause
#pragma once

@interface NSObject (QcomResourceFactoryDiagnostics)
- (id<MTLBuffer>)newBufferWithIOSurface:(IOSurfaceRef)surface;
- (IOSurfaceRef)iosurface;
- (uint32_t)swizzleKey;
- (id<MTLTexture>)newTextureWithBytesNoCopy:(void *)bytes length:(NSUInteger)length
    descriptor:(MTLTextureDescriptor *)descriptor deallocator:(void (^)(void *, NSUInteger))deallocator;
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options atOffset:(NSUInteger)offset;
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor atOffset:(NSUInteger)offset;
@end

namespace ResourceFactoryDiagnostics {
static bool textureReadback(id<MTLDevice> device,id<MTLTexture> texture,uint32_t pixel) {
    const NSUInteger rowBytes=64;
    auto buffer=[device newBufferWithLength:rowBytes*texture.height options:MTLResourceStorageModeShared];
    auto queue=[device newCommandQueue];
    auto commands=[queue commandBuffer];
    auto blit=[commands blitCommandEncoder];
    if(!blit || !buffer.contents)return false;
    [blit copyFromTexture:texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
        sourceSize:MTLSizeMake(texture.width,texture.height,1) toBuffer:buffer destinationOffset:0
        destinationBytesPerRow:rowBytes destinationBytesPerImage:0];
    [blit endEncoding];
    [commands commit];
    [commands waitUntilCompleted];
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

static bool clientTexture(id<MTLDevice> device,MTLTextureDescriptor *descriptor) {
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
        if(!textureReadback(device,view,pixel) || released)return false;
    }
    return released==1 && correctRelease;
}

static bool surfaceBuffer(id<MTLDevice> device,MTLTextureDescriptor *descriptor) {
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
    return valid && textureReadback(device,texture,0x7b7b7b7bu);
}

static bool sharedTexture(id<MTLDevice> device,MTLTextureDescriptor *descriptor) {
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
    return textureReadback(device,imported,pixels[0]);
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

static int run(id<MTLDevice> device) {
    auto descriptor=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:11 height:7 mipmapped:NO];
    descriptor.storageMode=MTLStorageModeShared;
    descriptor.usage=MTLTextureUsageShaderRead|MTLTextureUsagePixelFormatView;
    if([device minimumLinearTextureAlignmentForPixelFormat:descriptor.pixelFormat]!=64)return 1;
    if(!textureSwizzleKey(device,descriptor)){fputs("Texture swizzle key mismatch\n",stderr);return 1;}
    if(!clientTexture(device,descriptor)){fputs("Client-backed texture import failed\n",stderr);return 1;}
    if(!surfaceBuffer(device,descriptor)){fputs("IOSurface buffer import failed\n",stderr);return 1;}
    if(!placementHeap(device,descriptor)){fputs("Placement heap compatibility failed\n",stderr);return 1;}
    if(!sharedTexture(device,descriptor)){fputs("Shared texture handle round trip failed\n",stderr);return 1;}
    descriptor.pixelFormat=MTLPixelFormatRGBA8Unorm_sRGB;
    if(!sharedTexture(device,descriptor)){fputs("Shared sRGB texture handle round trip failed\n",stderr);return 1;}
    puts("Resource factories and shared texture handle round trip passed");
    return 0;
}
}
