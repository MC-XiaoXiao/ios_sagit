// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "ETCGolden.h"
#include <vector>
#include <cmath>

static int etcTextures(id<MTLDevice> device) {
    // Sample into float buffers: signed EAC must retain negative values and
    // its 11-bit precision rather than being clamped by an RGBA8 target.
    NSString *source=@"#include <metal_stdlib>\nusing namespace metal;\n"
        "kernel void etc_sample(texture2d<float,access::sample> image [[texture(0)]], sampler s [[sampler(0)]], "
        "device float4 *out [[buffer(0)]], constant uint2 &size [[buffer(1)]], uint2 p [[thread_position_in_grid]]) {"
        "out[p.y*size.x+p.x]=image.sample(s,(float2(p)+0.5f)/float2(size));}\n";
    NSError *error=nil;auto library=[device newLibraryWithSource:source options:nil error:&error];
    auto function=[library newFunctionWithName:@"etc_sample"];
    auto pipeline=function?[device newComputePipelineStateWithFunction:function error:&error]:nil;
    auto queue=[device newCommandQueue];auto sd=[MTLSamplerDescriptor new];
    sd.minFilter=sd.magFilter=MTLSamplerMinMagFilterNearest;
    auto sampler=[device newSamplerStateWithDescriptor:sd];
    if(!pipeline || !queue || !sampler){fprintf(stderr,"ETC setup: %s\n",error.localizedDescription.UTF8String);return 1;}
    const MTLPixelFormat formats[]={MTLPixelFormatETC2_RGB8,MTLPixelFormatETC2_RGB8_sRGB,
        MTLPixelFormatETC2_RGB8A1,MTLPixelFormatETC2_RGB8A1_sRGB,MTLPixelFormatEAC_RGBA8,MTLPixelFormatEAC_RGBA8_sRGB,
        MTLPixelFormatEAC_R11Unorm,MTLPixelFormatEAC_R11Snorm,MTLPixelFormatEAC_RG11Unorm,MTLPixelFormatEAC_RG11Snorm};
    const unsigned codecs[]={0,0,1,1,2,2,3,4,5,6};
    const unsigned blockBytes[]={8,8,8,8,16,16,8,8,16,16};
    constexpr unsigned levels=4,layers=2,baseWidth=31,baseHeight=15;
    const unsigned guard=getpagesize(),outputBytes=guard*2+baseWidth*baseHeight*16;
    auto output=[device newBufferWithLength:outputBytes options:MTLResourceStorageModeShared];
    if(!output.contents)return 1;
    uint64_t checked=0,guardBytes=0;unsigned cases=0;
    for(unsigned f=0;f<10;++f) @autoreleasepool {
        const auto codec=codecs[f],cpp=blockBytes[f];const bool srgb=f<6 && (f&1),signedEAC=codec==4 || codec==6;
        auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:formats[f] width:baseWidth height:baseHeight mipmapped:YES];
        td.textureType=MTLTextureType2DArray;td.arrayLength=layers;td.mipmapLevelCount=levels;
        td.storageMode=MTLStorageModeShared;td.usage=MTLTextureUsageShaderRead|MTLTextureUsagePixelFormatView;
        auto texture=[device newTextureWithDescriptor:td];if(!texture){fprintf(stderr,"ETC texture refused format=%lu\n",(unsigned long)formats[f]);return 1;}
        for(unsigned layer=0;layer<layers;++layer)for(unsigned level=0;level<levels;++level) {
            const unsigned width=baseWidth>>level,height=baseHeight>>level,columns=(width+3)/4,rows=(height+3)/4,pitch=columns*cpp+16;
            std::vector<uint8_t> bytes(pitch*rows,0xa5),readback(bytes.size(),0x5a);
            for(unsigned y=0;y<rows;++y)for(unsigned x=0;x<columns;++x) {
                const auto &gold=ETCGold::blocks[codec][(y*columns+x+layer*11+level*7)%32];
                memcpy(bytes.data()+y*pitch+x*cpp,gold.bytes,cpp);
            }
            [texture replaceRegion:MTLRegionMake2D(0,0,width,height) mipmapLevel:level slice:layer
                withBytes:bytes.data() bytesPerRow:pitch bytesPerImage:bytes.size()];
            [texture getBytes:readback.data() bytesPerRow:pitch bytesPerImage:readback.size()
                fromRegion:MTLRegionMake2D(0,0,width,height) mipmapLevel:level slice:layer];
            for(size_t at=0;at<bytes.size();++at)if(readback[at]!=(at%pitch<columns*cpp?bytes[at]:0x5a)) {
                fprintf(stderr,"ETC block roundtrip mismatch format=%lu level=%u slice=%u byte=%lu\n",(unsigned long)formats[f],level,layer,(unsigned long)at);return 1;
            }
        }
        // Exercise the GPU block copy for one member of every sRGB pair and
        // both EAC component counts, including signed/unorm storage.
        if(f&1) {
            td.storageMode=MTLStorageModePrivate;auto copy=[device newTextureWithDescriptor:td];
            auto cb=[queue commandBuffer];auto blit=[cb blitCommandEncoder];if(!copy || !blit)return 1;
            for(unsigned layer=0;layer<layers;++layer)for(unsigned level=0;level<levels;++level)
                [blit copyFromTexture:texture sourceSlice:layer sourceLevel:level sourceOrigin:MTLOriginMake(0,0,0)
                    sourceSize:MTLSizeMake(baseWidth>>level,baseHeight>>level,1) toTexture:copy destinationSlice:layer
                    destinationLevel:level destinationOrigin:MTLOriginMake(0,0,0)];
            [blit endEncoding];if(!completed(cb) || cb.GPUStartTime<=0 || cb.GPUEndTime<=cb.GPUStartTime)return 1;texture=copy;
        }
        for(unsigned layer=0;layer<layers;++layer)for(unsigned level=0;level<levels;++level)for(unsigned swizzle=0;swizzle<2;++swizzle) @autoreleasepool {
            const unsigned width=baseWidth>>level,height=baseHeight>>level,columns=(width+3)/4;
            const auto channels=swizzle?MTLTextureSwizzleChannelsMake(MTLTextureSwizzleAlpha,MTLTextureSwizzleBlue,MTLTextureSwizzleGreen,MTLTextureSwizzleRed):
                MTLTextureSwizzleChannelsMake(MTLTextureSwizzleRed,MTLTextureSwizzleGreen,MTLTextureSwizzleBlue,MTLTextureSwizzleAlpha);
            // The second sample also verifies sRGB->linear view reinterpretation.
            const auto viewFormat=srgb && swizzle?formats[f-1]:formats[f];
            auto view=[texture newTextureViewWithPixelFormat:viewFormat textureType:MTLTextureType2D
                levels:NSMakeRange(level,1) slices:NSMakeRange(layer,1) swizzle:channels];
            if(!view){fprintf(stderr,"ETC view refused format=%lu level=%u slice=%u swizzle=%u\n",(unsigned long)formats[f],level,layer,swizzle);return 1;}
            memset(output.contents,0xa5,outputBytes);auto cb=[queue commandBuffer];auto encoder=[cb computeCommandEncoder];
            if(!encoder)return 1;const uint32_t size[]={width,height};
            [encoder setComputePipelineState:pipeline];[encoder setTexture:view atIndex:0];[encoder setSamplerState:sampler atIndex:0];
            [encoder setBuffer:output offset:guard atIndex:0];[encoder setBytes:size length:sizeof(size) atIndex:1];
            [encoder dispatchThreads:MTLSizeMake(width,height,1) threadsPerThreadgroup:MTLSizeMake(8,4,1)];[encoder endEncoding];
            if(!completed(cb) || cb.GPUStartTime<=0 || cb.GPUEndTime<=cb.GPUStartTime)return 1;
            const auto *raw=static_cast<const uint8_t *>(output.contents);const auto *values=reinterpret_cast<const float *>(raw+guard);
            for(unsigned at=0;at<outputBytes;++at)if((at<guard || at>=guard+width*height*16) && raw[at]!=0xa5) {
                fprintf(stderr,"ETC output guard mismatch format=%lu byte=%u\n",(unsigned long)formats[f],at);return 1;
            }
            for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x)for(unsigned c=0;c<4;++c) {
                const auto &gold=ETCGold::blocks[codec][((y/4)*columns+x/4+layer*11+level*7)%32];
                const unsigned channel=swizzle?3-c:c,index=((y%4)*4+x%4)*4+channel;
                double expected=double(gold.rgba[index])/(codec<3?255:signedEAC?32767:65535);
                if(srgb && !swizzle && channel<3)expected=expected<=0.04045?expected/12.92:pow((expected+0.055)/1.055,2.4);
                const auto got=values[(y*width+x)*4+c];const double tolerance=codec<3?1.1/255:0.0002;
                if(!std::isfinite(got) || fabs(got-expected)>tolerance) {
                    fprintf(stderr,"ETC sample mismatch format=%lu codec=%u level=%u slice=%u swizzle=%u x=%u y=%u c=%u mode=%u got=%.9f expected=%.9f tolerance=%.9f\n",
                        (unsigned long)formats[f],codec,level,layer,swizzle,x,y,c,gold.mode,got,expected,tolerance);return 1;
                }
            }
            ++cases;checked+=width*height;guardBytes+=outputBytes-width*height*16;
            printf("ETC_EAC_CASE format=%lu codec=%u level=%u slice=%u swizzle=%u srgb=%u sampled_pixels=%u gpu_start=%.9f gpu_end=%.9f guards=exact\n",
                (unsigned long)formats[f],codec,level,layer,swizzle,srgb && !swizzle,width*height,cb.GPUStartTime,cb.GPUEndTime);
        }
    }
    printf("ETC_EAC_DONE formats=10 cases=%u sampled_pixels=%llu guard_bytes=%llu reference=Mesa24.3.4 independent_decoder=1 actual_gpu_completions=1\n",
        cases,(unsigned long long)checked,(unsigned long long)guardBytes);return cases==160?0:1;
}
