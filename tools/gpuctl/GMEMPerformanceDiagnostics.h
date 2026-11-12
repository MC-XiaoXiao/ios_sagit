// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <algorithm>
#include <GPURenderPass.h>

@protocol QcomGMEMBenchmarkDiagnostics <QcomGMEMDiagnostics>
- (BOOL)qcomSetGMEMBinningEnabled:(BOOL)enabled;
@end

// The same immutable shaders, attachments and draw list run in rotating order.
// CPU submit/retire contains GPU execution; these intervals must not be added.
// GPUStart/End bound the command buffer's native jobs, including inter-job gaps.
static int gmemPerformance(id<MTLDevice> device,const char *configuration) {
    unsigned width=0,height=0,draws=0,rounds=0;int consumed=0;
    if(sscanf(configuration,"%u:%u:%u:%u%n",&width,&height,&draws,&rounds,&consumed)!=4 ||
        !consumed || configuration[consumed] || width<512 || width>1088 || (width&3) ||
        height<512 || height>1920 || (height&31) || !draws || draws>32 || rounds<8 || rounds>128)return 2;
    auto control=(id<QcomGMEMBenchmarkDiagnostics>)device;
    if(![device respondsToSelector:@selector(qcomSetGMEMBinningEnabled:)])return 1;
    uint32_t iterator=0,service=0;
    if(IOServiceGetMatchingServices(0,IOServiceMatching("QcomGPU"),&iterator)!=KERN_SUCCESS)return 1;
    while(auto candidate=IOIteratorNext(iterator)) {
        uint64_t registry=0;
        if(IORegistryEntryGetRegistryEntryID(candidate,&registry)==KERN_SUCCESS && registry==device.registryID) {
            service=candidate;break;
        }
        IOObjectRelease(candidate);
    }
    IOObjectRelease(iterator);if(!service)return 1;
    @try {
        if(![control qcomSetGMEMEnabled:NO])return 1;
        NSError *error=nil;
        const auto setupBegin=CACurrentMediaTime();
        NSString *source=@R"MSL(
struct GMEMBenchVertex {float4 position [[position]];};
vertex GMEMBenchVertex gmem_bench_vertex(device const float4 *points [[buffer(0)]],uint i [[vertex_id]]) {
    GMEMBenchVertex output;output.position=points[i];return output;
}
fragment float4 gmem_bench_fragment(float4 p [[position]],float4 previous [[color(1)]]) {
    return float4(previous.x,previous.y,float(uint(p.x+p.y)%8u)*0.125f,1.0f);
}
)MSL";
        auto library=[device newLibraryWithSource:source options:nil error:&error];
        auto queue=[device newCommandQueue];
        const float points[]={-1,-1,0,1, 3,-1,0,1, -1,3,0,1};
        auto vertex=[device newBufferWithBytes:points length:sizeof(points) options:MTLResourceStorageModeShared];
        auto pd=[MTLRenderPipelineDescriptor new];pd.vertexFunction=[library newFunctionWithName:@"gmem_bench_vertex"];
        pd.fragmentFunction=[library newFunctionWithName:@"gmem_bench_fragment"];
        pd.colorAttachments[0].pixelFormat=MTLPixelFormatBGRA8Unorm;
        pd.colorAttachments[1].pixelFormat=MTLPixelFormatRGBA16Float;
        pd.colorAttachments[1].writeMask=MTLColorWriteMaskNone;
        auto pipeline=[device newRenderPipelineStateWithDescriptor:pd error:&error];
        if(!library || !queue || !vertex || !pipeline) {
            fprintf(stderr,"GMEM benchmark setup: %s\n",error.localizedDescription.UTF8String);return 1;
        }
        const auto setupMs=(CACurrentMediaTime()-setupBegin)*1000;
        const NSUInteger guard=getpagesize();
        const NSUInteger pitch[]={((NSUInteger(width)*4+255)&~NSUInteger(255)),((NSUInteger(width)*8+511)&~NSUInteger(511))};
        const NSUInteger length[]={2*guard+pitch[0]*height,2*guard+pitch[1]*height};
        id<MTLBuffer> buffers[2];id<MTLTexture> textures[2];std::vector<uint8_t> expected[2];
        for(unsigned plane=0;plane<2;++plane) {
            if(length[plane]>device.maxBufferLength)return 2;
            buffers[plane]=[device newBufferWithLength:length[plane] options:MTLResourceStorageModeShared];
            auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:plane?MTLPixelFormatRGBA16Float:MTLPixelFormatBGRA8Unorm width:width height:height mipmapped:NO];
            td.storageMode=MTLStorageModeShared;td.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead;
            textures[plane]=[buffers[plane] newTextureWithDescriptor:td offset:guard bytesPerRow:pitch[plane]];
            if(!buffers[plane].contents || !textures[plane])return 1;
            memset(buffers[plane].contents,0xa5,length[plane]);expected[plane].assign(length[plane],0xa5);
        }
        for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x) {
            const __fp16 input[]={__fp16(float((x/8)%8)*0.125f),__fp16(float((y/8)%8)*0.125f),__fp16(0.5f),__fp16(1)};
            memcpy(static_cast<uint8_t *>(buffers[1].contents)+guard+y*pitch[1]+x*8,input,8);
            memcpy(expected[1].data()+guard+y*pitch[1]+x*8,input,8);
            const uint8_t output[]={uint8_t((((x+y+1)%8)*255+4)/8),uint8_t((((y/8)%8)*255+4)/8),uint8_t((((x/8)%8)*255+4)/8),255};
            memcpy(expected[0].data()+guard+y*pitch[0]+x*4,output,4);
        }
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];
        for(unsigned plane=0;plane<2;++plane) {
            pass.colorAttachments[plane].texture=textures[plane];
            pass.colorAttachments[plane].loadAction=plane?MTLLoadActionLoad:MTLLoadActionClear;
            pass.colorAttachments[plane].storeAction=MTLStoreActionStore;
        }
        pass.colorAttachments[0].clearColor=MTLClearColorMake(0.125,0.375,0.625,0.875);
        struct Metrics {std::vector<double> encode,submitRetire,gpuSpan;unsigned longFrames=0;};
        Metrics values[3];const char *names[]={"bypass","replay","binned"};constexpr unsigned warmup=3;
        printf("GMEM_BENCH_BEGIN width=%u height=%u draws=%u rounds=%u warmup=%u setup_ms=%.6f setup_cache_state=uncontrolled display_measured=0\n",width,height,draws,rounds,warmup,setupMs);fflush(stdout);
        uint32_t lastBinningSequence=0;
        for(unsigned round=0;round<rounds+warmup;++round)for(unsigned order=0;order<3;++order) {@autoreleasepool {
            const unsigned mode=(round+order)%3;
            const bool selected=mode==2?[control qcomSetGMEMBinningEnabled:YES]:[control qcomSetGMEMEnabled:mode==1];
            if(!selected)return 1;
            const auto before=[control qcomGMEMPasses];const auto encodeBegin=CACurrentMediaTime();
            auto commands=[queue commandBuffer];auto render=[commands renderCommandEncoderWithDescriptor:pass];if(!render)return 1;
            [render setRenderPipelineState:pipeline];[render setVertexBuffer:vertex offset:0 atIndex:0];
            for(unsigned draw=0;draw<draws;++draw)[render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [render endEncoding];const auto encodeEnd=CACurrentMediaTime();
            [commands commit];[commands waitUntilCompleted];const auto retired=CACurrentMediaTime();
            if(commands.status!=MTLCommandBufferStatusCompleted) {
                fprintf(stderr,"GMEM benchmark command: %s\n",commands.error.localizedDescription.UTF8String);return 1;
            }
            if([control qcomGMEMPasses]-before!=(mode?1u:0u)) {fputs("GMEM benchmark requested path was not admitted\n",stderr);return 1;}
            uint32_t binningSequence=0,binningSizeValue=0;
            if(mode==2) {
                const auto data=IORegistryEntryCreateCFProperty(service,CFSTR("GPUVSCResultV1"),kCFAllocatorDefault,0);
                GPU::RenderPass::BinningReport report{};
                const bool valid=data && CFGetTypeID(data)==CFDataGetTypeID() && CFDataGetLength((CFDataRef)data)==sizeof(report);
                if(valid)memcpy(&report,CFDataGetBytePtr((CFDataRef)data),sizeof(report));
                if(data)CFRelease(data);
                // Sanity ceiling on the raw size values; their units are not decoded here.
                bool bounded=true;
                for(auto bytes:report.words) {
                    bounded&=bytes<=GPU::RenderPass::BinningStreamBytes-32;binningSizeValue+=bytes;
                }
                if(!valid || report.pid!=uint32_t(getpid()) || !report.completed || report.control ||
                    !report.progress || report.sequence<=lastBinningSequence || !bounded || !binningSizeValue) {
                    fputs("GMEM benchmark lacks a fresh completed hardware VSC report\n",stderr);return 1;
                }
                lastBinningSequence=binningSequence=report.sequence;
            }
            const double gpuBegin=commands.GPUStartTime,gpuEnd=commands.GPUEndTime;
            if(!std::isfinite(gpuBegin) || !std::isfinite(gpuEnd) || gpuBegin<=0 || gpuEnd<gpuBegin) {fputs("GMEM benchmark requires valid native GPU timestamps\n",stderr);return 1;}
            // Every byte, including the complete readonly input and row/outer
            // guards, is checked after retirement, outside the timed intervals.
            for(unsigned plane=0;plane<2;++plane)if(memcmp(buffers[plane].contents,expected[plane].data(),length[plane])) {
                const auto *actual=static_cast<const uint8_t *>(buffers[plane].contents);
                for(NSUInteger i=0;i<length[plane];++i)if(actual[i]!=expected[plane][i]) {
                    fprintf(stderr,"GMEM benchmark mismatch round=%u mode=%s plane=%u byte=%lu actual=%u expected=%u\n",round,names[mode],plane,(unsigned long)i,actual[i],expected[plane][i]);break;
                }
                return 1;
            }
            const double encodeMs=(encodeEnd-encodeBegin)*1000,submitMs=(retired-encodeEnd)*1000,gpuMs=(gpuEnd-gpuBegin)*1000;
            if(round>=warmup) {
                auto &v=values[mode];v.encode.push_back(encodeMs);v.submitRetire.push_back(submitMs);v.gpuSpan.push_back(gpuMs);
                if(encodeMs+submitMs>1000.0/60.0)++v.longFrames;
            }
            printf("GMEM_BENCH_SAMPLE round=%u warmup=%u mode=%s encode_ms=%.6f submit_retire_ms=%.6f gpu_span_ms=%.6f vsc_sequence=%u vsc_size_sum=%u full_bytes=%llu checked=exact\n",round,round<warmup,names[mode],encodeMs,submitMs,gpuMs,binningSequence,binningSizeValue,(unsigned long long)(length[0]+length[1]));fflush(stdout);
        }}
        auto quantile=[](std::vector<double> &samples,unsigned percentile) {
            std::sort(samples.begin(),samples.end());return samples[(samples.size()*percentile+99)/100-1];
        };
        for(unsigned mode=0;mode<3;++mode) {
            auto &v=values[mode];if(v.gpuSpan.size()!=rounds)return 1;
            std::vector<double> *series[]={&v.encode,&v.submitRetire,&v.gpuSpan};const char *stages[]={"encode","submit-retire","gpu-span"};
            for(unsigned stage=0;stage<3;++stage)printf("GMEM_BENCH_STATS mode=%s stage=%s samples=%u p50_ms=%.6f p95_ms=%.6f p99_ms=%.6f\n",names[mode],stages[stage],rounds,quantile(*series[stage],50),quantile(*series[stage],95),quantile(*series[stage],99));
            printf("GMEM_BENCH_BUDGET mode=%s cpu_encode_through_retire_over_16_67ms=%u failures=0\n",names[mode],v.longFrames);
        }
        puts("GMEM_BENCH_DONE modes=3 full_images_and_guards=exact display_measured=0");return 0;
    } @finally {IOObjectRelease(service);[control qcomSetGMEMAutomatic];}
}
