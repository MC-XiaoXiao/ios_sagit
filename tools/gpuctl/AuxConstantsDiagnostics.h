// SPDX-License-Identifier: MIT
// Included after metalctl's completion and GMEM diagnostic helpers.
@protocol QcomAuxiliaryConstantDiagnostics
- (NSDictionary *)qcomComputeAuxiliaryConstantStatistics;
- (NSDictionary *)qcomGraphicsAuxiliaryConstantStatistics;
@end
static uint32_t auxiliaryValue(uint32_t i) {return (i*1664525u+1013904223u)^(i*i*17u);}
static NSString *auxiliaryTable(unsigned count,NSString *name) {
    NSMutableString *s=[NSMutableString stringWithFormat:@"const uint %@[%u]={",name,count];
    for(unsigned i=0;i<count;++i)[s appendFormat:@"%s%uu",i?",":"",auxiliaryValue(i)];
    [s appendString:@"};"];return s;
}
static int auxiliaryGraphicsConstants(id<MTLDevice> device) {
    NSError *error=nil;
    NSMutableString *source=[NSMutableString stringWithString:@"#include <metal_stdlib>\nusing namespace metal;\n"];
    [source appendString:@"vertex float4 private_vertex(uint i [[vertex_id]],constant uint &seed [[buffer(0)]]) {"];
    [source appendString:auxiliaryTable(64,@"values")];
    [source appendString:@"uint k=(i*37u+seed)&63u;uint expected=(k*1664525u+1013904223u)^(k*k*17u);float x=i==1?3.0:-1.0;float y=i==2?3.0:-1.0;if(values[k]!=expected){x=100.0;}return float4(x,y,0.0,1.0);}"];
    [source appendString:@"fragment float4 private_fragment(float4 p [[position]],constant uint &seed [[buffer(0)]]) {"];
    [source appendString:auxiliaryTable(512,@"values")];
    [source appendString:@"uint k=(uint(p.x)*17u+uint(p.y)*19u+seed)&511u;uint v=values[k]+values[(k+93u)&511u];return float4(float(v&255u)/255.0,float((v>>8)&255u)/255.0,float((v>>16)&255u)/255.0,1.0);}"];
    auto library=[device newLibraryWithSource:source options:nil error:&error];
    auto descriptor=[MTLRenderPipelineDescriptor new];descriptor.vertexFunction=[library newFunctionWithName:@"private_vertex"];
    descriptor.fragmentFunction=[library newFunctionWithName:@"private_fragment"];descriptor.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;
    auto pipeline=library?[device newRenderPipelineStateWithDescriptor:descriptor error:&error]:nil;
    if(!pipeline || ![pipeline respondsToSelector:@selector(qcomGraphicsAuxiliaryConstantStatistics)]) {
        fprintf(stderr,"Graphics auxiliary constants memory setup: %s\n",error.localizedDescription.UTF8String);return 1;
    }
    auto stats=[(id<QcomAuxiliaryConstantDiagnostics>)pipeline qcomGraphicsAuxiliaryConstantStatistics];
    if([stats[@"vertex_bytes"] unsignedIntValue]!=1024 || ![stats[@"vertex_ranges"] unsignedIntValue] ||
        [stats[@"fragment_bytes"] unsignedIntValue]!=8192 || ![stats[@"fragment_pointers"] unsignedIntValue])return 1;
    MTLRenderPipelineDescriptor *multisampleDescriptor=[descriptor copy];multisampleDescriptor.rasterSampleCount=4;
    auto multisamplePipeline=[device newRenderPipelineStateWithDescriptor:multisampleDescriptor error:&error];
    if(!multisamplePipeline)return 1;
    auto multisampleStats=[(id<QcomAuxiliaryConstantDiagnostics>)multisamplePipeline qcomGraphicsAuxiliaryConstantStatistics];
    if([multisampleStats[@"fragment_bytes"] unsignedIntValue]!=8192 || ![multisampleStats[@"fragment_pointers"] unsignedIntValue])return 1;
    constexpr unsigned width=64,height=64,pitch=256,rounds=12;const unsigned guard=getpagesize(),bytes=pitch*height+guard*2;
    auto backing=[device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:width height:height mipmapped:NO];
    td.storageMode=MTLStorageModeShared;td.usage=MTLTextureUsageRenderTarget;
    auto target=[backing newTextureWithDescriptor:td offset:guard bytesPerRow:pitch];auto queue=[device newCommandQueue];
    MTLTextureDescriptor *msaaDescriptor=[td copy];msaaDescriptor.textureType=MTLTextureType2DMultisample;
    msaaDescriptor.sampleCount=4;msaaDescriptor.storageMode=MTLStorageModePrivate;
    auto multisampleTarget=[device newTextureWithDescriptor:msaaDescriptor];
    if(!backing.contents || !target || !multisampleTarget || !queue || ![device respondsToSelector:@selector(qcomSetGMEMEnabled:)])return 1;
    auto control=(id<QcomBatchGMEMControl>)device;
    struct Restore {id<QcomBatchGMEMControl> control;~Restore(){[control qcomSetGMEMAutomatic];}} restore{control};
    unsigned gmemPasses=0;
    for(unsigned round=0;round<rounds;++round) {@autoreleasepool {
        const bool gmem=round>=4 && round<8,multisample=round>=8;if(![control qcomSetGMEMEnabled:gmem])return 1;
        const auto before=[control qcomGMEMPasses];memset(backing.contents,0xa5,bytes);
        const uint32_t seed=0x63970000u+round*0x137u;
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];pass.colorAttachments[0].texture=multisample?multisampleTarget:target;
        pass.colorAttachments[0].loadAction=MTLLoadActionClear;
        pass.colorAttachments[0].storeAction=multisample?MTLStoreActionMultisampleResolve:MTLStoreActionStore;
        if(multisample)pass.colorAttachments[0].resolveTexture=target;
        pass.colorAttachments[0].clearColor=MTLClearColorMake(0,0,0,1);
        auto commands=[queue commandBuffer];auto encoder=[commands renderCommandEncoderWithDescriptor:pass];if(!encoder)return 1;
        [encoder setRenderPipelineState:multisample?multisamplePipeline:pipeline];[encoder setVertexBytes:&seed length:4 atIndex:0];[encoder setFragmentBytes:&seed length:4 atIndex:0];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];[encoder endEncoding];
        if(!completed(commands))return 1;
        const auto after=[control qcomGMEMPasses];if(after-before!=(gmem?1u:0u))return 1;if(gmem)++gmemPasses;
        const auto *data=static_cast<const uint8_t *>(backing.contents);
        for(unsigned at=0;at<bytes;++at) {
            unsigned expected=0xa5;
            if(at>=guard && at<guard+pitch*height) {
                const uint32_t pixel=(at-guard)/4,x=pixel%width,y=pixel/width,k=(x*17u+y*19u+seed)&511u;
                const uint32_t v=auxiliaryValue(k)+auxiliaryValue((k+93u)&511u);
                const auto channel=(at-guard)%4;expected=channel==3?255:(v>>(channel*8))&255;
                if(abs(int(data[at])-int(expected))<=1)continue;
            } else if(data[at]==expected)continue;
            fprintf(stderr,"Graphics auxiliary constants mismatch round=%u byte=%u actual=%u expected=%u\n",round,at,data[at],expected);return 1;
        }
    }}
    printf("METAL_GRAPHICS_AUX_CONSTANTS rounds=%u checked_pixels=%u vertex_data=1024 fragment_data=8192 bypass_rounds=4 gmem_rounds=%u msaa4_rounds=4 promoted_and_memory=pass full_guards=pass\n",rounds,rounds*width*height,gmemPasses);return 0;
}

static int auxiliaryComputeConstants(id<MTLDevice> device) {
    NSError *error=nil;NSMutableString *source=[NSMutableString stringWithString:@"#include <metal_stdlib>\nusing namespace metal;\n"];
    const unsigned counts[]={16,64,128,512};
    for(unsigned count:counts) {
        [source appendFormat:@"kernel void table_%u(device uint *o [[buffer(0)]],constant uint &seed [[buffer(1)]],uint i [[thread_position_in_grid]]) {",count];
        [source appendString:auxiliaryTable(count,@"values")];
        [source appendFormat:@"uint k=(i*17u+seed)&%uu;o[i]=values[k]+values[(k+93u)&%uu];}\n",count-1,count-1];
    }
    auto library=[device newLibraryWithSource:source options:nil error:&error];
    id<MTLComputePipelineState> pipelines[4];id<MTLBuffer> outputs[4];
    constexpr unsigned words=4096,rounds=8;const unsigned guard=getpagesize(),bytes=words*4+guard*2;
    for(unsigned n=0;n<4;++n) {
        auto function=library?[library newFunctionWithName:[NSString stringWithFormat:@"table_%u",counts[n]]]:nil;
        pipelines[n]=function?[device newComputePipelineStateWithFunction:function error:&error]:nil;
        outputs[n]=[device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
        auto pipeline=pipelines[n];
        if(!pipeline || !outputs[n].contents || ![pipeline respondsToSelector:@selector(qcomComputeAuxiliaryConstantStatistics)]) {
            fprintf(stderr,"Auxiliary constants setup: %s\n",error.localizedDescription.UTF8String);return 1;
        }
        auto stats=[(id<QcomAuxiliaryConstantDiagnostics>)pipeline qcomComputeAuxiliaryConstantStatistics];
        if([stats[@"bytes"] unsignedIntValue]!=counts[n]*16 ||
            (n<2?![stats[@"ranges"] unsignedIntValue]:![stats[@"pointers"] unsignedIntValue]))return 1;
    }
    auto queue=[device newCommandQueue];if(!queue)return 1;
    for(unsigned round=0;round<rounds;++round) {@autoreleasepool {
        auto commands=[queue commandBuffer];if(!commands)return 1;
        for(unsigned n=0;n<4;++n) {
            memset(outputs[n].contents,0xa5,bytes);const uint32_t seed=0x71890000u+round*0x137u+n;
            auto encoder=[commands computeCommandEncoder];if(!encoder)return 1;
            [encoder setComputePipelineState:pipelines[n]];[encoder setBuffer:outputs[n] offset:guard atIndex:0];
            [encoder setBytes:&seed length:sizeof(seed) atIndex:1];
            [encoder dispatchThreads:MTLSizeMake(words,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];[encoder endEncoding];
        }
        if(!completed(commands))return 1;
        for(unsigned n=0;n<4;++n) {
            const auto *data=static_cast<const uint32_t *>(outputs[n].contents);const uint32_t seed=0x71890000u+round*0x137u+n;
            for(unsigned at=0;at<bytes/4;++at) {
                uint32_t expected=0xa5a5a5a5u;
                if(at>=guard/4 && at<guard/4+words) {
                    const uint32_t k=((at-guard/4)*17u+seed)&(counts[n]-1);
                    expected=auxiliaryValue(k)+auxiliaryValue((k+93u)&(counts[n]-1));
                }
                if(data[at]!=expected){fprintf(stderr,"Auxiliary constants mismatch round=%u table=%u word=%u actual=%x expected=%x\n",round,counts[n],at,data[at],expected);return 1;}
            }
        }
    }}
    NSMutableString *tooLarge=[NSMutableString stringWithString:@"#include <metal_stdlib>\nusing namespace metal;kernel void too_large(device uint *o [[buffer(0)]],uint i [[thread_position_in_grid]]){"];
    [tooLarge appendString:auxiliaryTable(513,@"values")];[tooLarge appendString:@"o[i]=values[i%513u];}"];
    if([device newLibraryWithSource:tooLarge options:nil error:&error] || !error)return 1;
    printf("METAL_COMPUTE_AUX_CONSTANTS rounds=%u checked_payload_words=%u table_bytes=256,1024,2048,8192 promoted_and_memory=pass full_guards=pass oversized_rejected=1\n",rounds,rounds*4*words);
    return 0;
}
static int auxiliaryConstants(id<MTLDevice> device) {
    if(auxiliaryComputeConstants(device))return 1;
    return auxiliaryGraphicsConstants(device);
}
