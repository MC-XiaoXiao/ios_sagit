// SPDX-License-Identifier: BSD-2-Clause
#pragma once
@protocol QcomMemoryPressureDiagnostics
- (BOOL)qcomSetMemoryPressure:(NSUInteger)level;
- (NSDictionary *)qcomMemoryPressureStatistics;
@end
static int memoryPressure(id<MTLDevice> device) {
    if(![device respondsToSelector:@selector(qcomSetMemoryPressure:)] ||
        ![device respondsToSelector:@selector(qcomMemoryPressureStatistics)])return 1;
    auto control=(id<QcomMemoryPressureDiagnostics>)device;
    auto initial=[control qcomMemoryPressureStatistics];
    if(![initial[@"source_active"] boolValue])return 1;
    // Restore this connection's lease even if a guard or transport check fails.
    struct Restore {id<QcomMemoryPressureDiagnostics> device;~Restore(){[device qcomSetMemoryPressure:0];}} restore{control};
    auto waitLevel=[&](unsigned level,bool drained)->NSDictionary * {
        for(unsigned attempt=0;attempt<200;++attempt) {
            auto value=[control qcomMemoryPressureStatistics];
            if(value && [value[@"level"] unsignedIntValue]==level && [value[@"local_level"] unsignedIntValue]==level &&
                (!drained || ![value[@"cached_buffers"] unsignedLongLongValue]))return value;
            usleep(10000);
        }
        return nil;
    };
    if(![control qcomSetMemoryPressure:0] || !waitLevel(0,false))return 1;
    NSError *error=nil;
    NSString *source=@R"MSL(
kernel void pressure_live(device uint *o [[buffer(0)]],constant uint &seed [[buffer(1)]],uint i [[thread_position_in_grid]]) {
    uint v=i^seed;
    for(uint n=0;n<256u;++n)v=(v*1664525u+1013904223u)^(v>>13);
    o[i]=v;
}
)MSL";
    auto library=[device newLibraryWithSource:source options:nil error:&error];
    auto pipeline=library?[device newComputePipelineStateWithFunction:[library newFunctionWithName:@"pressure_live"] error:&error]:nil;
    auto queue=[device newCommandQueue];
    constexpr unsigned words=4096;
    const unsigned guard=getpagesize(),bytes=guard*2+words*4;
    auto output=[device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    if(!pipeline || !queue || !output.contents){fprintf(stderr,"Pressure setup: %s\n",error.localizedDescription.UTF8String);return 1;}
    auto encode=[&](uint32_t seed)->id<MTLCommandBuffer> {
        memset(output.contents,0xa5,bytes);
        auto commands=[queue commandBuffer];auto encoder=[commands computeCommandEncoder];
        [encoder setComputePipelineState:pipeline];[encoder setBuffer:output offset:guard atIndex:0];
        [encoder setBytes:&seed length:sizeof(seed) atIndex:1];
        [encoder dispatchThreads:MTLSizeMake(words,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
        [encoder endEncoding];return commands;
    };
    auto check=[&](uint32_t seed) {
        const auto *data=static_cast<const uint8_t *>(output.contents);
        for(unsigned i=0;i<guard;++i)if(data[i]!=0xa5 || data[guard+words*4+i]!=0xa5)return false;
        const auto *result=reinterpret_cast<const uint32_t *>(data+guard);
        for(unsigned i=0;i<words;++i) {
            uint32_t v=i^seed;for(unsigned n=0;n<256;++n)v=(v*1664525u+1013904223u)^(v>>13);
            if(result[i]!=v)return false;
        }
        return true;
    };
    auto warm=[&]() {for(unsigned round=0;round<4;++round) {@autoreleasepool {
        auto commands=encode(0x59a70000u+round);if(!completed(commands) || !check(0x59a70000u+round))return false;
    }}return true;};
    if(!warm())return 1;
    auto before=[control qcomMemoryPressureStatistics];
    if(![before[@"cached_buffers"] unsignedLongLongValue])return 1;
    // First prove the idle drain actually entered; an overlapping job can
    // legitimately consume every pooled object before CRITICAL arrives.
    if(![control qcomSetMemoryPressure:2])return 1;
    auto idle=waitLevel(2,true);if(!idle)return 1;
    const uint64_t idleDropped=[idle[@"dropped_buffers"] unsignedLongLongValue]-[before[@"dropped_buffers"] unsignedLongLongValue];
    if(!idleDropped || [idle[@"dropped_cache_reference_bytes"] unsignedLongLongValue]<=
        [before[@"dropped_cache_reference_bytes"] unsignedLongLongValue])return 1;
    if(![control qcomSetMemoryPressure:0] || !waitLevel(0,false) || !warm())return 1;
    before=[control qcomMemoryPressureStatistics];
    if(![control qcomSetMemoryPressure:1] || !waitLevel(1,false) || !warm())return 1;
    auto warning=[control qcomMemoryPressureStatistics];
    if([warning[@"cached_buffers"] unsignedLongLongValue]>[before[@"cached_buffers"] unsignedLongLongValue])return 1;
    if(![control qcomSetMemoryPressure:0] || !waitLevel(0,false) || !warm())return 1;
    before=[control qcomMemoryPressureStatistics];
    auto live=encode(0x8998a540u);[live commit];[live waitUntilScheduled];
    const bool observedActive=live.status<MTLCommandBufferStatusCompleted;
    if(![control qcomSetMemoryPressure:2])return 1;
    [live waitUntilCompleted];
    if(live.status!=MTLCommandBufferStatusCompleted || !check(0x8998a540u))return 1;
    auto critical=waitLevel(2,true);if(!critical)return 1;
    // An additional physically retired job must not refill the pools.
    if(!warm() || !waitLevel(2,true))return 1;
    if(![control qcomSetMemoryPressure:0] || !waitLevel(0,false) || !warm())return 1;
    auto after=[control qcomMemoryPressureStatistics];
    if(![after[@"cached_buffers"] unsignedLongLongValue])return 1;
    printf("METAL_MEMORY_PRESSURE cached_before=%llu dropped_buffers=%llu dropped_cache_reference_bytes=%llu cached_after=%llu idle_dropped=%llu live_observed=%u words=%u guard_bytes=%u\n",
        [before[@"cached_buffers"] unsignedLongLongValue],
        [critical[@"dropped_buffers"] unsignedLongLongValue]-[before[@"dropped_buffers"] unsignedLongLongValue],
        [critical[@"dropped_cache_reference_bytes"] unsignedLongLongValue]-[before[@"dropped_cache_reference_bytes"] unsignedLongLongValue],
        [after[@"cached_buffers"] unsignedLongLongValue],(unsigned long long)idleDropped,unsigned(observedActive),words,guard*2);
    if(!observedActive){fprintf(stderr,"Pressure overlap was not observed; active-job coverage remains unverified\n");return 1;}
    return 0;
}
