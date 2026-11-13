// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <vector>
#include <algorithm>

@protocol QcomColorTilingDiagnostic
- (BOOL)qcomSetColorTilingEnabled:(BOOL)enabled;
@end

// Expected bytes are logical pixels. No driver layout/address helper is used.
static int colorTilingStorage(id<MTLDevice> device) {
    if(![(id)device respondsToSelector:@selector(qcomSetColorTilingEnabled:)] ||
        ![(id<QcomColorTilingDiagnostic>)device qcomSetColorTilingEnabled:YES])return 1;
    struct Restore {id<MTLDevice> owner;~Restore(){[(id<QcomColorTilingDiagnostic>)owner qcomSetColorTilingEnabled:NO];}} restore{device};
    NSError *error=nil;const NSUInteger guard=getpagesize();
    auto queue=[device newCommandQueue];if(!queue)return 1;
    unsigned rawCases=0,computeCases=0,rasterCases=0,mipCases=0,policyCases=0;
    uint64_t compared=0,guardBytes=0;
    auto descriptor=[](MTLPixelFormat format,NSUInteger w,NSUInteger h,NSUInteger levels) {
        auto d=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:w height:h mipmapped:NO];
        d.storageMode=MTLStorageModePrivate;d.mipmapLevelCount=levels;d.allowGPUOptimizedContents=YES;
        d.usage=MTLTextureUsageShaderRead|MTLTextureUsagePixelFormatView;return d;
    };
    auto transfer=[&](id<MTLTexture> texture,NSUInteger slice,NSUInteger level,unsigned cpp,
        const std::vector<uint8_t> &expected,bool upload)->bool {
        const NSUInteger w=std::max(NSUInteger(1),texture.width>>level),h=std::max(NSUInteger(1),texture.height>>level);
        if(expected.size()!=w*h*cpp)return false;
        const NSUInteger pitch=w*cpp+3,start=guard+1,length=(start+pitch*h+guard+3)&~NSUInteger(3);
        auto buffer=[device newBufferWithLength:length options:MTLResourceStorageModeShared];
        if(!buffer.contents)return false;memset(buffer.contents,0xa5,length);auto *bytes=static_cast<uint8_t *>(buffer.contents);
        if(upload)for(NSUInteger y=0;y<h;++y)memcpy(bytes+start+y*pitch,expected.data()+y*w*cpp,w*cpp);
        auto cb=[queue commandBuffer];auto b=[cb blitCommandEncoder];if(!b)return false;
        if(upload)[b copyFromBuffer:buffer sourceOffset:start sourceBytesPerRow:pitch sourceBytesPerImage:pitch*h sourceSize:MTLSize{w,h,1}
            toTexture:texture destinationSlice:slice destinationLevel:level destinationOrigin:MTLOrigin{0,0,0}];
        else [b copyFromTexture:texture sourceSlice:slice sourceLevel:level sourceOrigin:MTLOrigin{0,0,0} sourceSize:MTLSize{w,h,1}
            toBuffer:buffer destinationOffset:start destinationBytesPerRow:pitch destinationBytesPerImage:pitch*h];
        [b endEncoding];if(!completed(cb))return false;
        for(NSUInteger i=0;i<length;++i) {
            bool active=i>=start && i<start+pitch*h && (i-start)%pitch<w*cpp;
            uint8_t want=active?expected[((i-start)/pitch)*w*cpp+(i-start)%pitch]:0xa5;
            if(bytes[i]!=want){fprintf(stderr,"COLOR_TILING bytes upload=%u fmt=%lu slice=%lu mip=%lu byte=%lu actual=%u expected=%u\n",
                upload,(unsigned long)texture.pixelFormat,(unsigned long)slice,(unsigned long)level,(unsigned long)i,bytes[i],want);return false;}
        }
        compared+=expected.size();guardBytes+=length-expected.size();return true;
    };
    struct Format {MTLPixelFormat value;unsigned cpp;};
    const Format formats[]={{MTLPixelFormatR8Unorm,1},{MTLPixelFormatA8Unorm,1},{MTLPixelFormatRG8Unorm,2},
        {MTLPixelFormatRGBA8Unorm,4},{MTLPixelFormatRGBA8Unorm_sRGB,4},{MTLPixelFormatBGRA8Unorm,4},
        {MTLPixelFormatBGRA8Unorm_sRGB,4},{MTLPixelFormatRGBA16Float,8},{MTLPixelFormatRGBA16Unorm,8},{MTLPixelFormatR32Uint,4}};
    // Upload every sibling before checking any sibling. Later writes must not
    // corrupt a previous mip, cube face, array layer or rebased view.
    for(unsigned family=0;family<13;++family) {@autoreleasepool {
        const auto f=formats[family<10?family:(family==10?3:family==11?2:0)];
        const NSUInteger w=family==11?33:family==12?17:65,h=family>=11?w:33,levels=family==11?6:family==12?5:7;
        auto d=descriptor(f.value,w,h,levels);NSUInteger slices=1;
        if(family==10){d.textureType=MTLTextureType2DArray;d.arrayLength=2;slices=2;}
        if(family==11){d.textureType=MTLTextureTypeCube;slices=6;}
        if(family==12){d.textureType=MTLTextureTypeCubeArray;d.arrayLength=2;slices=12;}
        auto texture=[device newTextureWithDescriptor:d];
        if(!texture || !texture.allowGPUOptimizedContents)return 1;
        auto pixels=[=](NSUInteger slice,NSUInteger level) {
            NSUInteger xw=std::max(NSUInteger(1),w>>level),yh=std::max(NSUInteger(1),h>>level);std::vector<uint8_t> bytes(xw*yh*f.cpp);
            for(NSUInteger y=0;y<yh;++y)for(NSUInteger x=0;x<xw;++x)for(unsigned c=0;c<f.cpp;++c)
                bytes[(y*xw+x)*f.cpp+c]=uint8_t(x*17+y*31+level*47+slice*61+c*7+family*13);
            return bytes;
        };
        for(NSUInteger s=0;s<slices;++s)for(NSUInteger l=0;l<levels;++l)if(!transfer(texture,s,l,f.cpp,pixels(s,l),true))return 1;
        for(NSUInteger s=0;s<slices;++s)for(NSUInteger l=0;l<levels;++l) {
            auto want=pixels(s,l);auto view=[texture newTextureViewWithPixelFormat:f.value textureType:MTLTextureType2D levels:NSMakeRange(l,1) slices:NSMakeRange(s,1)];
            if(!view || !transfer(texture,s,l,f.cpp,want,false) || !transfer(view,0,0,f.cpp,want,false))return 1;
            ++rawCases;
        }
        printf("COLOR_TILING family=%u fmt=%lu subresources=%lu upload_views=pass\n",family,(unsigned long)f.value,(unsigned long)(slices*levels));
    }}
    NSString *source=@R"MSL(
#include <metal_stdlib>
using namespace metal;
kernel void color_partial(texture2d<float,access::read> src [[texture(0)]],texture2d<float,access::write> dst [[texture(1)]],
    constant uint4 &c [[buffer(0)]],uint i [[thread_position_in_grid]]) {
    if(i<c.x*c.y){uint2 p=uint2(i%c.x,i/c.x);if(p.x>2u && p.x+3u<c.x && p.y>1u && p.y+2u<c.y)dst.write(float4(1.0)-src.read(p),p);}
}
kernel void color_uint(texture2d<uint,access::read> src [[texture(0)]],texture2d<uint,access::write> dst [[texture(1)]],
    constant uint4 &c [[buffer(0)]],uint i [[thread_position_in_grid]]) {
    if(i<c.x*c.y){uint2 p=uint2(i%c.x,i/c.x);if(p.x>2u && p.x+3u<c.x && p.y>1u && p.y+2u<c.y)dst.write(src.read(p)^uint4(0x13579bdfu),p);}
}
vertex float4 color_vertex(uint i [[vertex_id]]) {return float4(i==1u?3.0:-1.0,i==2u?3.0:-1.0,0.0,1.0);}
fragment float4 color_fragment(float4 p [[position]],texture2d<float> src [[texture(0)]]) {return src.read(uint2(p.xy));}
)MSL";
    auto library=[device newLibraryWithSource:source options:nil error:&error];
    id<MTLComputePipelineState> compute[2]={};
    for(unsigned i=0;i<2;++i)compute[i]=[device newComputePipelineStateWithFunction:[library newFunctionWithName:i?@"color_uint":@"color_partial"] error:&error];
    if(!library || !compute[0] || !compute[1]){fprintf(stderr,"COLOR_TILING shaders: %s\n",error.localizedDescription.UTF8String);return 1;}
    for(unsigned family:{0u,2u,3u,5u,7u,9u}) {@autoreleasepool {
        auto f=formats[family];auto d=descriptor(f.value,65,33,7);d.usage|=MTLTextureUsageShaderWrite;
        auto owner=[device newTextureWithDescriptor:d];if(!owner || !owner.allowGPUOptimizedContents)return 1;
        std::vector<std::vector<uint8_t>> expected;
        for(unsigned l=0;l<7;++l) {
            unsigned w=std::max(1u,65u>>l),h=std::max(1u,33u>>l);std::vector<uint8_t> bytes(w*h*f.cpp);
            for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x)for(unsigned c=0;c<f.cpp;++c) {
                unsigned value=(x+y+l)&1u;
                bytes[(y*w+x)*f.cpp+c]=family==7?(c%2?uint8_t(value?0x3c:0):0):family==9?uint8_t((x*317u+y*57u+l*5003u)>>(c*8)):uint8_t(value?255:0);
            }
            if(!transfer(owner,0,l,f.cpp,bytes,true))return 1;expected.push_back(bytes);
        }
        auto src=[owner newTextureViewWithPixelFormat:f.value textureType:MTLTextureType2D levels:NSMakeRange(1,1) slices:NSMakeRange(0,1)];
        auto dst=[owner newTextureViewWithPixelFormat:f.value textureType:MTLTextureType2D levels:NSMakeRange(1,1) slices:NSMakeRange(0,1)];
        if(!src || !dst)return 1;uint32_t c[]={uint32_t(src.width),uint32_t(src.height),0,0};
        auto cb=[queue commandBuffer];auto e=[cb computeCommandEncoder];if(!e)return 1;
        [e setComputePipelineState:compute[family==9]];[e setTexture:src atIndex:0];[e setTexture:dst atIndex:1];[e setBytes:c length:sizeof(c) atIndex:0];
        [e dispatchThreadgroups:MTLSize{(NSUInteger(c[0])*c[1]+63)/64,1,1} threadsPerThreadgroup:MTLSize{64,1,1}];[e endEncoding];if(!completed(cb))return 1;
        for(unsigned y=2;y+2<c[1];++y)for(unsigned x=3;x+3<c[0];++x)for(unsigned b=0;b<f.cpp;++b) {
            auto &n=expected[1][(y*c[0]+x)*f.cpp+b];
            if(family==9)n^=uint8_t(0x13579bdfu>>(b*8));else if(family==7){if(b%2)n^=0x3c;}else n^=255;
        }
        for(unsigned l=0;l<7;++l)if(!transfer(owner,0,l,f.cpp,expected[l],false))return 1;
        ++computeCases;printf("COLOR_TILING compute_alias fmt=%lu partial_write=pass siblings=pass\n",(unsigned long)f.value);
    }}
    // TP fetch and RB store use independent tiled allocations; byte expectations
    // distinguish every channel and every pixel, with no normalized rounding.
    auto d=descriptor(MTLPixelFormatRGBA8Unorm,65,33,7);d.usage|=MTLTextureUsageRenderTarget;
    auto input=[device newTextureWithDescriptor:d],output=[device newTextureWithDescriptor:d];
    if(!input || !output || !input.allowGPUOptimizedContents || !output.allowGPUOptimizedContents)return 1;
    auto pd=[MTLRenderPipelineDescriptor new];pd.vertexFunction=[library newFunctionWithName:@"color_vertex"];
    pd.fragmentFunction=[library newFunctionWithName:@"color_fragment"];pd.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;
    auto pipeline=[device newRenderPipelineStateWithDescriptor:pd error:&error];if(!pipeline)return 1;
    for(unsigned l=0;l<7;++l) {
        unsigned w=std::max(1u,65u>>l),h=std::max(1u,33u>>l);std::vector<uint8_t> bytes(w*h*4);
        for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x)for(unsigned c=0;c<4;++c)bytes[(y*w+x)*4+c]=((x*3+y+c+l)&1)?255:0;
        if(!transfer(input,0,l,4,bytes,true))return 1;
        auto view=[input newTextureViewWithPixelFormat:d.pixelFormat textureType:MTLTextureType2D levels:NSMakeRange(l,1) slices:NSMakeRange(0,1)];if(!view)return 1;
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];auto a=pass.colorAttachments[0];a.texture=output;a.level=l;
        a.loadAction=MTLLoadActionClear;a.clearColor=MTLClearColorMake(0,1,0,1);a.storeAction=MTLStoreActionStore;
        auto cb=[queue commandBuffer];auto e=[cb renderCommandEncoderWithDescriptor:pass];if(!e)return 1;
        [e setRenderPipelineState:pipeline];[e setFragmentTexture:view atIndex:0];[e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];[e endEncoding];
        if(!completed(cb) || !transfer(output,0,l,4,bytes,false))return 1;++rasterCases;
    }
    // Constant color has exact expected box-filter mips, including linear tails.
    std::vector<uint8_t> white(65*33*4,255);if(!transfer(input,0,0,4,white,true))return 1;
    auto cb=[queue commandBuffer];auto b=[cb blitCommandEncoder];if(!b)return 1;[b generateMipmapsForTexture:input];[b endEncoding];if(!completed(cb))return 1;
    for(unsigned l=0;l<7;++l) {
        std::vector<uint8_t> bytes(std::max(1u,65u>>l)*std::max(1u,33u>>l)*4,255);
        if(!transfer(input,0,l,4,bytes,false))return 1;++mipCases;
    }
    // API opt-out, unsupported raw float2, shared backing and over-budget
    // subresources must keep their linear allocation policy.
    auto linear=[&](MTLTextureDescriptor *p)->bool {auto t=[device newTextureWithDescriptor:p];if(!t || t.allowGPUOptimizedContents)return false;++policyCases;return true;};
    auto p=descriptor(MTLPixelFormatRGBA8Unorm,65,33,1);p.allowGPUOptimizedContents=NO;if(!linear(p))return 1;
    p=descriptor(MTLPixelFormatRG32Float,65,33,1);if(!linear(p))return 1;
    p=descriptor(MTLPixelFormatRGBA8Unorm,65,33,1);p.storageMode=MTLStorageModeShared;if(!linear(p))return 1;
    p=descriptor(MTLPixelFormatRGBA8Unorm,65,33,7);p.textureType=MTLTextureType2DArray;p.arrayLength=10;if(!linear(p))return 1;
    printf("METAL_COLOR_TILING_DONE raw_subresources=%u compute_alias=%u raster=%u mip_levels=%u linear_policy=%u compared_bytes=%llu guard_bytes=%llu staging=linear_gpu result=pass\n",
        rawCases,computeCases,rasterCases,mipCases,policyCases,(unsigned long long)compared,(unsigned long long)guardBytes);return 0;
}
