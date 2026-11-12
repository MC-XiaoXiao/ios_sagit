// SPDX-License-Identifier: MIT
#pragma once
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
)MSL";
    auto library=[device newLibraryWithSource:source options:nil error:&error];auto queue=[device newCommandQueue];
    const float visible=0.25f,hidden=0.75f;
    auto front=[device newBufferWithBytes:&visible length:4 options:MTLResourceStorageModeShared];
    auto back=[device newBufferWithBytes:&hidden length:4 options:MTLResourceStorageModeShared];
    if(!library || !queue || !front || !back){fprintf(stderr,"Visibility setup: %s\n",error.localizedDescription.UTF8String);return 1;}
    constexpr unsigned width=32,height=32,pitch=width*4,queries=8;
    const unsigned guard=getpagesize();unsigned cases=0;
    for(unsigned samples:{1u,2u,4u})for(unsigned borrowed:{0u,1u}) {@autoreleasepool {
        if(![device supportsTextureSampleCount:samples])return 1;
        auto pd=[MTLRenderPipelineDescriptor new];pd.vertexFunction=[library newFunctionWithName:@"visibility_vertex"];
        pd.fragmentFunction=[library newFunctionWithName:@"visibility_fragment"];
        pd.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;pd.depthAttachmentPixelFormat=MTLPixelFormatDepth32Float;
        pd.stencilAttachmentPixelFormat=MTLPixelFormatStencil8;pd.rasterSampleCount=samples;
        auto pipeline=[device newRenderPipelineStateWithDescriptor:pd error:&error];
        auto depthState=[MTLDepthStencilDescriptor new];depthState.depthCompareFunction=MTLCompareFunctionLess;depthState.depthWriteEnabled=NO;
        auto passState=[device newDepthStencilStateWithDescriptor:depthState];
        depthState.frontFaceStencil=[MTLStencilDescriptor new];depthState.backFaceStencil=[MTLStencilDescriptor new];
        depthState.frontFaceStencil.stencilCompareFunction=depthState.backFaceStencil.stencilCompareFunction=MTLCompareFunctionNever;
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
        if(!pipeline || !passState || !rejectStencil || !target || !msaa || !depth || !stencil || !results.contents || !pixels.contents) {
            fprintf(stderr,"Visibility configuration samples=%u: %s\n",samples,error.localizedDescription.UTF8String);return 1;
        }
        memset(results.contents,0xa5,results.length);memset(pixels.contents,0xa5,pixels.length);
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];pass.visibilityResultBuffer=results;
        pass.colorAttachments[0].texture=msaa;pass.colorAttachments[0].loadAction=MTLLoadActionClear;
        pass.colorAttachments[0].clearColor=MTLClearColorMake(0,0,1,1);
        pass.colorAttachments[0].storeAction=samples>1?MTLStoreActionMultisampleResolve:MTLStoreActionStore;
        if(samples>1)pass.colorAttachments[0].resolveTexture=target;
        pass.depthAttachment.texture=depth;pass.depthAttachment.loadAction=MTLLoadActionClear;
        pass.depthAttachment.storeAction=MTLStoreActionDontCare;pass.depthAttachment.clearDepth=0.5;
        pass.stencilAttachment.texture=stencil;pass.stencilAttachment.loadAction=MTLLoadActionClear;
        pass.stencilAttachment.storeAction=MTLStoreActionDontCare;pass.stencilAttachment.clearStencil=0;
        auto commands=borrowed?[queue commandBufferWithUnretainedReferences]:[queue commandBuffer];
        auto encoder=[commands renderCommandEncoderWithDescriptor:pass];if(!encoder)return 1;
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
        [commands commit];[commands waitUntilCompleted];
        if(commands.status!=MTLCommandBufferStatusCompleted){fprintf(stderr,"Visibility execution: %s\n",commands.error.localizedDescription.UTF8String);return 1;}
        auto values=reinterpret_cast<const uint64_t *>(static_cast<const uint8_t *>(results.contents)+guard+8);
        const uint64_t area=width*height*samples;
        const uint64_t expected[]={area,0,area*2,1,0,0,0,area};
        for(unsigned query=0;query<queries;++query) {
            const bool match=query==3?values[query]!=0:values[query]==expected[query];
            if(!match){fprintf(stderr,"Visibility mismatch samples=%u borrowed=%u query=%u actual=%llu expected=%llu\n",samples,borrowed,query,(unsigned long long)values[query],(unsigned long long)expected[query]);return 1;}
        }
        const auto *r=static_cast<const uint8_t *>(results.contents),*p=static_cast<const uint8_t *>(pixels.contents);
        for(NSUInteger i=0;i<results.length;++i)if((i<guard+8 || i>=guard+8+queries*8) && r[i]!=0xa5)return 1;
        for(NSUInteger i=0;i<pixels.length;++i) {
            const uint8_t expected=i<guard || i>=guard+pitch*height?0xa5:((i-guard)%4==0 || (i-guard)%4==3?255:0);
            if(p[i]!=expected)return 1;
        }
        ++cases;
    }}
    printf("METAL_VISIBILITY cases=%u samples=1,2,4 queries_per_case=%u depth_stencil=pass multi_draw=pass no_draw=pass disabled=pass unretained_live=pass result_color_guards=pass\n",cases,queries);
    return 0;
}
