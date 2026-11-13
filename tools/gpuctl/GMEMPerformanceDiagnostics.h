// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <algorithm>
#include <GPURenderPass.h>
#include "GMEMBenchmarkGeometry.h"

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
    const char *geometry=getenv("QCOM_GMEM_BENCH_GEOMETRY"),*indexMode=getenv("QCOM_GMEM_BENCH_INDEXED"),
        *memoryMode=getenv("QCOM_GMEM_BENCH_MEMORYLESS"),*modes=getenv("QCOM_GMEM_BENCH_MODES");
    if((geometry && strcmp(geometry,"fullscreen") && strcmp(geometry,"sparse")) ||
        (indexMode && strcmp(indexMode,"0") && strcmp(indexMode,"1")) ||
        (memoryMode && strcmp(memoryMode,"0") && strcmp(memoryMode,"1")) ||
        (modes && strcmp(modes,"2") && strcmp(modes,"3")))return 2;
    const bool sparse=geometry && !strcmp(geometry,"sparse"),indexed=indexMode && !strcmp(indexMode,"1"),
        memoryless=memoryMode && !strcmp(memoryMode,"1");
    const unsigned modeCount=modes && !strcmp(modes,"2")?2:3;
    std::vector<float> points;
    if(!GMEMBenchmarkGeometry::make(width,height,sparse,points) || points.empty())return 2;
    const unsigned vertexCount=unsigned(points.size()/4),consumerVertices=memoryless?3:vertexCount;
    const unsigned totalDraws=draws+unsigned(memoryless),totalVertices=draws*consumerVertices+(memoryless?vertexCount:0);
    if(totalDraws>GPU::MaxCommands)return 2;
    // A diagnostic fixture limit, not a proof of hardware stream capacity.
    // The raw VSC size units and complete overflow handling remain separate.
    if(modeCount==3 && totalVertices>4096) {
        fputs("GMEM benchmark VSC fixture is limited to4096 vertices; set QCOM_GMEM_BENCH_MODES=2 for larger replay comparisons\n",stderr);return 2;
    }
    auto control=(id<QcomGMEMBenchmarkDiagnostics>)device;
    if(modeCount==3 && ![device respondsToSelector:@selector(qcomSetGMEMBinningEnabled:)])return 1;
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
struct GMEMBenchOutput {float4 value [[color(1)]];};
fragment GMEMBenchOutput gmem_bench_producer(float4 p [[position]]) {
    GMEMBenchOutput output;output.value=float4(float(uint(p.x)%8u)*0.125f,float(uint(p.y)%8u)*0.125f,0.5f,1.0f);return output;
}
)MSL";
        auto library=[device newLibraryWithSource:source options:nil error:&error];
        auto queue=[device newCommandQueue];
        const float fullscreenPoints[]={-1,-1,0,1, 3,-1,0,1, -1,3,0,1};
        auto vertex=[device newBufferWithBytes:points.data() length:points.size()*sizeof(float) options:MTLResourceStorageModeShared];
        auto fullscreen=memoryless && sparse?[device newBufferWithBytes:fullscreenPoints length:sizeof(fullscreenPoints) options:MTLResourceStorageModeShared]:vertex;
        id<MTLBuffer> indexBuffer=nil;std::vector<uint32_t> indices;
        if(indexed) {
            indices.resize(vertexCount);for(unsigned i=0;i<vertexCount;++i)indices[i]=i;
            indexBuffer=[device newBufferWithBytes:indices.data() length:indices.size()*sizeof(uint32_t) options:MTLResourceStorageModeShared];
            if(!indexBuffer)return 1;
        }
        auto pd=[MTLRenderPipelineDescriptor new];pd.vertexFunction=[library newFunctionWithName:@"gmem_bench_vertex"];
        pd.colorAttachments[0].pixelFormat=memoryless?MTLPixelFormatRG32Float:MTLPixelFormatBGRA8Unorm;
        pd.colorAttachments[1].pixelFormat=memoryless?MTLPixelFormatRG32Float:MTLPixelFormatRGBA16Float;
        id<MTLRenderPipelineState> producer=nil;
        if(memoryless) {
            pd.fragmentFunction=[library newFunctionWithName:@"gmem_bench_producer"];
            producer=[device newRenderPipelineStateWithDescriptor:pd error:&error];
        }
        pd.fragmentFunction=[library newFunctionWithName:@"gmem_bench_fragment"];
        pd.colorAttachments[1].writeMask=MTLColorWriteMaskNone;
        auto pipeline=[device newRenderPipelineStateWithDescriptor:pd error:&error];
        if(!library || !queue || !vertex || !fullscreen || !pipeline || (memoryless && !producer)) {
            fprintf(stderr,"GMEM benchmark setup: %s\n",error.localizedDescription.UTF8String);return 1;
        }
        const auto setupMs=(CACurrentMediaTime()-setupBegin)*1000;
        const NSUInteger guard=getpagesize();
        const NSUInteger outputBytes=memoryless?8:4;
        const NSUInteger pitch[]={((NSUInteger(width)*outputBytes+255)&~NSUInteger(255)),((NSUInteger(width)*8+511)&~NSUInteger(511))};
        const NSUInteger length[]={2*guard+pitch[0]*height,2*guard+pitch[1]*height};
        id<MTLBuffer> buffers[2]={nil,nil};id<MTLTexture> textures[2]={nil,nil};std::vector<uint8_t> expected[2];
        for(unsigned plane=0;plane<2;++plane) {
            if(length[plane]>device.maxBufferLength)return 2;
            const auto format=memoryless?MTLPixelFormatRG32Float:plane?MTLPixelFormatRGBA16Float:MTLPixelFormatBGRA8Unorm;
            auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:width height:height mipmapped:NO];
            td.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead;
            if(memoryless && plane) {
                td.storageMode=MTLStorageModeMemoryless;textures[plane]=[device newTextureWithDescriptor:td];
                if(!textures[plane])return 1;continue;
            }
            td.storageMode=MTLStorageModeShared;
            buffers[plane]=[device newBufferWithLength:length[plane] options:MTLResourceStorageModeShared];
            textures[plane]=[buffers[plane] newTextureWithDescriptor:td offset:guard bytesPerRow:pitch[plane]];
            if(!buffers[plane].contents || !textures[plane])return 1;
            memset(buffers[plane].contents,0xa5,length[plane]);expected[plane].assign(length[plane],0xa5);
        }
        for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x) {
            const bool covered=GMEMBenchmarkGeometry::covered(x,y,width,height,sparse);
            if(memoryless) {
                // RG32F output preserves both fetched components bit-for-bit;
                // no BGRA quantization can conceal a wrong memoryless value.
                const float output[]={covered?float(x%8)*0.125f:0.25f,covered?float(y%8)*0.125f:0.75f};
                memcpy(expected[0].data()+guard+y*pitch[0]+x*8,output,8);
            } else {
                const __fp16 input[]={__fp16(float((x/8)%8)*0.125f),__fp16(float((y/8)%8)*0.125f),__fp16(0.5f),__fp16(1)};
                memcpy(static_cast<uint8_t *>(buffers[1].contents)+guard+y*pitch[1]+x*8,input,8);
                memcpy(expected[1].data()+guard+y*pitch[1]+x*8,input,8);
                const uint8_t shaded[]={uint8_t((((x+y+1)%8)*255+4)/8),uint8_t((((y/8)%8)*255+4)/8),uint8_t((((x/8)%8)*255+4)/8),255};
                const uint8_t clear[]={159,96,32,223};
                memcpy(expected[0].data()+guard+y*pitch[0]+x*4,covered?shaded:clear,4);
            }
        }
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];
        for(unsigned plane=0;plane<2;++plane) {
            pass.colorAttachments[plane].texture=textures[plane];
            pass.colorAttachments[plane].loadAction=plane && !memoryless?MTLLoadActionLoad:MTLLoadActionClear;
            pass.colorAttachments[plane].storeAction=memoryless && plane?MTLStoreActionDontCare:MTLStoreActionStore;
        }
        pass.colorAttachments[0].clearColor=MTLClearColorMake(0.125,0.375,0.625,0.875);
        if(memoryless)pass.colorAttachments[1].clearColor=MTLClearColorMake(0.25,0.75,0.5,1);
        struct Metrics {std::vector<double> encode,submitRetire,gpuSpan;unsigned longFrames=0;};
        Metrics values[3];const char *names[]={"bypass","replay","binned"};constexpr unsigned warmup=3;
        const unsigned checkedPlanes=memoryless?1:2;
        const auto checkedBytes=length[0]+(memoryless?0:length[1]);
        printf("GMEM_BENCH_BEGIN width=%u height=%u draws=%u rounds=%u warmup=%u setup_ms=%.6f setup_cache_state=uncontrolled display_measured=0 fixture_version=2 geometry=%s indexed=%u memoryless=%u primary=%s modes=%u total_draws=%u total_vertices=%u cpu_images=%u memoryless_proxy=%u\n",width,height,draws,rounds,warmup,setupMs,sparse?"sparse":"fullscreen",unsigned(indexed),unsigned(memoryless),memoryless?"rg32float":"bgra8",modeCount,totalDraws,totalVertices,checkedPlanes,unsigned(memoryless));fflush(stdout);
        uint32_t lastBinningSequence=0;
        for(unsigned round=0;round<rounds+warmup;++round)for(unsigned order=0;order<modeCount;++order) {@autoreleasepool {
            const unsigned mode=(round+order)%modeCount;
            const bool selected=mode==2?[control qcomSetGMEMBinningEnabled:YES]:[control qcomSetGMEMEnabled:mode==1];
            if(!selected)return 1;
            const auto before=[control qcomGMEMPasses];
            memset(buffers[0].contents,0xa5,length[0]); // Fresh output, outside all timed intervals.
            const auto encodeBegin=CACurrentMediaTime();
            auto commands=[queue commandBuffer];auto render=[commands renderCommandEncoderWithDescriptor:pass];if(!render)return 1;
            auto emit=[&](NSUInteger count) {
                if(indexed)[render drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:count indexType:MTLIndexTypeUInt32 indexBuffer:indexBuffer indexBufferOffset:0];
                else [render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:count];
            };
            if(memoryless) {
                [render setRenderPipelineState:producer];[render setVertexBuffer:vertex offset:0 atIndex:0];emit(vertexCount);
            }
            [render setRenderPipelineState:pipeline];[render setVertexBuffer:memoryless?fullscreen:vertex offset:0 atIndex:0];
            for(unsigned draw=0;draw<draws;++draw)emit(consumerVertices);
            [render endEncoding];const auto encodeEnd=CACurrentMediaTime();
            [commands commit];[commands waitUntilCompleted];const auto retired=CACurrentMediaTime();
            if(commands.status!=MTLCommandBufferStatusCompleted) {
                fprintf(stderr,"GMEM benchmark command: %s\n",commands.error.localizedDescription.UTF8String);return 1;
            }
            if([control qcomGMEMPasses]-before!=(mode?1u:0u)) {fputs("GMEM benchmark requested path was not admitted\n",stderr);return 1;}
            uint32_t binningSequence=0,binningSizeValue=0;
            if(mode==2) {
                const auto data=IORegistryEntryCreateCFProperty(service,CFSTR("GPUVSCResultV1"),kCFAllocatorDefault,0);
                // GPUVSCResultV1 has its own fixed diagnostic wire layout.
                // Reading it must not require the optional render-pass
                // binning command structs to exist in the source build.
                struct BinningReport {uint32_t pid,sequence,completed,control,progress,replay,words[16];} report{};
                static_assert(sizeof(BinningReport)==88,"GPUVSCResultV1 wire layout");
                constexpr uint32_t streamBytes=0x20000;
                const bool valid=data && CFGetTypeID(data)==CFDataGetTypeID() && CFDataGetLength((CFDataRef)data)==sizeof(report);
                if(valid)memcpy(&report,CFDataGetBytePtr((CFDataRef)data),sizeof(report));
                if(data)CFRelease(data);
                // Sanity ceiling on the raw size values; their units are not decoded here.
                bool bounded=true;
                for(auto bytes:report.words) {
                    bounded&=bytes<=streamBytes-32;binningSizeValue+=bytes;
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
            for(unsigned plane=0;plane<checkedPlanes;++plane)if(memcmp(buffers[plane].contents,expected[plane].data(),length[plane])) {
                const auto *actual=static_cast<const uint8_t *>(buffers[plane].contents);
                for(NSUInteger i=0;i<length[plane];++i)if(actual[i]!=expected[plane][i]) {
                    fprintf(stderr,"GMEM benchmark mismatch round=%u mode=%s plane=%u byte=%lu actual=%u expected=%u\n",round,names[mode],plane,(unsigned long)i,actual[i],expected[plane][i]);break;
                }
                return 1;
            }
            if(memcmp(vertex.contents,points.data(),points.size()*sizeof(float)) ||
                (memoryless && sparse && memcmp(fullscreen.contents,fullscreenPoints,sizeof(fullscreenPoints))) ||
                (indexed && memcmp(indexBuffer.contents,indices.data(),indices.size()*sizeof(uint32_t)))) {
                fputs("GMEM benchmark readonly vertex/index input changed\n",stderr);return 1;
            }
            const double encodeMs=(encodeEnd-encodeBegin)*1000,submitMs=(retired-encodeEnd)*1000,gpuMs=(gpuEnd-gpuBegin)*1000;
            if(round>=warmup) {
                auto &v=values[mode];v.encode.push_back(encodeMs);v.submitRetire.push_back(submitMs);v.gpuSpan.push_back(gpuMs);
                if(encodeMs+submitMs>1000.0/60.0)++v.longFrames;
            }
            printf("GMEM_BENCH_SAMPLE round=%u warmup=%u mode=%s encode_ms=%.6f submit_retire_ms=%.6f gpu_span_ms=%.6f vsc_sequence=%u vsc_size_sum=%u full_bytes=%llu checked=exact\n",round,round<warmup,names[mode],encodeMs,submitMs,gpuMs,binningSequence,binningSizeValue,(unsigned long long)checkedBytes);fflush(stdout);
        }}
        auto quantile=[](std::vector<double> &samples,unsigned percentile) {
            std::sort(samples.begin(),samples.end());return samples[(samples.size()*percentile+99)/100-1];
        };
        for(unsigned mode=0;mode<modeCount;++mode) {
            auto &v=values[mode];if(v.gpuSpan.size()!=rounds)return 1;
            std::vector<double> *series[]={&v.encode,&v.submitRetire,&v.gpuSpan};const char *stages[]={"encode","submit-retire","gpu-span"};
            for(unsigned stage=0;stage<3;++stage)printf("GMEM_BENCH_STATS mode=%s stage=%s samples=%u p50_ms=%.6f p95_ms=%.6f p99_ms=%.6f\n",names[mode],stages[stage],rounds,quantile(*series[stage],50),quantile(*series[stage],95),quantile(*series[stage],99));
            printf("GMEM_BENCH_BUDGET mode=%s cpu_encode_through_retire_over_16_67ms=%u failures=0\n",names[mode],v.longFrames);
        }
        printf("GMEM_BENCH_DONE modes=%u full_images_and_guards=exact display_measured=0 cpu_images=%u memoryless_proxy=%u geometry_inputs=exact\n",modeCount,checkedPlanes,unsigned(memoryless));return 0;
    } @finally {IOObjectRelease(service);[control qcomSetGMEMAutomatic];}
}
