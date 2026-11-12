// SPDX-License-Identifier: MIT
// Included by metalctl after the common completion and device helpers.
#include <algorithm>
#include <vector>

@protocol QcomUniformDiagnostics
- (BOOL)qcomSetUniformBuffersEnabled:(BOOL)enabled;
- (NSDictionary *)qcomUniformBufferStatistics;
- (NSDictionary *)qcomUniformBufferLayout;
@end

static void uniformFailure(unsigned line) {fprintf(stderr,"METAL_UNIFORM_FAILURE source_line=%u\n",line);}

static bool uniformGraphics(id<MTLDevice>,id<MTLLibrary>,id<MTLComputePipelineState>);

static int uniformBuffers(id<MTLDevice> device) {
    if(![device respondsToSelector:@selector(qcomSetUniformBuffersEnabled:)] ||
        ![device respondsToSelector:@selector(qcomUniformBufferStatistics)]){uniformFailure(__LINE__);return 1;}
    id<QcomUniformDiagnostics> control=(id)device;
    struct Restore {id<QcomUniformDiagnostics> value;~Restore(){[value qcomSetUniformBuffersEnabled:YES];}} restore{control};
    NSError *error=nil;
    NSString *source=@R"MSL(
#include <metal_stdlib>
using namespace metal;
kernel void uniform_produce(device uint *o [[buffer(0)]],constant uint &seed [[buffer(1)]],uint i [[thread_position_in_grid]]) {
    o[i]=(i*1664525u)^seed;
}
kernel void uniform_consume(device uint *o [[buffer(0)]],constant uint *t [[buffer(3)]],uint i [[thread_position_in_grid]]) {
    uint v=t[0]+t[1]+t[2];o[i]=v^t[(i*17u)&31u]^(i*747796405u);
}
kernel void uniform_alias(device uint *o [[buffer(0)]],constant uint *t [[buffer(3)]]) {
    o[1]=t[0]^0x679a340du;
}
vertex float4 uniform_vertex(uint i [[vertex_id]],constant uint *t [[buffer(3)]]) {
    uint sum=t[0]+t[1]+t[2];uint expected=0x6e73abcdu+(1664525u^0x6e73abcdu)+(3329050u^0x6e73abcdu);
    float x=i==1?3.0:-1.0;float y=i==2?3.0:-1.0;
    if(sum!=expected || t[i]!=((i*1664525u)^0x6e73abcdu)){x=100.0;}
    return float4(x,y,0.0,1.0);
}
fragment float4 uniform_fragment(float4 p [[position]],constant uint *t [[buffer(3)]]) {
    uint x=uint(p.x),y=uint(p.y);uint v=t[(x*17u+y*19u)&31u];
    return float4(float(v&255u)/255.0,float((v>>8)&255u)/255.0,float((v>>16)&255u)/255.0,1.0);
}
)MSL";
    auto library=[device newLibraryWithSource:source options:nil error:&error];
    auto producer=library?[device newComputePipelineStateWithFunction:[library newFunctionWithName:@"uniform_produce"] error:&error]:nil;
    auto consumer=library?[device newComputePipelineStateWithFunction:[library newFunctionWithName:@"uniform_consume"] error:&error]:nil;
    auto alias=library?[device newComputePipelineStateWithFunction:[library newFunctionWithName:@"uniform_alias"] error:&error]:nil;
    if(!producer || !consumer || !alias || ![consumer respondsToSelector:@selector(qcomUniformBufferLayout)]) {
        fprintf(stderr,"Uniform setup: %s\n",error.localizedDescription.UTF8String);{uniformFailure(__LINE__);return 1;}
    }
    auto layout=[(id<QcomUniformDiagnostics>)consumer qcomUniformBufferLayout];
    auto aliasLayout=[(id<QcomUniformDiagnostics>)alias qcomUniformBufferLayout];
    if([layout[@"mask"] unsignedIntValue]!=(1u<<3) || ![layout[@"ranges"] unsignedIntValue] ||
        [aliasLayout[@"mask"] unsignedIntValue]!=(1u<<3)){uniformFailure(__LINE__);return 1;}
    printf("METAL_UNIFORM_LAYOUT mask=%u ranges=%u pointers=%u registers=%u code_words=%u constant_vec4=%u\n",
        [layout[@"mask"] unsignedIntValue],[layout[@"ranges"] unsignedIntValue],[layout[@"pointers"] unsignedIntValue],
        [layout[@"registers"] unsignedIntValue],[layout[@"code_words"] unsignedIntValue],[layout[@"constant_vec4"] unsignedIntValue]);
    constexpr unsigned words=4096,prefix=64;
    const unsigned guard=getpagesize(),outputBytes=guard*2+words*4;
    auto output=[device newBufferWithLength:outputBytes options:MTLResourceStorageModeShared];
    auto queue=[device newCommandQueue];if(!output.contents || !queue){uniformFailure(__LINE__);return 1;}
    std::vector<double> durations[2];uint64_t checked=0,totalSelected=0,totalFallback=0,totalRanges=0,totalStaged=0;
    for(unsigned pair=0;pair<12;++pair)for(unsigned sample=0;sample<2;++sample) {@autoreleasepool {
        const unsigned path=sample^(pair&1u); // Balance first-run/cache order across the two paths.
        const unsigned kind=pair%4,offset=prefix+(kind==1?4:0),bytes=kind<2?128:kind==2?7:4;
        const uint32_t seed=0x59a70000u+pair*0x101u;
        auto input=[device newBufferWithLength:offset+bytes options:MTLResourceStorageModeShared];
        if(!input.contents || ![control qcomSetUniformBuffersEnabled:path!=0]){uniformFailure(__LINE__);return 1;}
        memset(input.contents,0xa5,input.length);memset(output.contents,0xa5,outputBytes);
        auto before=[control qcomUniformBufferStatistics];if(!before){uniformFailure(__LINE__);return 1;}
        auto commands=[queue commandBuffer];auto encode=[commands computeCommandEncoder];if(!encode){uniformFailure(__LINE__);return 1;}
        [encode setComputePipelineState:producer];[encode setBuffer:input offset:offset atIndex:0];
        [encode setBytes:&seed length:4 atIndex:1];
        [encode dispatchThreads:MTLSizeMake(32,1,1) threadsPerThreadgroup:MTLSizeMake(32,1,1)];
        // Source words remain old on the CPU while encoding the consumer.
        [encode memoryBarrierWithScope:MTLBarrierScopeBuffers];
        [encode setComputePipelineState:consumer];[encode setBuffer:output offset:guard atIndex:0];
        [encode setBuffer:nil offset:0 atIndex:1];[encode setBuffer:input offset:offset atIndex:3];
        [encode dispatchThreads:MTLSizeMake(words,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
        [encode endEncoding];if(!completed(commands)){uniformFailure(__LINE__);return 1;}
        auto after=[control qcomUniformBufferStatistics];if(!after){uniformFailure(__LINE__);return 1;}
        uint64_t selected=[after[@"bindings"] unsignedLongLongValue]-[before[@"bindings"] unsignedLongLongValue];
        uint64_t fallback=[after[@"fallbacks"] unsignedLongLongValue]-[before[@"fallbacks"] unsignedLongLongValue];
        uint64_t ranges=[after[@"ranges"] unsignedLongLongValue]-[before[@"ranges"] unsignedLongLongValue];
        uint64_t staged=[after[@"staged_bytes"] unsignedLongLongValue]-[before[@"staged_bytes"] unsignedLongLongValue];
        printf("METAL_UNIFORM_ROUND pair=%u path=%u kind=%u offset=%u bytes=%u selected=%llu fallback=%llu ranges=%llu staged=%llu gpu_start=%.9f gpu_end=%.9f\n",
            pair,path,kind,offset,bytes,(unsigned long long)selected,(unsigned long long)fallback,(unsigned long long)ranges,(unsigned long long)staged,commands.GPUStartTime,commands.GPUEndTime);
        if(path?(!selected || !ranges || ((kind!=0) && !staged)):(selected || !fallback || ranges || staged)){uniformFailure(__LINE__);return 1;}
        auto value=[&](unsigned index){return index<bytes/4?((index*1664525u)^seed):0u;};
        const auto *actual=static_cast<const uint32_t *>(output.contents);
        const uint32_t sum=value(0)+value(1)+value(2);
        for(unsigned i=0;i<outputBytes/4;++i) {
            const bool payload=i>=guard/4 && i<guard/4+words;const unsigned index=i-guard/4;
            const uint32_t expected=payload?sum^value((index*17u)&31u)^(index*747796405u):0xa5a5a5a5u;
            if(actual[i]!=expected){fprintf(stderr,"Uniform mismatch pair=%u path=%u word=%u got=%x expected=%x\n",pair,path,i,actual[i],expected);{uniformFailure(__LINE__);return 1;}}
        }
        const auto *inputBytes=static_cast<const uint8_t *>(input.contents);
        for(unsigned i=0;i<offset;++i)if(inputBytes[i]!=0xa5){uniformFailure(__LINE__);return 1;}
        for(unsigned i=0;i<bytes/4;++i)if(static_cast<const uint32_t *>(input.contents)[offset/4+i]!=value(i)){uniformFailure(__LINE__);return 1;}
        for(unsigned i=offset+(bytes&~3u);i<input.length;++i)if(inputBytes[i]!=0xa5){uniformFailure(__LINE__);return 1;}
        const double duration=commands.GPUEndTime-commands.GPUStartTime;
        if(!(duration>0) || !std::isfinite(duration)){uniformFailure(__LINE__);return 1;}
        durations[path].push_back(duration*1000000.0);checked+=words;
        totalSelected+=selected;totalFallback+=fallback;totalRanges+=ranges;totalStaged+=staged;
    }}
    // A uint binding shorter than one declared stride is invalid in both
    // native variants. Verify rejection before admission, untouched storage,
    // and unavailable GPU timing, without changing the driver's bound checks.
    for(unsigned path=0;path<2;++path) {@autoreleasepool {
        auto tiny=[device newBufferWithLength:prefix+2 options:MTLResourceStorageModeShared];
        if(!tiny.contents || ![control qcomSetUniformBuffersEnabled:path!=0]){uniformFailure(__LINE__);return 1;}
        memset(tiny.contents,0xa5,tiny.length);memset(output.contents,0xa5,outputBytes);
        auto before=[control qcomUniformBufferStatistics];auto invalid=[queue commandBuffer];auto encode=[invalid computeCommandEncoder];
        if(!before || !encode){uniformFailure(__LINE__);return 1;}
        [encode setComputePipelineState:consumer];[encode setBuffer:output offset:guard atIndex:0];
        [encode setBuffer:tiny offset:prefix atIndex:3];
        [encode dispatchThreads:MTLSizeMake(words,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];[encode endEncoding];
        [invalid commit];[invalid waitUntilCompleted];
        auto after=[control qcomUniformBufferStatistics];
        if(invalid.status!=MTLCommandBufferStatusError || invalid.error.code!=MTLCommandBufferErrorInvalidResource ||
            invalid.GPUStartTime || invalid.GPUEndTime || !after){uniformFailure(__LINE__);return 1;}
        for(NSString *key in @[@"bindings",@"fallbacks",@"ranges",@"staged_bytes"])
            if([before[key] unsignedLongLongValue]!=[after[key] unsignedLongLongValue]){uniformFailure(__LINE__);return 1;}
        for(NSUInteger i=0;i<tiny.length;++i)if(static_cast<const uint8_t *>(tiny.contents)[i]!=0xa5){uniformFailure(__LINE__);return 1;}
        for(unsigned i=0;i<outputBytes;++i)if(static_cast<const uint8_t *>(output.contents)[i]!=0xa5){uniformFailure(__LINE__);return 1;}
        printf("METAL_UNIFORM_REJECTION path=%u bytes=2 invalid_resource=pass no_native_uniform_admission=pass timestamps_zero=pass all_guards=pass\n",path);
    }}
    if(![control qcomSetUniformBuffersEnabled:YES]){uniformFailure(__LINE__);return 1;}
    for(unsigned imported=0;imported<2;++imported) {@autoreleasepool {
    id<MTLBuffer> aliased=nil,readAlias=nil;
    if(imported) {
        void *storage=nullptr;if(posix_memalign(&storage,guard,guard*2)){uniformFailure(__LINE__);return 1;}
        NSData *owner=[NSData dataWithBytesNoCopy:storage length:guard*2 freeWhenDone:YES];
        aliased=[device newBufferWithBytesNoCopy:storage length:guard*2 options:MTLResourceStorageModeShared
            deallocator:^(void *memory,NSUInteger size){if(owner.bytes!=memory || owner.length!=size)abort();}];
        readAlias=[device newBufferWithBytesNoCopy:storage length:guard*2 options:MTLResourceStorageModeShared
            deallocator:^(void *memory,NSUInteger size){if(owner.bytes!=memory || owner.length!=size)abort();}];
    } else {aliased=[device newBufferWithLength:guard*2 options:MTLResourceStorageModeShared];readAlias=aliased;}
    if(!aliased.contents || !readAlias.contents){uniformFailure(__LINE__);return 1;}
    memset(aliased.contents,0xa5,aliased.length);auto *data=static_cast<uint32_t *>(aliased.contents);data[guard/4]=0x913abc45u;
    auto before=[control qcomUniformBufferStatistics];auto commands=[queue commandBuffer];auto encode=[commands computeCommandEncoder];
    [encode setComputePipelineState:alias];[encode setBuffer:aliased offset:guard atIndex:0];[encode setBuffer:readAlias offset:guard atIndex:3];
    [encode dispatchThreads:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(1,1,1)];[encode endEncoding];
    if(!completed(commands)){uniformFailure(__LINE__);return 1;}auto after=[control qcomUniformBufferStatistics];
    if(!before || !after || [after[@"bindings"] unsignedLongLongValue]!=[before[@"bindings"] unsignedLongLongValue] ||
        [after[@"fallbacks"] unsignedLongLongValue]<=[before[@"fallbacks"] unsignedLongLongValue]){uniformFailure(__LINE__);return 1;}
    for(unsigned i=0;i<aliased.length/4;++i) {
        const auto expected=i==guard/4?0x913abc45u:i==guard/4+1?(0x913abc45u^0x679a340du):0xa5a5a5a5u;
        if(data[i]!=expected){uniformFailure(__LINE__);return 1;}
    }
    }}
    for(unsigned path=0;path<2;++path) {
        auto &values=durations[path];
        for(size_t i=1;i<values.size();++i) {
            const double value=values[i];size_t j=i;
            while(j && values[j-1]>value){values[j]=values[j-1];--j;}values[j]=value;
        }
        auto percentile=[&](unsigned p){return values[(values.size()*p+99)/100-1];};
        printf("METAL_UNIFORM_AB path=%s samples=%lu gpu_us_p50=%.3f gpu_us_p95=%.3f gpu_us_p99=%.3f workload=producer_plus_consumer\n",
            path?"ubo":"ssbo",(unsigned long)values.size(),percentile(50),percentile(95),percentile(99));
    }
    printf("METAL_UNIFORM_BUFFERS rounds=24 checked_words=%llu selected=%llu fallback=%llu ranges=%llu staged_bytes=%llu gpu_producer=pass short_and_unaligned=pass minimum_word_source=pass subword_rejections=2 physical_alias_fallback=2 distinct_imports=pass guards=pass scope=owned-device-connection\n",
        (unsigned long long)checked,(unsigned long long)totalSelected,(unsigned long long)totalFallback,
        (unsigned long long)totalRanges,(unsigned long long)totalStaged);
    return uniformGraphics(device,library,producer)?0:1;
}

static bool uniformGraphics(id<MTLDevice> device,id<MTLLibrary> library,id<MTLComputePipelineState> producer) {
    auto control=(id<QcomUniformDiagnostics>)device;auto gmem=(id<QcomBatchGMEMControl>)device;
    if(![device respondsToSelector:@selector(qcomSetGMEMEnabled:)]){uniformFailure(__LINE__);return false;}
    struct Restore {id<QcomBatchGMEMControl> value;~Restore(){[value qcomSetGMEMAutomatic];}} restore{gmem};
    NSError *error=nil;auto desc=[MTLRenderPipelineDescriptor new];
    desc.vertexFunction=[library newFunctionWithName:@"uniform_vertex"];desc.fragmentFunction=[library newFunctionWithName:@"uniform_fragment"];
    desc.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;
    auto ordinary=[device newRenderPipelineStateWithDescriptor:desc error:&error];desc.rasterSampleCount=4;
    auto multisample=[device newRenderPipelineStateWithDescriptor:desc error:&error];
    if(!ordinary || !multisample){fprintf(stderr,"Uniform graphics: %s\n",error.localizedDescription.UTF8String);{uniformFailure(__LINE__);return false;}}
    constexpr unsigned width=64,height=64,pitch=256;
    const unsigned guard=getpagesize(),bytes=guard*2+pitch*height;
    auto backing=[device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:width height:height mipmapped:NO];
    td.storageMode=MTLStorageModeShared;td.usage=MTLTextureUsageRenderTarget;
    auto target=[backing newTextureWithDescriptor:td offset:guard bytesPerRow:pitch];
    td.textureType=MTLTextureType2DMultisample;td.sampleCount=4;td.storageMode=MTLStorageModePrivate;
    auto msaa=[device newTextureWithDescriptor:td];auto queue=[device newCommandQueue];
    if(!backing.contents || !target || !msaa || !queue){uniformFailure(__LINE__);return false;}
    uint64_t checked=0,selected=0,fallback=0;
    for(unsigned round=0;round<12;++round) {@autoreleasepool {
        const unsigned path=round&1,mode=(round/2)%3,offset=64+(round/6)*4;
        const uint32_t seed=0x6e73abcdu;
        if(![control qcomSetUniformBuffersEnabled:path!=0] || ![gmem qcomSetGMEMEnabled:mode==1]){uniformFailure(__LINE__);return false;}
        auto input=[device newBufferWithLength:offset+128 options:MTLResourceStorageModeShared];if(!input.contents){uniformFailure(__LINE__);return false;}
        memset(input.contents,0xa5,input.length);memset(backing.contents,0xa5,bytes);
        auto before=[control qcomUniformBufferStatistics];if(!before){uniformFailure(__LINE__);return false;}
        const auto oldPasses=[gmem qcomGMEMPasses];
        auto commands=[queue commandBuffer];auto compute=[commands computeCommandEncoder];
        [compute setComputePipelineState:producer];[compute setBuffer:input offset:offset atIndex:0];[compute setBytes:&seed length:4 atIndex:1];
        [compute dispatchThreads:MTLSizeMake(32,1,1) threadsPerThreadgroup:MTLSizeMake(32,1,1)];[compute endEncoding];
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];auto color=pass.colorAttachments[0];
        color.texture=mode==2?msaa:target;color.loadAction=MTLLoadActionClear;
        color.storeAction=mode==2?MTLStoreActionMultisampleResolve:MTLStoreActionStore;
        if(mode==2)color.resolveTexture=target;color.clearColor=MTLClearColorMake(0,0,0,1);
        auto render=[commands renderCommandEncoderWithDescriptor:pass];if(!render){uniformFailure(__LINE__);return false;}
        [render setRenderPipelineState:mode==2?multisample:ordinary];
        [render setVertexBuffer:input offset:offset atIndex:3];[render setFragmentBuffer:input offset:offset atIndex:3];
        [render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];[render endEncoding];
        if(!completed(commands)){uniformFailure(__LINE__);return false;}
        auto after=[control qcomUniformBufferStatistics];if(!after){uniformFailure(__LINE__);return false;}
        const auto active=[after[@"bindings"] unsignedLongLongValue]-[before[@"bindings"] unsignedLongLongValue];
        const auto inactive=[after[@"fallbacks"] unsignedLongLongValue]-[before[@"fallbacks"] unsignedLongLongValue];
        printf("METAL_UNIFORM_GRAPHICS_ROUND round=%u path=%u mode=%u offset=%u selected=%llu fallback=%llu gmem_before=%llu gmem_after=%llu\n",
            round,path,mode,offset,(unsigned long long)active,(unsigned long long)inactive,(unsigned long long)oldPasses,(unsigned long long)[gmem qcomGMEMPasses]);
        if(path?(active<3):(active || inactive<3)){uniformFailure(__LINE__);return false;}
        if(mode==1 && [gmem qcomGMEMPasses]<=oldPasses){uniformFailure(__LINE__);return false;}
        const auto *actual=static_cast<const uint8_t *>(backing.contents);
        for(unsigned i=0;i<bytes;++i) {
            uint8_t expected=0xa5;
            if(i>=guard && i<guard+pitch*height) {
                const unsigned index=i-guard,x=(index%pitch)/4,y=index/pitch,channel=index&3;
                const uint32_t value=(((x*17u+y*19u)&31u)*1664525u)^seed;
                expected=channel==3?255:uint8_t(value>>(channel*8));
            }
            if(actual[i]!=expected){fprintf(stderr,"Uniform graphics round=%u byte=%u got=%x expected=%x\n",round,i,actual[i],expected);{uniformFailure(__LINE__);return false;}}
        }
        const auto *source=static_cast<const uint8_t *>(input.contents);
        for(unsigned i=0;i<offset;++i)if(source[i]!=0xa5){uniformFailure(__LINE__);return false;}
        for(unsigned i=0;i<32;++i)if(static_cast<const uint32_t *>(input.contents)[offset/4+i]!=((i*1664525u)^seed)){uniformFailure(__LINE__);return false;}
        checked+=width*height;selected+=active;fallback+=inactive;
    }}
    printf("METAL_UNIFORM_GRAPHICS rounds=12 checked_pixels=%llu selected=%llu fallback=%llu bypass=4 gmem=4 msaa_resolve=4 gpu_producer=pass aligned_and_unaligned=pass guards=pass\n",
        (unsigned long long)checked,(unsigned long long)selected,(unsigned long long)fallback);
    return true;
}
