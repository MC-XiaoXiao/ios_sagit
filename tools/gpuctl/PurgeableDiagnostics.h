// SPDX-License-Identifier: BSD-2-Clause
#pragma once
@protocol QcomPurgeableDeviceDiagnostics
- (BOOL)qcomEnablePurgeableStorage;
@end
@protocol QcomPurgeableDiagnostics
- (NSDictionary *)qcomPurgeableStorageSnapshot;
@end
static int purgeableStorage(id<MTLDevice> device) {
    id<MTLBuffer> root=nil;
    auto failed=[&](unsigned line) {
        NSDictionary *value=[root respondsToSelector:@selector(qcomPurgeableStorageSnapshot)]?
            [(id<QcomPurgeableDiagnostics>)root qcomPurgeableStorageSnapshot]:nil;
        fprintf(stderr,"METAL_PURGEABLE_FAILURE line=%u snapshot=%s\n",line,value.description.UTF8String?:"unavailable");
        return 1;
    };
    if(![device respondsToSelector:@selector(qcomEnablePurgeableStorage)] ||
        ![(id<QcomPurgeableDeviceDiagnostics>)device qcomEnablePurgeableStorage])return failed(__LINE__);
    constexpr unsigned bytes=4*1024*1024,words=65536;
    root=[device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    if(!root.contents || ![root respondsToSelector:@selector(qcomPurgeableStorageSnapshot)])return failed(__LINE__);
    auto snapshot=[](id<MTLBuffer> buffer)->NSDictionary * {
        return [(id<QcomPurgeableDiagnostics>)buffer qcomPurgeableStorageSnapshot];
    };
    auto before=snapshot(root);
    if(!before || ![before[@"eligible"] boolValue] || ![before[@"counts_valid"] boolValue] ||
        ![before[@"resident_pages"] unsignedLongLongValue])return failed(__LINE__);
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
    if(!pipeline || !queue || !output.contents){fprintf(stderr,"Purgeable setup: %s\n",error.localizedDescription.UTF8String);return failed(__LINE__);}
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
    if(!readRoot(0x6d6d6d6du))return failed(__LINE__);
    if([root setPurgeableState:MTLPurgeableStateEmpty]!=MTLPurgeableStateNonVolatile)return failed(__LINE__);
    auto empty=suspended(root);
    if(!empty)return failed(__LINE__);
    if(!identity(root,empty) || ![empty[@"counts_valid"] boolValue] || [empty[@"resident_pages"] unsignedLongLongValue] ||
        [empty[@"resident_dma"] boolValue] || [root setPurgeableState:MTLPurgeableStateKeepCurrent]!=MTLPurgeableStateEmpty)return failed(__LINE__);
    if([root setPurgeableState:MTLPurgeableStateNonVolatile]!=MTLPurgeableStateEmpty)return failed(__LINE__);
    auto restored=snapshot(root);
    if(!identity(root,restored) || ![restored[@"resident_dma"] boolValue])return failed(__LINE__);
    for(unsigned i=0;i<bytes;++i)if(static_cast<const uint8_t *>(root.contents)[i])return failed(__LINE__);
    if(!readRoot(0))return failed(__LINE__);
    memset(root.contents,0x3b,bytes);
    if([root setPurgeableState:MTLPurgeableStateVolatile]!=MTLPurgeableStateNonVolatile)return failed(__LINE__);
    auto volatileState=suspended(root);if(!volatileState || !identity(root,volatileState) || [volatileState[@"resident_dma"] boolValue])return failed(__LINE__);
    auto previous=[root setPurgeableState:MTLPurgeableStateNonVolatile];
    if(previous!=MTLPurgeableStateVolatile && previous!=MTLPurgeableStateEmpty)return failed(__LINE__);
    for(unsigned i=0;i<bytes;++i)if(static_cast<const uint8_t *>(root.contents)[i]!=(previous==MTLPurgeableStateEmpty?0:0x3b))return failed(__LINE__);
    if(!readRoot(previous==MTLPurgeableStateEmpty?0:0x3b3b3b3bu))return failed(__LINE__);
    auto heapDescriptor=[MTLHeapDescriptor new];heapDescriptor.size=256*1024;heapDescriptor.storageMode=MTLStorageModeShared;
    auto heap=[device newHeapWithDescriptor:heapDescriptor];auto view=[heap newBufferWithLength:65536 options:MTLResourceStorageModeShared];
    if(!heap || !view.contents)return failed(__LINE__);
    const auto viewAddress=view.gpuAddress;void *viewCPU=view.contents;memset(view.contents,0xa7,view.length);
    if([heap setPurgeableState:MTLPurgeableStateEmpty]!=MTLPurgeableStateNonVolatile || !suspended(view) ||
        [view setPurgeableState:MTLPurgeableStateKeepCurrent]!=MTLPurgeableStateEmpty ||
        [heap setPurgeableState:MTLPurgeableStateNonVolatile]!=MTLPurgeableStateEmpty ||
        view.gpuAddress!=viewAddress || view.contents!=viewCPU)return failed(__LINE__);
    for(NSUInteger i=0;i<view.length;++i)if(static_cast<const uint8_t *>(view.contents)[i])return failed(__LINE__);
    NSDictionary *aliased;
    @autoreleasepool {
        auto alias=[device newBufferWithBytesNoCopy:root.contents length:root.length options:MTLResourceStorageModeShared deallocator:nil];
        if(!alias || [alias setPurgeableState:MTLPurgeableStateEmpty]!=MTLPurgeableStateNonVolatile)return failed(__LINE__);
        memset(root.contents,0x93,bytes);memset(output.contents,0xa5,output.length);
        auto prior=snapshot(root);
        // Keep several real alias reads queued. One short dispatch can retire
        // before waitUntilScheduled wakes the CPU, leaving no live-use case.
        constexpr unsigned aliasJobs=8;id<MTLCommandBuffer> commands[aliasJobs];
        for(auto &command:commands) {
            command=[queue commandBuffer];auto encode=[command computeCommandEncoder];
            [encode setComputePipelineState:pipeline];[encode setBuffer:output offset:guard atIndex:0];[encode setBuffer:alias offset:0 atIndex:1];
            [encode dispatchThreads:MTLSizeMake(words,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];[encode endEncoding];
        }
        for(auto command:commands)[command commit];
        [commands[0] waitUntilScheduled];const bool active=commands[aliasJobs-1].status<MTLCommandBufferStatusCompleted;
        [root setPurgeableState:MTLPurgeableStateEmpty];
        for(auto command:commands)[command waitUntilCompleted];
        bool completedAll=true;for(auto command:commands)if(command.status!=MTLCommandBufferStatusCompleted)completedAll=false;
        printf("METAL_PURGEABLE_INFLIGHT jobs=%u words=%u active=%u completed_all=%u\n",aliasJobs,words,active,completedAll);
        if(!completedAll || !active)return failed(__LINE__);
        if(!checkOutput(0x93939393u))return failed(__LINE__);
        for(unsigned attempt=0;attempt<300;++attempt) {
            aliased=snapshot(root);if(![aliased[@"pending"] boolValue])break;usleep(10000);
        }
        if(!identity(root,aliased) || [aliased[@"pending"] boolValue] ||
            [aliased[@"deferrals"] unsignedLongLongValue]<=[prior[@"deferrals"] unsignedLongLongValue] ||
            ![aliased[@"resident_pages"] unsignedLongLongValue])return failed(__LINE__);
        // This independent import still pins the original pages. VM Empty
        // must not be mistaken for physical reclamation while it remains live.
    }
    [root setPurgeableState:MTLPurgeableStateEmpty];auto finalEmpty=suspended(root);
    if(!finalEmpty)return failed(__LINE__);
    if(!identity(root,finalEmpty) || [finalEmpty[@"resident_pages"] unsignedLongLongValue] ||
        [root setPurgeableState:MTLPurgeableStateNonVolatile]!=MTLPurgeableStateEmpty)return failed(__LINE__);
    for(unsigned i=0;i<bytes;++i)if(static_cast<const uint8_t *>(root.contents)[i])return failed(__LINE__);
    if(!readRoot(0))return failed(__LINE__);
    printf("METAL_PURGEABLE bytes=%u resident_before=%llu resident_empty=%llu pinned_alias_pages=%llu suspends=%llu restores=%llu stable_address=%016llx stable_id=%llu words=%u\n",
        bytes,[before[@"resident_pages"] unsignedLongLongValue],[empty[@"resident_pages"] unsignedLongLongValue],
        [aliased[@"resident_pages"] unsignedLongLongValue],[finalEmpty[@"suspends"] unsignedLongLongValue],
        [snapshot(root)[@"restores"] unsignedLongLongValue],(unsigned long long)address,(unsigned long long)identifier,words);
    return 0;
}
