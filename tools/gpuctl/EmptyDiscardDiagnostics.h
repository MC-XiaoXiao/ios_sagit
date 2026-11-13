// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <vector>

@protocol QcomEmptyDiscardDiagnostics
- (BOOL)qcomSetEmptyDiscardElisionEnabled:(BOOL)enabled;
- (NSDictionary *)qcomEmptyDiscardStatistics;
- (BOOL)qcomSetGMEMEnabled:(BOOL)enabled;
- (BOOL)qcomSetGMEMAutomatic;
@end

namespace EmptyDiscardDiagnostic {
static bool done(id<MTLCommandBuffer> cb) {
    __block unsigned scheduled=0,retired=0;
    [cb addScheduledHandler:^(id<MTLCommandBuffer>){__atomic_add_fetch(&scheduled,1,__ATOMIC_RELAXED);}];
    [cb addCompletedHandler:^(id<MTLCommandBuffer>){__atomic_add_fetch(&retired,1,__ATOMIC_RELAXED);}];
    return completed(cb) && __atomic_load_n(&scheduled,__ATOMIC_RELAXED)==1 &&
        __atomic_load_n(&retired,__ATOMIC_RELAXED)==1;
}
static uint64_t passes(id<MTLDevice> device) {
    return [[(id<QcomEmptyDiscardDiagnostics>)device qcomEmptyDiscardStatistics][@"passes"] unsignedLongLongValue];
}
static bool plane(id<MTLDevice> device,id<MTLCommandQueue> queue,unsigned width,unsigned height,
    bool store,bool borrowed,unsigned route,uint64_t &checked) {
    const NSUInteger offset=256,pitch=(width*4+255)&~NSUInteger(255),bytes=offset+pitch*height+256;
    auto backing=[device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:width height:height mipmapped:NO];
    td.storageMode=MTLStorageModeShared;td.usage=MTLTextureUsageRenderTarget;
    auto texture=[backing newTextureWithDescriptor:td offset:offset bytesPerRow:pitch];if(!backing.contents || !texture)return false;
    NSArray * __attribute__((objc_precise_lifetime)) live=@[backing,texture];
    memset(backing.contents,0xa5,bytes);auto expected=std::vector<uint8_t>(bytes,0xa5);
    const bool elide=route && !store;
    if(!elide)for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x) {
        const uint8_t color[]={255,0,255,255};memcpy(expected.data()+offset+y*pitch+x*4,color,4);
    }
    auto pass=[MTLRenderPassDescriptor renderPassDescriptor];pass.colorAttachments[0].texture=texture;
    pass.colorAttachments[0].loadAction=MTLLoadActionClear;
    pass.colorAttachments[0].storeAction=store?MTLStoreActionStore:MTLStoreActionDontCare;
    pass.colorAttachments[0].clearColor=MTLClearColorMake(1,0,1,1);
    auto cb=borrowed?[queue commandBufferWithUnretainedReferences]:[queue commandBuffer];
    const auto before=passes(device);const auto begin=CACurrentMediaTime();
    @autoreleasepool {auto encoder=[cb renderCommandEncoderWithDescriptor:pass];if(!encoder)return false;[encoder endEncoding];}
    if(!done(cb) || passes(device)-before!=unsigned(elide) || memcmp(backing.contents,expected.data(),bytes))return false;
    // The original empty-CB native completion marker remains actual GPU work.
    if(cb.GPUStartTime<=0 || cb.GPUEndTime<=cb.GPUStartTime)return false;
    checked+=bytes;
    printf("EMPTY_DISCARD_CASE route=%u size=%ux%u store=%u unretained=%u elided=%u elapsed_ms=%.6f gpu_start=%.9f gpu_end=%.9f checked_bytes=%lu guards=exact scheduled=1 completed=1\n",
        route,width,height,store,borrowed,elide,(CACurrentMediaTime()-begin)*1000,cb.GPUStartTime,cb.GPUEndTime,(unsigned long)bytes);
    return true;
}
static bool visibility(id<MTLDevice> device,id<MTLCommandQueue> queue) {
    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:128 height:64 mipmapped:NO];
    td.storageMode=MTLStorageModePrivate;td.usage=MTLTextureUsageRenderTarget;auto texture=[device newTextureWithDescriptor:td];
    auto query=[device newBufferWithLength:8 options:MTLResourceStorageModeShared];if(!texture || !query.contents)return false;
    memset(query.contents,0xa5,8);auto pass=[MTLRenderPassDescriptor renderPassDescriptor];pass.visibilityResultBuffer=query;
    pass.colorAttachments[0].texture=texture;pass.colorAttachments[0].loadAction=MTLLoadActionClear;
    pass.colorAttachments[0].storeAction=MTLStoreActionDontCare;
    auto cb=[queue commandBuffer];const auto before=passes(device);
    auto encoder=[cb renderCommandEncoderWithDescriptor:pass];if(!encoder)return false;
    [encoder setVisibilityResultMode:MTLVisibilityResultModeBoolean offset:0];[encoder endEncoding];
    if(!done(cb) || passes(device)!=before || *static_cast<const uint64_t *>(query.contents)!=0)return false;
    puts("EMPTY_DISCARD_VISIBILITY zero=exact clear_retained=1");return true;
}
static bool mrt(id<MTLDevice> device,id<MTLCommandQueue> queue,unsigned route,bool store) {
    id<MTLBuffer> backing[2];id<MTLTexture> textures[2];
    constexpr unsigned offset=256,pitch=512,height=64,bytes=offset+pitch*height+256;
    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:128 height:height mipmapped:NO];
    td.storageMode=MTLStorageModeShared;td.usage=MTLTextureUsageRenderTarget;
    for(unsigned i=0;i<2;++i) {
        backing[i]=[device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
        textures[i]=[backing[i] newTextureWithDescriptor:td offset:offset bytesPerRow:pitch];
        if(!backing[i].contents || !textures[i])return false;memset(backing[i].contents,0xa5+i,bytes);
    }
    NSArray * __attribute__((objc_precise_lifetime)) live=@[backing[0],backing[1],textures[0],textures[1]];
    auto pass=[MTLRenderPassDescriptor renderPassDescriptor];
    for(unsigned i=0;i<2;++i) {
        auto a=pass.colorAttachments[i?3:0];a.texture=textures[i];a.loadAction=MTLLoadActionClear;
        a.storeAction=i && store?MTLStoreActionStore:MTLStoreActionDontCare;
        a.clearColor=i?MTLClearColorMake(0,1,1,1):MTLClearColorMake(1,0,0,1);
    }
    const bool elide=route && !store;const auto before=passes(device);auto cb=[queue commandBufferWithUnretainedReferences];
    auto encoder=[cb renderCommandEncoderWithDescriptor:pass];if(!encoder)return false;[encoder endEncoding];
    if(!done(cb) || passes(device)-before!=unsigned(elide))return false;
    const uint8_t colors[2][4]={{0,0,255,255},{255,255,0,255}};
    for(unsigned n=0;n<2;++n) {
        auto expected=std::vector<uint8_t>(bytes,uint8_t(0xa5+n));
        if(!elide)for(unsigned i=0;i<pitch*height;++i)expected[offset+i]=colors[n][i%4];
        if(memcmp(backing[n].contents,expected.data(),bytes))return false;
    }
    printf("EMPTY_DISCARD_MRT route=%u slots=0,3 one_store=%u elided=%u planes_and_guards=exact\n",route,store,elide);return true;
}
static bool fence(id<MTLDevice> device,unsigned route) {
    auto producer=[device newCommandQueue],consumer=[device newCommandQueue];auto dependency=[device newFence];
    auto source=[device newBufferWithLength:8192 options:MTLResourceStorageModeShared];
    auto target=[device newBufferWithLength:8192 options:MTLResourceStorageModeShared];
    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:128 height:64 mipmapped:NO];
    td.storageMode=MTLStorageModePrivate;td.usage=MTLTextureUsageRenderTarget;auto texture=[device newTextureWithDescriptor:td];
    if(!producer || !consumer || !dependency || !source.contents || !target.contents || !texture)return false;
    memset(source.contents,0xa5,8192);memset(target.contents,0xcc,8192);
    auto first=[producer commandBuffer];auto blit=[first blitCommandEncoder];
    [blit fillBuffer:source range:NSMakeRange(2048,4096) value:0x5a];[blit endEncoding];
    auto pass=[MTLRenderPassDescriptor renderPassDescriptor];pass.colorAttachments[0].texture=texture;
    pass.colorAttachments[0].loadAction=MTLLoadActionClear;pass.colorAttachments[0].storeAction=MTLStoreActionDontCare;
    const auto before=passes(device);auto render=[first renderCommandEncoderWithDescriptor:pass];if(!render)return false;
    [render updateFence:dependency afterStages:MTLRenderStageFragment];[render endEncoding];
    auto second=[consumer commandBuffer];blit=[second blitCommandEncoder];[blit waitForFence:dependency];
    [blit copyFromBuffer:source sourceOffset:2048 toBuffer:target destinationOffset:2048 size:4096];[blit endEncoding];
    [first commit];if(!done(second))return false;
    if(!waitForStatus(first,MTLCommandBufferStatusCompleted) || first.status!=MTLCommandBufferStatusCompleted || passes(device)-before!=route)return false;
    const auto *a=static_cast<const uint8_t *>(source.contents),*b=static_cast<const uint8_t *>(target.contents);
    for(unsigned i=0;i<8192;++i)if(a[i]!=(i>=2048 && i<6144?0x5a:0xa5) || b[i]!=(i>=2048 && i<6144?0x5a:0xcc))return false;
    printf("EMPTY_DISCARD_FENCE route=%u cross_queue=1 payload=exact source_guards=exact destination_guards=exact\n",route);return true;
}
static bool ownership(id<MTLDevice> device,id<MTLCommandQueue> queue,unsigned route) {
    __weak id<MTLTexture> retained=nil,expired=nil;
    auto first=[queue commandBuffer];auto second=[queue commandBufferWithUnretainedReferences];
    for(unsigned borrowed=0;borrowed<2;++borrowed) @autoreleasepool {
        auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:128 height:64 mipmapped:NO];
        td.storageMode=MTLStorageModePrivate;td.usage=MTLTextureUsageRenderTarget;
        auto texture=[device newTextureWithDescriptor:td];if(!texture)return false;
        if(borrowed)expired=texture;else retained=texture;
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];pass.colorAttachments[0].texture=texture;
        pass.colorAttachments[0].loadAction=MTLLoadActionClear;pass.colorAttachments[0].storeAction=MTLStoreActionDontCare;
        auto encoder=[(borrowed?second:first) renderCommandEncoderWithDescriptor:pass];if(!encoder)return false;[encoder endEncoding];
    }
    // Eliding dead pixels must not elide Metal reference ownership or weaken
    // commit-time validation of a vanished borrowed texture view.
    if(!retained || expired || !done(first))return false;
    [second commit];[second waitUntilCompleted];
    if(second.status!=MTLCommandBufferStatusError || second.error.code!=MTLCommandBufferErrorInvalidResource)return false;
    printf("EMPTY_DISCARD_OWNERSHIP route=%u retained_through_commit=1 expired_borrowed_view_rejected=1\n",route);return true;
}
}
static int emptyDiscardTest(id<MTLDevice> device) {
    if(![device respondsToSelector:@selector(qcomSetEmptyDiscardElisionEnabled:)] ||
        ![device respondsToSelector:@selector(qcomEmptyDiscardStatistics)] ||
        ![(id<QcomEmptyDiscardDiagnostics>)device qcomSetGMEMEnabled:NO])return 1;
    struct Restore {id<MTLDevice> device;~Restore(){[(id<QcomEmptyDiscardDiagnostics>)device qcomSetEmptyDiscardElisionEnabled:YES];[(id<QcomEmptyDiscardDiagnostics>)device qcomSetGMEMAutomatic];}} restore{device};
    auto queue=[device newCommandQueue];if(!queue)return 1;uint64_t checked=0;unsigned cases=0;
    for(unsigned route=0;route<2;++route) {
        if(![(id<QcomEmptyDiscardDiagnostics>)device qcomSetEmptyDiscardElisionEnabled:route])return 1;
        for(unsigned large=0;large<2;++large)for(unsigned borrowed=0;borrowed<2;++borrowed)for(unsigned store=0;store<2;++store)
            @autoreleasepool {if(!EmptyDiscardDiagnostic::plane(device,queue,large?1080:128,large?1920:64,store,borrowed,route,checked))return 1;++cases;}
        if(!EmptyDiscardDiagnostic::fence(device,route))return 1;
        for(unsigned store=0;store<2;++store)if(!EmptyDiscardDiagnostic::mrt(device,queue,route,store))return 1;
        if(!EmptyDiscardDiagnostic::ownership(device,queue,route))return 1;
    }
    if(!EmptyDiscardDiagnostic::visibility(device,queue))return 1;
    printf("EMPTY_DISCARD_PASS cases=%u checked_bytes=%llu clear_discard_contents=implementation_probe_not_public_contract stores_and_guards=exact cross_queue_fences=exact successful_callbacks=once expired_borrowed_refusals=2 native_empty_marker=preserved display_measured=0\n",cases,(unsigned long long)checked);return 0;
}
