// SPDX-License-Identifier: BSD-2-Clause
#pragma once
@protocol QcomDepth16Diagnostic
- (BOOL)qcomSetDepth16Enabled:(BOOL)enabled;
@end

// Logical pixel expectations do not use the driver's physical address layout.
static int depth16Storage(id<MTLDevice> device) {
    if(![(id)device respondsToSelector:@selector(qcomSetDepth16Enabled:)] ||
        ![(id<QcomDepth16Diagnostic>)device qcomSetDepth16Enabled:YES])return 1;
    struct Restore {id<MTLDevice> owner;~Restore(){[(id<QcomDepth16Diagnostic>)owner qcomSetDepth16Enabled:NO];}} restore{device};
    constexpr unsigned width=33,height=17;
    const NSUInteger guard=getpagesize();NSError *error=nil;
    NSString *source=@R"MSL(
#include <metal_stdlib>
using namespace metal;
vertex float4 d16_vertex(uint i [[vertex_id]]) {return float4(i==1u?3.0:-1.0,i==2u?3.0:-1.0,0.0,1.0);}
struct Result {float4 color [[color(0)]];float depth [[depth(any)]];uint coverage [[sample_mask]];};
fragment Result d16_fragment(float4 pixel [[position]],constant uint4 &c [[buffer(0)]]) {
    Result out;out.color=float4(1.0,0.0,0.0,1.0);
    out.depth=float(1000u+uint(pixel.x)*5u+uint(pixel.y)*31u+c.x*4000u)/65535.0;
    out.coverage=c.y;return out;
}
kernel void d16_read(depth2d<float,access::read> plane [[texture(0)]],device float *out [[buffer(0)]],
    constant uint4 &c [[buffer(1)]],uint i [[thread_position_in_grid]]) {
    if(i<c.x*c.y)out[i]=plane.read(uint2(i%c.x,i/c.x));
}
kernel void d16_read_ms(depth2d_ms<float> plane [[texture(0)]],device float *out [[buffer(0)]],
    constant uint4 &c [[buffer(1)]],uint i [[thread_position_in_grid]]) {
    if(i<c.x*c.y*c.z){uint pixel=i/c.z;out[i]=plane.read(uint2(pixel%c.x,pixel/c.x),i%c.z);}
}
)MSL";
    auto library=[device newLibraryWithSource:source options:nil error:&error];auto queue=[device newCommandQueue];
    id<MTLComputePipelineState> read[2]={};
    for(unsigned i=0;i<2;++i)read[i]=[device newComputePipelineStateWithFunction:[library newFunctionWithName:i?@"d16_read_ms":@"d16_read"] error:&error];
    if(!library || !queue || !read[0] || !read[1]){fprintf(stderr,"D16 shader setup: %s\n",error.localizedDescription.UTF8String);return 1;}
    unsigned cases=0;uint64_t compared=0,guardBytes=0;
    auto sampleCheck=[&](id<MTLTexture> texture,auto expected)->bool {
        unsigned w=unsigned(texture.width),h=unsigned(texture.height),samples=unsigned(texture.sampleCount);
        const NSUInteger payload=NSUInteger(w)*h*samples*4;
        auto output=[device newBufferWithLength:guard*2+payload options:MTLResourceStorageModeShared];
        if(!output.contents)return false;memset(output.contents,0xa5,output.length);
        uint32_t c[]={w,h,samples,0};auto cb=[queue commandBuffer];auto e=[cb computeCommandEncoder];if(!e)return false;
        [e setComputePipelineState:read[samples>1]];[e setTexture:texture atIndex:0];[e setBuffer:output offset:guard atIndex:0];[e setBytes:c length:sizeof(c) atIndex:1];
        [e dispatchThreadgroups:MTLSize{(NSUInteger(w)*h*samples+63)/64,1,1} threadsPerThreadgroup:MTLSize{64,1,1}];[e endEncoding];
        if(!completed(cb))return false;const auto *bytes=static_cast<const uint8_t *>(output.contents);
        for(NSUInteger i=0;i<output.length;++i)if((i<guard || i>=guard+payload) && bytes[i]!=0xa5)return false;
        auto *values=reinterpret_cast<const float *>(bytes+guard);
        for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x)for(unsigned s=0;s<samples;++s) {
            const float want=float(expected(x,y,s))/65535.0f,actual=values[(y*w+x)*samples+s];
            if(!std::isfinite(actual) || std::abs(actual-want)>0.000001f){fprintf(stderr,"D16 TP x=%u y=%u sample=%u actual=%g expected=%g\n",x,y,s,actual,want);return false;}
            ++compared;
        }
        guardBytes+=2*guard;return true;
    };
    auto rawCheck=[&](id<MTLTexture> texture,auto expected)->bool {
        const NSUInteger w=texture.width,h=texture.height,pitch=w*2+3,start=guard+1;
        auto output=[device newBufferWithLength:(2*guard+1+pitch*h+3)&~NSUInteger(3) options:MTLResourceStorageModeShared];
        if(!output.contents)return false;memset(output.contents,0xa5,output.length);
        auto cb=[queue commandBuffer];auto b=[cb blitCommandEncoder];if(!b)return false;
        [b copyFromTexture:texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOrigin{0,0,0} sourceSize:MTLSize{w,h,1}
            toBuffer:output destinationOffset:start destinationBytesPerRow:pitch destinationBytesPerImage:pitch*h];[b endEncoding];if(!completed(cb))return false;
        const auto *bytes=static_cast<const uint8_t *>(output.contents);
        for(NSUInteger i=0;i<output.length;++i) {
            bool active=i>=start && i<start+pitch*h && (i-start)%pitch<w*2;uint8_t want=0xa5;
            if(active)want=uint8_t(expected(unsigned((i-start)%pitch/2),unsigned((i-start)/pitch))>>(((i-start)%pitch%2)*8));
            if(bytes[i]!=want){fprintf(stderr,"D16 raw byte=%lu actual=%x expected=%x\n",(unsigned long)i,bytes[i],want);return false;}
        }
        guardBytes+=output.length-w*h*2;return true;
    };
    auto descriptor=[](unsigned w,unsigned h,unsigned samples)->MTLTextureDescriptor * {
        auto d=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth16Unorm width:w height:h mipmapped:NO];
        d.storageMode=MTLStorageModePrivate;d.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead|MTLTextureUsagePixelFormatView;
        d.sampleCount=samples;if(samples>1)d.textureType=MTLTextureType2DMultisample;return d;
    };
    for(unsigned samples:{1u,2u,4u})for(unsigned clear:{0u,32768u,65535u}) {@autoreleasepool {
        auto texture=[device newTextureWithDescriptor:descriptor(width,height,samples)];if(!texture)return 1;
        auto p=[MTLRenderPassDescriptor renderPassDescriptor];p.depthAttachment.texture=texture;p.depthAttachment.loadAction=MTLLoadActionClear;
        p.depthAttachment.storeAction=MTLStoreActionStore;p.depthAttachment.clearDepth=clear==32768?0.5:double(clear)/65535.0;
        auto cb=[queue commandBuffer];auto e=[cb renderCommandEncoderWithDescriptor:p];if(!e)return 1;[e endEncoding];if(!completed(cb))return 1;
        if(!sampleCheck(texture,[=](unsigned,unsigned,unsigned){return clear;}))return 1;
        if(samples==1 && !rawCheck(texture,[=](unsigned,unsigned){return clear;}))return 1;
        printf("METAL_DEPTH16 case=clear samples=%u value=%u result=pass\n",samples,clear);++cases;
    }}
    for(unsigned samples:{1u,2u,4u}) {@autoreleasepool {
        auto z=[device newTextureWithDescriptor:descriptor(width,height,samples)];
        auto cd=descriptor(width,height,samples);cd.pixelFormat=MTLPixelFormatRGBA8Unorm;cd.usage=MTLTextureUsageRenderTarget;
        auto color=[device newTextureWithDescriptor:cd];auto pd=[MTLRenderPipelineDescriptor new];pd.vertexFunction=[library newFunctionWithName:@"d16_vertex"];
        pd.fragmentFunction=[library newFunctionWithName:@"d16_fragment"];pd.depthAttachmentPixelFormat=MTLPixelFormatDepth16Unorm;
        pd.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;pd.rasterSampleCount=samples;
        auto pipeline=[device newRenderPipelineStateWithDescriptor:pd error:&error];
        auto sd=[MTLDepthStencilDescriptor new];sd.depthCompareFunction=MTLCompareFunctionAlways;sd.depthWriteEnabled=YES;auto state=[device newDepthStencilStateWithDescriptor:sd];
        if(!z || !color || !pipeline || !state)return 1;
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];pass.depthAttachment.texture=z;pass.depthAttachment.loadAction=MTLLoadActionClear;
        pass.depthAttachment.storeAction=MTLStoreActionStore;pass.depthAttachment.clearDepth=1;
        pass.colorAttachments[0].texture=color;pass.colorAttachments[0].loadAction=MTLLoadActionDontCare;pass.colorAttachments[0].storeAction=MTLStoreActionDontCare;
        auto cb=[queue commandBuffer];auto e=[cb renderCommandEncoderWithDescriptor:pass];if(!e)return 1;
        [e setRenderPipelineState:pipeline];[e setDepthStencilState:state];
        for(unsigned s=0;s<samples;++s){uint32_t c[]={s,1u<<s,0,0};[e setFragmentBytes:c length:sizeof(c) atIndex:0];[e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];}
        [e endEncoding];if(!completed(cb))return 1;
        auto value=[](unsigned x,unsigned y,unsigned sample){return 1000u+x*5u+y*31u+sample*4000u;};
        if(!sampleCheck(z,value))return 1;if(samples==1 && !rawCheck(z,[&](unsigned x,unsigned y){return value(x,y,0);}))return 1;
        ++cases;printf("METAL_DEPTH16 case=raster samples=%u result=pass\n",samples);
        if(samples>1)for(unsigned filter=0;filter<3;++filter) {
            auto result=[device newTextureWithDescriptor:descriptor(width,height,1)];if(!result)return 1;
            auto rp=[MTLRenderPassDescriptor renderPassDescriptor];rp.depthAttachment.texture=z;rp.depthAttachment.loadAction=MTLLoadActionLoad;
            rp.depthAttachment.storeAction=MTLStoreActionStoreAndMultisampleResolve;rp.depthAttachment.resolveTexture=result;
            rp.depthAttachment.depthResolveFilter=MTLMultisampleDepthResolveFilter(filter);
            auto resolve=[queue commandBuffer];auto re=[resolve renderCommandEncoderWithDescriptor:rp];if(!re)return 1;[re endEncoding];if(!completed(resolve))return 1;
            auto want=[&](unsigned x,unsigned y){return value(x,y,filter==2?samples-1:0);};
            if(!rawCheck(result,want) || !sampleCheck(result,[&](unsigned x,unsigned y,unsigned){return want(x,y);}))return 1;
            printf("METAL_DEPTH16 case=resolve samples=%u filter=%u result=pass\n",samples,filter);++cases;
        }
    }}
    auto md=descriptor(65,33,1);md.textureType=MTLTextureType2DArray;md.arrayLength=2;md.mipmapLevelCount=3;
    auto owner=[device newTextureWithDescriptor:md];if(!owner)return 1;
    for(unsigned layer=0;layer<2;++layer)for(unsigned level=0;level<3;++level) {@autoreleasepool {
        auto view=[owner newTextureViewWithPixelFormat:MTLPixelFormatDepth16Unorm textureType:MTLTextureType2D levels:NSMakeRange(level,1) slices:NSMakeRange(layer,1)];
        if(!view)return 1;const NSUInteger w=view.width,h=view.height,pitch=w*2+3,start=guard+1;
        auto upload=[device newBufferWithLength:(start+pitch*h+guard+3)&~NSUInteger(3) options:MTLResourceStorageModeShared];
        if(!upload.contents)return 1;memset(upload.contents,0xa5,upload.length);auto *bytes=static_cast<uint8_t *>(upload.contents);
        auto want=[=](unsigned x,unsigned y){return (x*317+y*57+layer*17003+level*5003)&65535;};
        for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x){auto n=want(x,y);bytes[start+y*pitch+x*2]=uint8_t(n);bytes[start+y*pitch+x*2+1]=uint8_t(n>>8);}
        auto cb=[queue commandBuffer];auto b=[cb blitCommandEncoder];if(!b)return 1;
        [b copyFromBuffer:upload sourceOffset:start sourceBytesPerRow:pitch sourceBytesPerImage:pitch*h sourceSize:MTLSize{w,h,1}
            toTexture:view destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOrigin{0,0,0}];[b endEncoding];if(!completed(cb))return 1;
        if(!rawCheck(view,want) || !sampleCheck(view,[&](unsigned x,unsigned y,unsigned){return want(x,y);}))return 1;
        printf("METAL_DEPTH16 case=upload-view layer=%u level=%u result=pass\n",layer,level);++cases;
    }}
    printf("METAL_DEPTH16_DONE cases=%u sampled_values=%llu guard_bytes=%llu result=pass lrz_enabled=0\n",cases,(unsigned long long)compared,(unsigned long long)guardBytes);return 0;
}
