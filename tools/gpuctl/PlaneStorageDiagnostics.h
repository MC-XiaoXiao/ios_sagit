// SPDX-License-Identifier: MIT
#pragma once
// Whole-image RB/blit/TP agreement. CPU expectations come from logical pixel
// coordinates; this diagnostic never uses the driver's address permutation.
static int planeStorage(id<MTLDevice> device,bool constrainedOnly=false) {
    unsigned rasterWidth=33,rasterHeight=31,selectedSamples=0;
    if(const char *extent=getenv("QCOM_PLANE_EXTENT")) {
        int consumed=0;
        if(sscanf(extent,"%u:%u%n",&rasterWidth,&rasterHeight,&consumed)!=2 || !consumed || extent[consumed] ||
            rasterWidth<8 || rasterHeight<4 || rasterWidth>16384 || rasterHeight>16384)return 2;
    }
    if(const char *selection=getenv("QCOM_PLANE_SAMPLES")) {
        int consumed=0;
        if(sscanf(selection,"%u%n",&selectedSamples,&consumed)!=1 || !consumed || selection[consumed] ||
            (selectedSamples!=1 && selectedSamples!=2 && selectedSamples!=4))return 2;
    }
    if(constrainedOnly && (rasterWidth!=33 || rasterHeight!=31 || selectedSamples))return 2;
    const unsigned hashStride=MAX(rasterWidth,256u);
    NSError *error=nil;
    NSString *source=@R"MSL(
#include <metal_stdlib>
using namespace metal;
vertex float4 plane_vertex(uint i [[vertex_id]]) {
    return float4(i==1u?3.0:-1.0,i==2u?3.0:-1.0,0.0,1.0);
}
struct PlaneFragment {
    float4 color [[color(0)]];
    float depth [[depth(any)]];
    uint coverage [[sample_mask]];
};
fragment PlaneFragment plane_fragment(float4 pixel [[position]],constant uint4 &control [[buffer(0)]]) {
    PlaneFragment output;output.color=float4(1.0,0.0,0.0,1.0);
    output.depth=float((uint(pixel.x)+control.z*uint(pixel.y))*4u+control.x+1u)/33554432.0;
    output.coverage=control.y;return output;
}
kernel void plane_read(depth2d<float,access::read> plane [[texture(0)]],device uint *output [[buffer(0)]],
    constant uint4 &control [[buffer(1)]],uint i [[thread_position_in_grid]]) {
    if(i<control.x*control.y)output[i]=as_type<uint>(plane.read(uint2(i%control.x,i/control.x+(control.z>>16u)),control.z&65535u));
}
kernel void plane_read_ms(depth2d_ms<float> plane [[texture(0)]],device uint *output [[buffer(0)]],
    constant uint4 &control [[buffer(1)]],uint i [[thread_position_in_grid]]) {
    uint samples=plane.get_num_samples(),pixel=i/samples;
    if(pixel<control.x*control.y)output[i]=as_type<uint>(plane.read(uint2(pixel%control.x,pixel/control.x+(control.z>>16u)),i%samples));
}
kernel void plane_read_array(depth2d_array<float,access::read> plane [[texture(0)]],device uint *output [[buffer(0)]],
    constant uint4 &control [[buffer(1)]],uint i [[thread_position_in_grid]]) {
    if(i<control.x*control.y)output[i]=as_type<uint>(plane.read(uint2(i%control.x,i/control.x+(control.z>>16u)),control.w,control.z&65535u));
}
)MSL";
    auto library=[device newLibraryWithSource:source options:nil error:&error];auto queue=[device newCommandQueue];
    id<MTLComputePipelineState> read[3]={};const char *readNames[]={"plane_read","plane_read_ms","plane_read_array"};
    for(unsigned i=0;i<3;++i)read[i]=[device newComputePipelineStateWithFunction:[library newFunctionWithName:[NSString stringWithUTF8String:readNames[i]]] error:&error];
    if(!library || !queue || !read[0] || !read[1] || !read[2]) {
        fprintf(stderr,"Plane storage shader setup: %s\n",error.localizedDescription.UTF8String);return 1;
    }
    const NSUInteger guard=getpagesize();
    auto finish=[](id<MTLCommandBuffer> cb)->bool {
        if(!cb)return false;[cb commit];[cb waitUntilCompleted];
        if(cb.status==MTLCommandBufferStatusCompleted)return true;
        fprintf(stderr,"Plane storage command: %s\n",cb.error.localizedDescription.UTF8String);return false;
    };
    auto depthBits=[hashStride](unsigned x,unsigned y,unsigned sample)->uint32_t {
        const float value=float((x+hashStride*y)*4u+sample+1u)/33554432.0f;
        uint32_t bits=0;memcpy(&bits,&value,4);return bits;
    };
    auto region=[](unsigned value,unsigned extent)->unsigned {
        unsigned i=0;while(i<3 && value>=extent*(i+1)/4)++i;return i;
    };
    auto clearPlanes=[&](id<MTLTexture> depth,id<MTLTexture> stencil)->bool {
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];
        pass.depthAttachment.texture=depth;pass.depthAttachment.loadAction=MTLLoadActionClear;
        pass.depthAttachment.storeAction=MTLStoreActionStore;pass.depthAttachment.clearDepth=1;
        pass.stencilAttachment.texture=stencil;pass.stencilAttachment.loadAction=MTLLoadActionClear;
        pass.stencilAttachment.storeAction=MTLStoreActionStore;pass.stencilAttachment.clearStencil=0;
        auto cb=[queue commandBuffer];auto encoder=[cb renderCommandEncoderWithDescriptor:pass];if(!encoder)return false;
        [encoder endEncoding];return finish(cb);
    };
    auto linearCheck=[&](id<MTLTexture> texture,unsigned cpp,auto expected,const char *label)->bool {
        if(cpp!=1 && cpp!=4)return false;
        const NSUInteger width=texture.width,height=texture.height,pitch=width*cpp+3,start=guard+1;
        if(device.maxBufferLength<=2*guard+8)return false;
        const NSUInteger limit=(device.maxBufferLength-2*guard-8)/pitch;if(!limit)return false;
        for(NSUInteger originY=0;originY<height;) {@autoreleasepool {
            const NSUInteger rows=MIN(height-originY,MIN(limit,NSUInteger(256)));
            const NSUInteger length=(guard*2+1+pitch*rows+7)&~NSUInteger(3);
            auto output=[device newBufferWithLength:length options:MTLResourceStorageModeShared];
            if(!output.contents)return false;memset(output.contents,0xa5,output.length);
            auto cb=[queue commandBuffer];auto blit=[cb blitCommandEncoder];if(!blit)return false;
            [blit copyFromTexture:texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOrigin{0,originY,0}
                sourceSize:MTLSize{width,rows,1} toBuffer:output destinationOffset:start destinationBytesPerRow:pitch destinationBytesPerImage:pitch*rows];
            [blit endEncoding];if(!finish(cb))return false;
            const auto *bytes=static_cast<const uint8_t *>(output.contents);
            for(NSUInteger i=0;i<output.length;++i) {
                const bool active=i>=start && i<start+pitch*rows && (i-start)%pitch<width*cpp;
                uint8_t want=0xa5;
                if(active) {
                    const auto value=expected(unsigned((i-start)%pitch/cpp),unsigned(originY+(i-start)/pitch));
                    want=uint8_t(value>>(((i-start)%pitch%cpp)*8));
                }
                if(bytes[i]!=want) {fprintf(stderr,"Plane raw %s origin_y=%lu byte=%lu actual=%x expected=%x\n",label,(unsigned long)originY,(unsigned long)i,bytes[i],want);return false;}
            }
            originY+=rows;
        }}
        return true;
    };
    auto sampleCheck=[&](id<MTLTexture> texture,unsigned width,unsigned height,unsigned level,unsigned slice,auto expected)->bool {
        const unsigned samples=unsigned(MAX(NSUInteger(1),texture.sampleCount));
        const unsigned kind=samples>1?1:texture.textureType==MTLTextureType2DArray?2:0;
        if(device.maxBufferLength<=2*guard)return false;
        const NSUInteger rowBytes=NSUInteger(width)*samples*4;
        const unsigned limit=unsigned((device.maxBufferLength-2*guard)/rowBytes);if(!limit)return false;
        for(unsigned originY=0;originY<height;) {@autoreleasepool {
            const unsigned rows=MIN(height-originY,MIN(limit,256u)),count=width*rows*samples;
            auto output=[device newBufferWithLength:guard*2+NSUInteger(count)*4 options:MTLResourceStorageModeShared];
            if(!output.contents)return false;memset(output.contents,0xa5,output.length);
            const uint32_t control[]={width,rows,level|(originY<<16),slice};
            auto cb=[queue commandBuffer];auto encoder=[cb computeCommandEncoder];if(!encoder)return false;
            [encoder setComputePipelineState:read[kind]];[encoder setTexture:texture atIndex:0];
            [encoder setBuffer:output offset:guard atIndex:0];[encoder setBytes:control length:sizeof(control) atIndex:1];
            [encoder dispatchThreadgroups:MTLSize{(count+63)/64,1,1} threadsPerThreadgroup:MTLSize{64,1,1}];
            [encoder endEncoding];if(!finish(cb))return false;
            const auto *bytes=static_cast<const uint8_t *>(output.contents);
            for(NSUInteger i=0;i<output.length;++i)if((i<guard || i>=guard+NSUInteger(count)*4) && bytes[i]!=0xa5)return false;
            const auto *words=reinterpret_cast<const uint32_t *>(bytes+guard);
            for(unsigned i=0;i<count;++i) {
                const unsigned pixel=i/samples;
                const uint32_t value=expected(pixel%width,originY+pixel/width,i%samples);
                if(words[i]!=value) {fprintf(stderr,"Plane sample level=%u slice=%u origin_y=%u pixel=%u sample=%u actual=%x expected=%x\n",level,slice,originY,pixel,i%samples,words[i],value);return false;}
            }
            originY+=rows;
        }}
        return true;
    };
    auto ds=[MTLDepthStencilDescriptor new];ds.depthCompareFunction=MTLCompareFunctionAlways;ds.depthWriteEnabled=YES;
    auto face=[MTLStencilDescriptor new];face.stencilCompareFunction=MTLCompareFunctionAlways;face.depthStencilPassOperation=MTLStencilOperationReplace;
    ds.frontFaceStencil=ds.backFaceStencil=face;auto state=[device newDepthStencilStateWithDescriptor:ds];if(!state)return 1;
    if(constrainedOnly) {
        unsigned cases=0;
        for(unsigned samples:{1u,2u,4u})for(unsigned mode=0;mode<4;++mode) {@autoreleasepool {
            constexpr unsigned width=33,height=31;
            const unsigned clearWidth=mode==0?width-1:mode==1?width:mode==2?17u:1u;
            const unsigned clearHeight=mode==0?height:mode==1?height-1:mode==2?15u:1u;
            auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float width:width height:height mipmapped:NO];
            td.storageMode=MTLStorageModePrivate;td.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead;
            td.sampleCount=samples;if(samples>1)td.textureType=MTLTextureType2DMultisample;
            auto depth=[device newTextureWithDescriptor:td];td.pixelFormat=MTLPixelFormatStencil8;td.usage=MTLTextureUsageRenderTarget;
            auto stencil=[device newTextureWithDescriptor:td];td.sampleCount=1;td.textureType=MTLTextureType2D;
            auto resolved=[device newTextureWithDescriptor:td];
            if(!depth || !stencil || !resolved)return 1;
            NSArray * __attribute__((objc_precise_lifetime)) live=@[depth,stencil,resolved];
            if(!clearPlanes(depth,stencil))return 1;
            auto pass=[MTLRenderPassDescriptor renderPassDescriptor];pass.renderTargetWidth=clearWidth;pass.renderTargetHeight=clearHeight;
            pass.depthAttachment.texture=depth;pass.depthAttachment.loadAction=MTLLoadActionClear;
            pass.depthAttachment.storeAction=MTLStoreActionStore;pass.depthAttachment.clearDepth=0.25;
            pass.stencilAttachment.texture=stencil;pass.stencilAttachment.loadAction=MTLLoadActionClear;
            pass.stencilAttachment.storeAction=MTLStoreActionStore;pass.stencilAttachment.clearStencil=0x53;
            auto cb=[queue commandBufferWithUnretainedReferences];auto encoder=[cb renderCommandEncoderWithDescriptor:pass];
            if(!encoder)return 1;[encoder endEncoding];if(!finish(cb))return 1;
            if(!sampleCheck(depth,width,height,0,0,[&](unsigned x,unsigned y,unsigned){
                return x<clearWidth && y<clearHeight?0x3e800000u:0x3f800000u;
            }))return 1;
            if(samples>1) {
                auto resolve=[MTLRenderPassDescriptor renderPassDescriptor];resolve.stencilAttachment.texture=stencil;
                resolve.stencilAttachment.resolveTexture=resolved;resolve.stencilAttachment.loadAction=MTLLoadActionLoad;
                resolve.stencilAttachment.storeAction=MTLStoreActionStoreAndMultisampleResolve;
                cb=[queue commandBuffer];encoder=[cb renderCommandEncoderWithDescriptor:resolve];if(!encoder)return 1;
                [encoder endEncoding];if(!finish(cb))return 1;
            }
            if(!linearCheck(samples>1?resolved:stencil,1,[&](unsigned x,unsigned y){
                return x<clearWidth && y<clearHeight?0x53u:0u;
            },"constrained-S8"))return 1;
            printf("METAL_PLANE_CLEAR_REGION samples=%u width=%u height=%u clear_width=%u clear_height=%u outside_pixels=preserved depth_samples=pass stencil_readback=pass unretained=pass\n",samples,width,height,clearWidth,clearHeight);
            (void)live;++cases;
        }}
        printf("METAL_PLANE_CLEAR_DONE cases=%u gpu_temporary=private outside_pixels=preserved guards=pass\n",cases);return 0;
    }
    unsigned cases=0;
    for(unsigned samples:{1u,2u,4u})for(unsigned filter=0;filter<(samples==1?1u:3u);++filter)
    for(unsigned stencilFilter=0;stencilFilter<(samples==1?1u:2u);++stencilFilter) {@autoreleasepool {
        if(selectedSamples && samples!=selectedSamples)continue;
        const unsigned width=rasterWidth,height=rasterHeight;
        printf("METAL_PLANE_STORAGE_BEGIN samples=%u depth_filter=%u stencil_filter=%u width=%u height=%u hash_stride=%u\n",samples,filter,stencilFilter,width,height,hashStride);fflush(stdout);
        auto descriptor=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float width:width height:height mipmapped:NO];
        descriptor.storageMode=MTLStorageModePrivate;descriptor.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead;
        auto resolvedDepth=[device newTextureWithDescriptor:descriptor];
        descriptor.usage=MTLTextureUsageRenderTarget;descriptor.pixelFormat=MTLPixelFormatStencil8;auto resolvedStencil=[device newTextureWithDescriptor:descriptor];
        descriptor.sampleCount=samples;if(samples>1)descriptor.textureType=MTLTextureType2DMultisample;
        auto stencil=[device newTextureWithDescriptor:descriptor];auto cloneStencil=[device newTextureWithDescriptor:descriptor];
        descriptor.pixelFormat=MTLPixelFormatDepth32Float;descriptor.usage|=MTLTextureUsageShaderRead;
        auto depth=[device newTextureWithDescriptor:descriptor];auto cloneDepth=[device newTextureWithDescriptor:descriptor];
        descriptor.pixelFormat=MTLPixelFormatRGBA8Unorm;descriptor.usage=MTLTextureUsageRenderTarget;auto color=[device newTextureWithDescriptor:descriptor];
        auto pd=[MTLRenderPipelineDescriptor new];pd.vertexFunction=[library newFunctionWithName:@"plane_vertex"];pd.fragmentFunction=[library newFunctionWithName:@"plane_fragment"];
        pd.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;pd.depthAttachmentPixelFormat=MTLPixelFormatDepth32Float;
        pd.stencilAttachmentPixelFormat=MTLPixelFormatStencil8;pd.rasterSampleCount=samples;
        auto pipeline=[device newRenderPipelineStateWithDescriptor:pd error:&error];
        if(!depth || !stencil || !cloneDepth || !cloneStencil || !color || !resolvedDepth || !resolvedStencil || !pipeline)return 1;
        NSArray * __attribute__((objc_precise_lifetime)) live=@[depth,stencil,cloneDepth,cloneStencil,color,resolvedDepth,resolvedStencil,pipeline,state];
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];pass.colorAttachments[0].texture=color;
        pass.colorAttachments[0].loadAction=MTLLoadActionDontCare;pass.colorAttachments[0].storeAction=MTLStoreActionDontCare;
        pass.depthAttachment.texture=depth;pass.depthAttachment.loadAction=MTLLoadActionClear;pass.depthAttachment.clearDepth=1;
        pass.depthAttachment.storeAction=samples>1?MTLStoreActionStoreAndMultisampleResolve:MTLStoreActionStore;
        pass.stencilAttachment.texture=stencil;pass.stencilAttachment.loadAction=MTLLoadActionClear;pass.stencilAttachment.clearStencil=0;
        pass.stencilAttachment.storeAction=pass.depthAttachment.storeAction;
        if(samples>1) {
            pass.depthAttachment.resolveTexture=resolvedDepth;pass.stencilAttachment.resolveTexture=resolvedStencil;
            pass.depthAttachment.depthResolveFilter=MTLMultisampleDepthResolveFilter(filter);
            pass.stencilAttachment.stencilResolveFilter=MTLMultisampleStencilResolveFilter(stencilFilter);
        }
        auto cb=[queue commandBuffer];auto encoder=[cb renderCommandEncoderWithDescriptor:pass];if(!encoder)return 1;
        [encoder setRenderPipelineState:pipeline];[encoder setDepthStencilState:state];
        for(unsigned gy=0;gy<4;++gy)for(unsigned gx=0;gx<4;++gx)for(unsigned sample=0;sample<samples;++sample) {
            [encoder setScissorRect:MTLScissorRect{width*gx/4,height*gy/4,width*(gx+1)/4-width*gx/4,height*(gy+1)/4-height*gy/4}];
            [encoder setStencilReferenceValue:(gy*4+gx)*4+sample+1];const uint32_t control[]={sample,1u<<sample,hashStride,0};
            [encoder setFragmentBytes:control length:sizeof(control) atIndex:0];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        }
        [encoder endEncoding];if(!finish(cb))return 1;
        const unsigned selected=filter==2?samples-1:0,selectedStencil=stencilFilter?selected:0;
        if(!linearCheck(samples>1?resolvedDepth:depth,4,[&](unsigned x,unsigned y){return depthBits(x,y,selected);},"resolved-D32") ||
            !linearCheck(samples>1?resolvedStencil:stencil,1,[&](unsigned x,unsigned y){return (region(y,height)*4+region(x,width))*4+selectedStencil+1;},"resolved-S8"))return 1;
        // A separate copy command buffer checks multisample plane copies and
        // internal resource lifetime under unretained client references.
        if(!clearPlanes(cloneDepth,cloneStencil) ||
            !sampleCheck(cloneDepth,width,height,0,0,[](unsigned,unsigned,unsigned){return 0x3f800000u;}))return 1;
        cb=[queue commandBufferWithUnretainedReferences];auto blit=[cb blitCommandEncoder];if(!blit)return 1;
        for(unsigned aspect=0;aspect<2;++aspect)[blit copyFromTexture:(aspect?stencil:depth) sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOrigin{0,0,0}
            sourceSize:MTLSize{width,height,1} toTexture:(aspect?cloneStencil:cloneDepth) destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOrigin{0,0,0}];
        [blit endEncoding];if(!finish(cb))return 1;
        if(!sampleCheck(cloneDepth,width,height,0,0,[&](unsigned x,unsigned y,unsigned s){return depthBits(x,y,s);}))return 1;
        if(samples==1) {
            cb=[queue commandBufferWithUnretainedReferences];blit=[cb blitCommandEncoder];if(!blit)return 1;
            for(id<MTLTexture> plane in @[cloneDepth,cloneStencil])[blit copyFromTexture:plane sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOrigin{0,0,0}
                sourceSize:MTLSize{7,5,1} toTexture:plane destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOrigin{width-7,height-5,0}];
            [blit endEncoding];if(!finish(cb))return 1;
            if(!sampleCheck(cloneDepth,width,height,0,0,[&](unsigned x,unsigned y,unsigned){return depthBits(x>=width-7 && y>=height-5?x-(width-7):x,x>=width-7 && y>=height-5?y-(height-5):y,0);}))return 1;
            if(!linearCheck(cloneStencil,1,[&](unsigned x,unsigned y){
                if(x>=width-7 && y>=height-5){x-=width-7;y-=height-5;}
                return (region(y,height)*4+region(x,width))*4+1;
            },"aliased-S8"))return 1;
        } else {
            if(!clearPlanes(resolvedDepth,resolvedStencil) ||
                !linearCheck(resolvedDepth,4,[](unsigned,unsigned){return 0x3f800000u;},"poison-D32") ||
                !linearCheck(resolvedStencil,1,[](unsigned,unsigned){return 0u;},"poison-S8"))return 1;
            auto resolve=[MTLRenderPassDescriptor renderPassDescriptor];
            resolve.depthAttachment.texture=cloneDepth;resolve.depthAttachment.resolveTexture=resolvedDepth;
            resolve.depthAttachment.loadAction=MTLLoadActionLoad;resolve.depthAttachment.storeAction=MTLStoreActionStoreAndMultisampleResolve;
            resolve.depthAttachment.depthResolveFilter=MTLMultisampleDepthResolveFilter(filter);
            resolve.stencilAttachment.texture=cloneStencil;resolve.stencilAttachment.resolveTexture=resolvedStencil;
            resolve.stencilAttachment.loadAction=MTLLoadActionLoad;resolve.stencilAttachment.storeAction=MTLStoreActionStoreAndMultisampleResolve;
            resolve.stencilAttachment.stencilResolveFilter=MTLMultisampleStencilResolveFilter(stencilFilter);
            cb=[queue commandBuffer];encoder=[cb renderCommandEncoderWithDescriptor:resolve];if(!encoder)return 1;
            [encoder endEncoding];if(!finish(cb))return 1;
            if(!linearCheck(resolvedDepth,4,[&](unsigned x,unsigned y){return depthBits(x,y,selected);},"copied-D32") ||
                !linearCheck(resolvedStencil,1,[&](unsigned x,unsigned y){return (region(y,height)*4+region(x,width))*4+selectedStencil+1;},"copied-S8"))return 1;
        }
        printf("METAL_PLANE_STORAGE samples=%u depth_filter=%u stencil_filter=%u pixels=%u raw_guards=pass sample_reads=pass copies=pass\n",samples,filter,stencilFilter,width*height);
        (void)live;++cases;
    }}
    // Upload every mip and array slice using odd linear strides. The TP read
    // uses one real mip-chain descriptor, independently of the blit planner.
    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float width:65 height:33 mipmapped:YES];
    td.storageMode=MTLStorageModePrivate;td.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead;td.textureType=MTLTextureType2DArray;td.arrayLength=2;
    auto mip=[device newTextureWithDescriptor:td];if(!mip)return 1;
    for(unsigned slice=0;slice<2;++slice)for(unsigned level=0;level<mip.mipmapLevelCount;++level) {@autoreleasepool {
        const unsigned width=unsigned(MAX(NSUInteger(1),mip.width>>level)),height=unsigned(MAX(NSUInteger(1),mip.height>>level)),pitch=width*4+5;
        const NSUInteger start=guard+3,length=(guard*2+3+pitch*height+7)&~NSUInteger(3);
        auto input=[device newBufferWithLength:length options:MTLResourceStorageModeShared];if(!input.contents)return 1;memset(input.contents,0xa5,input.length);
        for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x) {const auto bits=depthBits(x+7*level+11*slice,y,0);memcpy(static_cast<uint8_t *>(input.contents)+start+y*pitch+x*4,&bits,4);}
        auto cb=[queue commandBuffer];auto blit=[cb blitCommandEncoder];if(!blit)return 1;
        [blit copyFromBuffer:input sourceOffset:start sourceBytesPerRow:pitch sourceBytesPerImage:pitch*height sourceSize:MTLSize{width,height,1}
            toTexture:mip destinationSlice:slice destinationLevel:level destinationOrigin:MTLOrigin{0,0,0}];
        [blit endEncoding];if(!finish(cb))return 1;
        const auto *bytes=static_cast<const uint8_t *>(input.contents);
        for(NSUInteger i=0;i<input.length;++i) {
            uint8_t expected=0xa5;
            if(i>=start && i<start+pitch*height && (i-start)%pitch<width*4) {
                const auto row=(i-start)/pitch,column=(i-start)%pitch;
                expected=uint8_t(depthBits(unsigned(column/4)+7*level+11*slice,unsigned(row),0)>>((column&3)*8));
            }
            if(bytes[i]!=expected)return 1;
        }
        if(!sampleCheck(mip,width,height,level,slice,[&](unsigned x,unsigned y,unsigned){return depthBits(x+7*level+11*slice,y,0);}))return 1;
        printf("METAL_PLANE_MIP level=%u slice=%u width=%u height=%u upload_sample_guards=pass\n",level,slice,width,height);
    }}
    for(unsigned slice=0;slice<2;++slice)for(unsigned level=0;level<mip.mipmapLevelCount;++level) {
        const unsigned width=unsigned(MAX(NSUInteger(1),mip.width>>level)),height=unsigned(MAX(NSUInteger(1),mip.height>>level));
        if(!sampleCheck(mip,width,height,level,slice,[&](unsigned x,unsigned y,unsigned){return depthBits(x+7*level+11*slice,y,0);}))return 1;
    }
    auto view=[mip newTextureViewWithPixelFormat:MTLPixelFormatDepth32Float textureType:MTLTextureType2DArray
        levels:NSMakeRange(1,mip.mipmapLevelCount-1) slices:NSMakeRange(1,1)];if(!view)return 1;
    for(unsigned level=0;level<view.mipmapLevelCount;++level) {
        const unsigned width=unsigned(MAX(NSUInteger(1),view.width>>level)),height=unsigned(MAX(NSUInteger(1),view.height>>level));
        if(!sampleCheck(view,width,height,level,0,[&](unsigned x,unsigned y,unsigned){return depthBits(x+7*(level+1)+11,y,0);}))return 1;
    }
    const unsigned expectedCases=selectedSamples==1?1:selectedSamples?6:13;
    if(cases!=expectedCases)return 1;
    puts("METAL_PLANE_STORAGE_DONE raster_raw_sample_resolve=pass uploads_mips_aliases=pass");return 0;
}
