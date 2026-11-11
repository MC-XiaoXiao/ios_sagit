// SPDX-License-Identifier: BSD-2-Clause
#pragma once
@protocol QcomPurgeableDeviceDiagnostics
- (BOOL)qcomEnablePurgeableStorage;
@end
@protocol QcomPurgeableDiagnostics
- (NSDictionary *)qcomPurgeableStorageSnapshot;
@end
static int purgeableStorage(id<MTLDevice> device) {
    if(![device respondsToSelector:@selector(qcomEnablePurgeableStorage)] ||
        ![(id<QcomPurgeableDeviceDiagnostics>)device qcomEnablePurgeableStorage])return 1;
    constexpr unsigned bytes=4*1024*1024,words=4096;
    auto root=[device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    if(!root.contents || ![root respondsToSelector:@selector(qcomPurgeableStorageSnapshot)])return 1;
    auto snapshot=[](id<MTLBuffer> buffer)->NSDictionary * {
        return [(id<QcomPurgeableDiagnostics>)buffer qcomPurgeableStorageSnapshot];
    };
    auto before=snapshot(root);
    if(!before || ![before[@"eligible"] boolValue] || ![before[@"counts_valid"] boolValue] ||
        ![before[@"resident_pages"] unsignedLongLongValue])return 1;
    const uint64_t address=root.gpuAddress,identifier=[before[@"native_id"] unsignedLongLongValue];void *cpu=root.contents;
    auto identity=[&](id<MTLBuffer> buffer,NSDictionary *value) {
        return buffer.gpuAddress==address && buffer.contents==cpu &&
            [value[@"native_id"] unsignedLongLongValue]==identifier && [value[@"address"] unsignedLongLongValue]==address;
    };
    auto suspended=[&](id<MTLBuffer> buffer)->NSDictionary * {
        NSDictionary *value=nil;
        for(unsigned attempt=0;attempt<300;++attempt) {
            value=snapshot(buffer);
            if(value && ![value[@"pending"] boolValue] && ![value[@"resident_dma"] boolValue])return value;
            if(!value || [value[@"faulted"] boolValue])break;
            usleep(10000);
        }
        return nil;
    };
    NSError *error=nil;
    NSString *source=@R"MSL(
kernel void purgeable_alias_read(device uint *o [[buffer(0)]],device uint *s [[buffer(1)]],uint i [[thread_position_in_grid]]) {
    uint v=s[i];for(uint n=0;n<256u;++n)v=(v*1664525u+1013904223u)^(v>>13);o[i]=v;
}
)MSL";
    auto library=[device newLibraryWithSource:source options:nil error:&error];
    auto pipeline=library?[device newComputePipelineStateWithFunction:[library newFunctionWithName:@"purgeable_alias_read"] error:&error]:nil;
    auto queue=[device newCommandQueue];const unsigned guard=getpagesize();
    auto output=[device newBufferWithLength:guard*2+words*4 options:MTLResourceStorageModeShared];
    if(!pipeline || !queue || !output.contents){fprintf(stderr,"Purgeable setup: %s\n",error.localizedDescription.UTF8String);return 1;}
    auto checkOutput=[&](uint32_t word) {
        const auto *data=static_cast<const uint8_t *>(output.contents);
        for(unsigned i=0;i<guard;++i)if(data[i]!=0xa5 || data[guard+words*4+i]!=0xa5)return false;
        for(unsigned n=0;n<256;++n)word=(word*1664525u+1013904223u)^(word>>13);
        for(unsigned i=0;i<words;++i)if(reinterpret_cast<const uint32_t *>(data+guard)[i]!=word)return false;
        return true;
    };
    auto readRoot=[&](uint32_t word) {
        memset(output.contents,0xa5,output.length);
        auto commands=[queue commandBuffer];auto encode=[commands computeCommandEncoder];
        [encode setComputePipelineState:pipeline];[encode setBuffer:output offset:guard atIndex:0];[encode setBuffer:root offset:0 atIndex:1];
        [encode dispatchThreads:MTLSizeMake(words,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];[encode endEncoding];
        [commands commit];[commands waitUntilCompleted];
        return commands.status==MTLCommandBufferStatusCompleted && checkOutput(word);
    };
    memset(root.contents,0x6d,bytes);
    if(!readRoot(0x6d6d6d6du))return 1;
    if([root setPurgeableState:MTLPurgeableStateEmpty]!=MTLPurgeableStateNonVolatile)return 1;
    auto empty=suspended(root);
    if(!empty)return 1;
    if(!identity(root,empty) || ![empty[@"counts_valid"] boolValue] || [empty[@"resident_pages"] unsignedLongLongValue] ||
        [empty[@"resident_dma"] boolValue] || [root setPurgeableState:MTLPurgeableStateKeepCurrent]!=MTLPurgeableStateEmpty)return 1;
    if([root setPurgeableState:MTLPurgeableStateNonVolatile]!=MTLPurgeableStateEmpty)return 1;
    auto restored=snapshot(root);
    if(!identity(root,restored) || ![restored[@"resident_dma"] boolValue])return 1;
    for(unsigned i=0;i<bytes;++i)if(static_cast<const uint8_t *>(root.contents)[i])return 1;
    if(!readRoot(0))return 1;
    memset(root.contents,0x3b,bytes);
    if([root setPurgeableState:MTLPurgeableStateVolatile]!=MTLPurgeableStateNonVolatile)return 1;
    auto volatileState=suspended(root);if(!volatileState || !identity(root,volatileState) || [volatileState[@"resident_dma"] boolValue])return 1;
    auto previous=[root setPurgeableState:MTLPurgeableStateNonVolatile];
    if(previous!=MTLPurgeableStateVolatile && previous!=MTLPurgeableStateEmpty)return 1;
    for(unsigned i=0;i<bytes;++i)if(static_cast<const uint8_t *>(root.contents)[i]!=(previous==MTLPurgeableStateEmpty?0:0x3b))return 1;
    if(!readRoot(previous==MTLPurgeableStateEmpty?0:0x3b3b3b3bu))return 1;
    auto heapDescriptor=[MTLHeapDescriptor new];heapDescriptor.size=256*1024;heapDescriptor.storageMode=MTLStorageModeShared;
    auto heap=[device newHeapWithDescriptor:heapDescriptor];auto view=[heap newBufferWithLength:65536 options:MTLResourceStorageModeShared];
    if(!heap || !view.contents)return 1;
    const auto viewAddress=view.gpuAddress;void *viewCPU=view.contents;memset(view.contents,0xa7,view.length);
    if([heap setPurgeableState:MTLPurgeableStateEmpty]!=MTLPurgeableStateNonVolatile || !suspended(view) ||
        [view setPurgeableState:MTLPurgeableStateKeepCurrent]!=MTLPurgeableStateEmpty ||
        [heap setPurgeableState:MTLPurgeableStateNonVolatile]!=MTLPurgeableStateEmpty ||
        view.gpuAddress!=viewAddress || view.contents!=viewCPU)return 1;
    for(NSUInteger i=0;i<view.length;++i)if(static_cast<const uint8_t *>(view.contents)[i])return 1;
    NSDictionary *aliased;
    @autoreleasepool {
        auto alias=[device newBufferWithBytesNoCopy:root.contents length:root.length options:MTLResourceStorageModeShared deallocator:nil];
        if(!alias || [alias setPurgeableState:MTLPurgeableStateEmpty]!=MTLPurgeableStateNonVolatile)return 1;
        memset(root.contents,0x93,bytes);memset(output.contents,0xa5,output.length);
        auto prior=snapshot(root);
        auto commands=[queue commandBuffer];auto encode=[commands computeCommandEncoder];
        [encode setComputePipelineState:pipeline];[encode setBuffer:output offset:guard atIndex:0];[encode setBuffer:alias offset:0 atIndex:1];
        [encode dispatchThreads:MTLSizeMake(words,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];[encode endEncoding];
        [commands commit];[commands waitUntilScheduled];const bool active=commands.status<MTLCommandBufferStatusCompleted;
        [root setPurgeableState:MTLPurgeableStateEmpty];
        [commands waitUntilCompleted];if(commands.status!=MTLCommandBufferStatusCompleted || !active)return 1;
        if(!checkOutput(0x93939393u))return 1;
        for(unsigned attempt=0;attempt<300;++attempt) {
            aliased=snapshot(root);if(![aliased[@"pending"] boolValue])break;usleep(10000);
        }
        if(!identity(root,aliased) || [aliased[@"pending"] boolValue] ||
            [aliased[@"deferrals"] unsignedLongLongValue]<=[prior[@"deferrals"] unsignedLongLongValue] ||
            ![aliased[@"resident_pages"] unsignedLongLongValue])return 1;
        // This independent import still pins the original pages. VM Empty
        // must not be mistaken for physical reclamation while it remains live.
    }
    [root setPurgeableState:MTLPurgeableStateEmpty];auto finalEmpty=suspended(root);
    if(!finalEmpty)return 1;
    if(!identity(root,finalEmpty) || [finalEmpty[@"resident_pages"] unsignedLongLongValue] ||
        [root setPurgeableState:MTLPurgeableStateNonVolatile]!=MTLPurgeableStateEmpty)return 1;
    for(unsigned i=0;i<bytes;++i)if(static_cast<const uint8_t *>(root.contents)[i])return 1;
    if(!readRoot(0))return 1;
    printf("METAL_PURGEABLE bytes=%u resident_before=%llu resident_empty=%llu pinned_alias_pages=%llu suspends=%llu restores=%llu stable_address=%016llx stable_id=%llu words=%u\n",
        bytes,[before[@"resident_pages"] unsignedLongLongValue],[empty[@"resident_pages"] unsignedLongLongValue],
        [aliased[@"resident_pages"] unsignedLongLongValue],[finalEmpty[@"suspends"] unsignedLongLongValue],
        [snapshot(root)[@"restores"] unsignedLongLongValue],(unsigned long long)address,(unsigned long long)identifier,words);
    return 0;
}
