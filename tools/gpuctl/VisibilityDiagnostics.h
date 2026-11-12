// SPDX-License-Identifier: MIT
#pragma once
#include "DepthStorageDiagnostics.h"
@protocol QcomVisibilityDiagnostics
- (BOOL)qcomVisibilityQueriesEnabled;
@end
static int visibilityQueries(id<MTLDevice> device) {
    if(![device respondsToSelector:@selector(qcomVisibilityQueriesEnabled)] || ![(id<QcomVisibilityDiagnostics>)device qcomVisibilityQueriesEnabled]){fprintf(stderr,"A5xx visibility queries are unavailable on this candidate\n");return 1;}
    NSError *error=nil;
    NSString *source=@R"MSL(
#include <metal_stdlib>
using namespace metal;
vertex float4 visibility_vertex(uint i [[vertex_id]],constant float &depth [[buffer(0)]]) {
    float x=i==1?3.0:-1.0;float y=i==2?3.0:-1.0;return float4(x,y,depth,1.0);
}
fragment float4 visibility_fragment() {return float4(1.0,0.0,0.0,1.0);}
kernel void visibility_consume(device const uint *source [[buffer(0)]],device uint *destination [[buffer(1)]],uint i [[thread_position_in_grid]]) {
    destination[i]=source[i]^(0x51700000u+i*0x010101u);
}
)MSL";
    auto library=[device newLibraryWithSource:source options:nil error:&error];auto queue=[device newCommandQueue];
    auto consume=[device newComputePipelineStateWithFunction:[library newFunctionWithName:@"visibility_consume"] error:&error];
    const float visible=0.25f,hidden=0.75f;
    auto front=[device newBufferWithBytes:&visible length:4 options:MTLResourceStorageModeShared];
    auto back=[device newBufferWithBytes:&hidden length:4 options:MTLResourceStorageModeShared];
    if(!library || !queue || !consume || !front || !back){fprintf(stderr,"Visibility setup: %s\n",error.localizedDescription.UTF8String);return 1;}
    unsigned selectedSamples=0,selectedAspects=0,selectedBorrowed=0;
    if(const char *selection=getenv("QCOM_VISIBILITY_CASE")) {
        int consumed=0;
        if(sscanf(selection,"%u:%u:%u%n",&selectedSamples,&selectedAspects,&selectedBorrowed,&consumed)!=3 ||
            !consumed || selection[consumed] || (selectedSamples!=1 && selectedSamples!=2 && selectedSamples!=4) ||
            selectedAspects>2 || selectedBorrowed>1)return 2;
    }
    constexpr unsigned queries=8;unsigned width=32,height=32;
    if(const char *extent=getenv("QCOM_VISIBILITY_EXTENT")) {
        int consumed=0;
        if(sscanf(extent,"%u:%u%n",&width,&height,&consumed)!=2 || !consumed || extent[consumed] ||
            !width || !height || width>4096 || height>1024)return 2;
    }
    if((width>256 || height>256) && !getenv("QCOM_VISIBILITY_DEPTH_LAYOUT") &&
        !getenv("QCOM_VISIBILITY_STENCIL_LAYOUT"))return 2;
    const unsigned pitch=(width*4+63)&~63u;
    unsigned constrained=0;
    if(const char *value=getenv("QCOM_VISIBILITY_CONSTRAINED_DEPTH")) {
        if(!strcmp(value,"width"))constrained=1;else if(!strcmp(value,"height"))constrained=2;else return 2;
        if(!selectedSamples || selectedAspects>1 || width<2 || height<2)return 2;
    }
    bool drawDepthClear=false;
    if(const char *value=getenv("QCOM_VISIBILITY_DEPTH_INIT")) {
        if(strcmp(value,"draw") || !selectedSamples || selectedAspects>1 || constrained)return 2;
        drawDepthClear=true;
    }
    const float clearValue=0.5f;
    auto clearDepth=[device newBufferWithBytes:&clearValue length:4 options:MTLResourceStorageModeShared];
    auto clearStateDescriptor=[MTLDepthStencilDescriptor new];clearStateDescriptor.depthCompareFunction=MTLCompareFunctionAlways;
    clearStateDescriptor.depthWriteEnabled=YES;auto clearState=[device newDepthStencilStateWithDescriptor:clearStateDescriptor];
    if(!clearDepth || !clearState)return 1;
    const unsigned guard=getpagesize();unsigned cases=0,failedCases=0;
    for(unsigned samples:{1u,2u,4u})for(unsigned borrowed:{0u,1u})for(unsigned aspects=0;aspects<3;++aspects) {@autoreleasepool {
        if(selectedSamples && (samples!=selectedSamples || aspects!=selectedAspects || borrowed!=selectedBorrowed))continue;
        printf("METAL_VISIBILITY_BEGIN samples=%u borrowed=%u aspects=%u width=%u height=%u pitch=%u\n",samples,borrowed,aspects,width,height,pitch);fflush(stdout);
        if(![device supportsTextureSampleCount:samples])return 1;
        auto pd=[MTLRenderPipelineDescriptor new];pd.vertexFunction=[library newFunctionWithName:@"visibility_vertex"];
        pd.fragmentFunction=[library newFunctionWithName:@"visibility_fragment"];
        pd.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;pd.depthAttachmentPixelFormat=aspects<2?MTLPixelFormatDepth32Float:MTLPixelFormatInvalid;
        pd.stencilAttachmentPixelFormat=aspects==0?MTLPixelFormatStencil8:MTLPixelFormatInvalid;pd.rasterSampleCount=samples;
        auto pipeline=[device newRenderPipelineStateWithDescriptor:pd error:&error];
        const char *depthProbe=getenv("QCOM_VISIBILITY_DEPTH_LAYOUT"),*stencilProbe=getenv("QCOM_VISIBILITY_STENCIL_LAYOUT");
        if(depthProbe || stencilProbe) {
            if((depthProbe && stencilProbe) || strcmp(stencilProbe?stencilProbe:depthProbe,"1") || !selectedSamples ||
                aspects!=(stencilProbe?0u:1u) || constrained || drawDepthClear || !pipeline)return 2;
            return depthStorageProbe(device,queue,pipeline,width,height,samples,stencilProbe!=nullptr);
        }
        auto depthState=[MTLDepthStencilDescriptor new];depthState.depthCompareFunction=aspects<2?MTLCompareFunctionLess:MTLCompareFunctionAlways;depthState.depthWriteEnabled=NO;
        auto passState=[device newDepthStencilStateWithDescriptor:depthState];
        if(aspects==0) {depthState.frontFaceStencil=[MTLStencilDescriptor new];depthState.backFaceStencil=[MTLStencilDescriptor new];
        depthState.frontFaceStencil.stencilCompareFunction=depthState.backFaceStencil.stencilCompareFunction=MTLCompareFunctionNever;}
        auto rejectStencil=[device newDepthStencilStateWithDescriptor:depthState];
        auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:width height:height mipmapped:NO];
        td.storageMode=MTLStorageModeShared;td.usage=MTLTextureUsageRenderTarget;
        auto pixels=[device newBufferWithLength:guard*2+pitch*height options:MTLResourceStorageModeShared];
        auto target=[pixels newTextureWithDescriptor:td offset:guard bytesPerRow:pitch];
        td.storageMode=MTLStorageModePrivate;td.sampleCount=samples;
        if(samples>1)td.textureType=MTLTextureType2DMultisample;
        auto msaa=samples>1?[device newTextureWithDescriptor:td]:target;
        td.pixelFormat=MTLPixelFormatDepth32Float;auto depth=[device newTextureWithDescriptor:td];
        td.pixelFormat=MTLPixelFormatStencil8;auto stencil=[device newTextureWithDescriptor:td];
        auto results=[device newBufferWithLength:guard*2+128 options:MTLResourceStorageModeShared];
        auto consumers=[device newBufferWithLength:guard*2+queries*16 options:MTLResourceStorageModeShared];
        if(!consumers.contents || !pipeline || !passState || !rejectStencil || !target || !msaa || !depth || !stencil || !results.contents || !pixels.contents) {
            fprintf(stderr,"Visibility configuration samples=%u: %s\n",samples,error.localizedDescription.UTF8String);return 1;
        }
        // Unretained command buffers require the test itself to keep every
        // borrowed resource alive through completion, including under ARC -O2.
        NSArray * __attribute__((objc_precise_lifetime)) liveResources=@[pipeline,passState,rejectStencil,
            pixels,target,msaa,depth,stencil,results,consumers,front,back,consume,queue,clearDepth,clearState];
        memset(results.contents,0xa5,results.length);memset(pixels.contents,0xa5,pixels.length);memset(consumers.contents,0xa5,consumers.length);
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];pass.visibilityResultBuffer=results;
        pass.colorAttachments[0].texture=msaa;pass.colorAttachments[0].loadAction=MTLLoadActionClear;
        pass.colorAttachments[0].clearColor=MTLClearColorMake(0,0,1,1);
        pass.colorAttachments[0].storeAction=samples>1?MTLStoreActionMultisampleResolve:MTLStoreActionStore;
        if(samples>1)pass.colorAttachments[0].resolveTexture=target;
        pass.depthAttachment.texture=aspects<2?depth:nil;pass.depthAttachment.loadAction=MTLLoadActionClear;
        pass.depthAttachment.storeAction=MTLStoreActionDontCare;pass.depthAttachment.clearDepth=0.5;
        pass.stencilAttachment.texture=aspects==0?stencil:nil;pass.stencilAttachment.loadAction=MTLLoadActionClear;
        pass.stencilAttachment.storeAction=MTLStoreActionDontCare;pass.stencilAttachment.clearStencil=0;
        auto commands=borrowed?[queue commandBufferWithUnretainedReferences]:[queue commandBuffer];
        // Diagnostic A/B: initialize the same D32 attachment through RB
        // instead of assuming its raw compute-clear address permutation.
        // This primitive is outside the query interval. The ordinary query
        // pass still checks every pixel, consumer, result and guard.
        if(drawDepthClear) {
            MTLRenderPassDescriptor *initialize=[pass copy];initialize.visibilityResultBuffer=nil;
            initialize.depthAttachment.loadAction=MTLLoadActionDontCare;
            initialize.depthAttachment.storeAction=MTLStoreActionStore;
            initialize.colorAttachments[0].resolveTexture=nil;
            initialize.colorAttachments[0].storeAction=MTLStoreActionStore;
            initialize.stencilAttachment.loadAction=MTLLoadActionDontCare;
            auto clear=[commands renderCommandEncoderWithDescriptor:initialize];
            if(!clear){fprintf(stderr,"Depth raster initialization encoder: %s\n",commands.error.localizedDescription.UTF8String);return 1;}
            [clear setRenderPipelineState:pipeline];[clear setDepthStencilState:clearState];
            [clear setVertexBuffer:clearDepth offset:0 atIndex:0];
            [clear drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];[clear endEncoding];
            pass.depthAttachment.loadAction=MTLLoadActionLoad;
            printf("METAL_VISIBILITY_DEPTH_INIT method=draw samples=%u width=%u height=%u\n",samples,width,height);
        }
        if(constrained==1)pass.renderTargetWidth=width-1;
        if(constrained==2)pass.renderTargetHeight=height-1;
        auto encoder=[commands renderCommandEncoderWithDescriptor:pass];
        if(constrained) {
            if(encoder || !commands.error || ![commands.error.localizedDescription containsString:@"depth-stencil-clear-extent"]) {
                if(encoder)[encoder endEncoding];fprintf(stderr,"Expected explicit constrained depth/stencil clear rejection\n");return 1;
            }
            printf("METAL_VISIBILITY_REJECTED constrained=%s samples=%u width=%u height=%u submitted=0 reason=depth-stencil-clear-extent\n",
                constrained==1?"width":"height",samples,width,height);return 0;
        }
        if(!encoder)return 1;
        [encoder setRenderPipelineState:pipeline];[encoder setDepthStencilState:passState];
        for(unsigned query=0;query<queries;++query) {
            const auto mode=query==3 || query==4?MTLVisibilityResultModeBoolean:MTLVisibilityResultModeCounting;
            [encoder setVisibilityResultMode:mode offset:guard+8+query*8];
            if(query==5)continue; // enabled test without any drawing writes0
            [encoder setDepthStencilState:query==6?rejectStencil:passState];
            [encoder setVertexBuffer:query==1 || query==4?back:front offset:0 atIndex:0];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            if(query==2)[encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        }
        [encoder setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0];
        [encoder setDepthStencilState:passState];[encoder setVertexBuffer:front offset:0 atIndex:0];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];[encoder endEncoding];
        // Neither consumer uses a CPU readback or a host wait on the query.
        // First consume after raster in this command buffer, then from the next
        // buffer on the same queue. All borrowed resources remain live here.
        auto encodeConsumer=[&](id<MTLCommandBuffer> buffer,NSUInteger outputOffset)->bool {
            auto compute=[buffer computeCommandEncoder];if(!compute)return false;
            [compute setComputePipelineState:consume];
            [compute setBuffer:results offset:guard+8 atIndex:0];
            [compute setBuffer:consumers offset:outputOffset atIndex:1];
            [compute dispatchThreadgroups:MTLSizeMake(queries*2,1,1) threadsPerThreadgroup:MTLSizeMake(1,1,1)];
            [compute endEncoding];return true;
        };
        if(!encodeConsumer(commands,guard))return 1;
        auto next=borrowed?[queue commandBufferWithUnretainedReferences]:[queue commandBuffer];
        if(!next || !encodeConsumer(next,guard+queries*8))return 1;
        [commands commit];[next commit];[next waitUntilCompleted];
        if(commands.status!=MTLCommandBufferStatusCompleted || next.status!=MTLCommandBufferStatusCompleted){fprintf(stderr,"Visibility execution: %s / %s\n",commands.error.localizedDescription.UTF8String,next.error.localizedDescription.UTF8String);return 1;}
        printf("METAL_VISIBILITY_RETIRED samples=%u borrowed=%u aspects=%u\n",samples,borrowed,aspects);fflush(stdout);
        const auto *inputWords=reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(results.contents)+guard+8);
        const auto *consumed=reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(consumers.contents)+guard);
        for(unsigned bank=0;bank<2;++bank)for(unsigned i=0;i<queries*2;++i) {
            const auto expected=inputWords[i]^(0x51700000u+i*0x010101u);
            if(consumed[bank*queries*2+i]!=expected){fprintf(stderr,"Visibility GPU consumer mismatch samples=%u borrowed=%u bank=%u word=%u actual=%x expected=%x\n",samples,borrowed,bank,i,consumed[bank*queries*2+i],expected);return 1;}
        }
        const auto *c=static_cast<const uint8_t *>(consumers.contents);
        for(NSUInteger i=0;i<consumers.length;++i)if((i<guard || i>=guard+queries*16) && c[i]!=0xa5)return 1;
        auto values=reinterpret_cast<const uint64_t *>(static_cast<const uint8_t *>(results.contents)+guard+8);
        const uint64_t area=width*height*samples;
        const uint64_t expected[]={area,aspects<2?0:area,area*2,1,aspects<2?uint64_t(0):uint64_t(1),0,aspects==0?0:area,area};
        bool matched=true;
        printf("METAL_VISIBILITY_CASE samples=%u borrowed=%u aspects=%u values=",samples,borrowed,aspects);
        for(unsigned i=0;i<queries;++i)printf("%s%llu",i?",":"",(unsigned long long)values[i]);
        printf(" expected_area=%llu\n",(unsigned long long)area);
        for(unsigned query=0;query<queries;++query) {
            const bool match=query==3 || (query==4 && aspects==2)?bool(values[query])==bool(expected[query]):values[query]==expected[query];
            if(!match){matched=false;fprintf(stderr,"Visibility mismatch samples=%u borrowed=%u aspects=%u query=%u actual=%llu expected=%llu\n",samples,borrowed,aspects,query,(unsigned long long)values[query],(unsigned long long)expected[query]);}
        }
        const auto *r=static_cast<const uint8_t *>(results.contents),*p=static_cast<const uint8_t *>(pixels.contents);
        for(NSUInteger i=0;i<results.length;++i)if((i<guard+8 || i>=guard+8+queries*8) && r[i]!=0xa5)return 1;
        for(NSUInteger i=0;i<pixels.length;++i) {
            const bool active=i>=guard && i<guard+pitch*height && (i-guard)%pitch<width*4;
            const uint8_t expected=!active?0xa5:((i-guard)%4==0 || (i-guard)%4==3?255:0);
            if(p[i]!=expected)return 1;
        }
        (void)liveResources;
        ++cases;if(!matched)++failedCases;
    }}
    if(failedCases){fprintf(stderr,"METAL_VISIBILITY_FAILED cases=%u failed_cases=%u guards=pass gpu_consumers=pass\n",cases,failedCases);return 1;}
    printf("METAL_VISIBILITY cases=%u width=%u height=%u pitch=%u queries_per_case=%u multi_draw=pass no_draw=pass disabled=pass result_color_guards=pass gpu_consumers=same-and-next-command-buffer consumer_guards=pass\n",cases,width,height,pitch,queries);
    return 0;
}
