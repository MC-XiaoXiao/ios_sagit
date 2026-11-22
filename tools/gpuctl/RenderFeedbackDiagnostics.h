// SPDX-License-Identifier: BSD-2-Clause
#pragma once

static int renderFeedbackTest(id<MTLDevice> device) {
    NSError *error=nil;
    NSString *source=@"#include <metal_stdlib>\nusing namespace metal;\n"
        "vertex float4 feedback_vertex(uint id [[vertex_id]]) { return float4(float2((id<<1)&2,id&2)*2.0-1.0,0.0,1.0); }\n"
        "fragment float4 feedback_fragment(float4 p [[position]], texture2d<float,access::read> t [[texture(0)]]) { return float4(1.0-t.read(uint2(p.xy)).rgb,1.0); }\n";
    auto library=[device newLibraryWithSource:source options:nil error:&error];
    auto pd=[MTLRenderPipelineDescriptor new];pd.vertexFunction=[library newFunctionWithName:@"feedback_vertex"];
    pd.fragmentFunction=[library newFunctionWithName:@"feedback_fragment"];pd.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;
    __attribute__((objc_precise_lifetime)) id<MTLRenderPipelineState> pipeline=[device newRenderPipelineStateWithDescriptor:pd error:&error];
    auto queue=[device newCommandQueue];
    if(!pipeline || !queue){fprintf(stderr,"Feedback pipeline: %s\n",error.description.UTF8String);return 1;}
    unsigned cases=0;
    for(unsigned unretained=0;unretained<2;++unretained)for(unsigned view=0;view<2;++view)
    for(unsigned draws=1;draws<=2;++draws) @autoreleasepool {
        constexpr NSUInteger width=32,height=16,pitch=256,offset=256;
        auto backing=[device newBufferWithLength:offset+pitch*height+256 options:MTLResourceStorageModeShared];
        if(!backing.contents)return 1;memset(backing.contents,0xa5,backing.length);
        auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:width height:height mipmapped:NO];
        td.storageMode=MTLStorageModeShared;td.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead|MTLTextureUsagePixelFormatView;
        __attribute__((objc_precise_lifetime)) id<MTLTexture> target=[backing newTextureWithDescriptor:td offset:offset bytesPerRow:pitch];
        __attribute__((objc_precise_lifetime)) id<MTLTexture> sampled=view?[target newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm]:target;
        if(!target || !sampled)return 1;
        auto cb=unretained?[queue commandBufferWithUnretainedReferences]:[queue commandBuffer];
        auto pass=[MTLRenderPassDescriptor renderPassDescriptor];pass.colorAttachments[0].texture=target;
        pass.colorAttachments[0].loadAction=MTLLoadActionClear;pass.colorAttachments[0].storeAction=MTLStoreActionStore;
        pass.colorAttachments[0].clearColor=MTLClearColorMake(0,1,0,1);
        @autoreleasepool {
            auto encoder=[cb renderCommandEncoderWithDescriptor:pass];if(!encoder)return 1;
            [encoder setRenderPipelineState:pipeline];[encoder setFragmentTexture:sampled atIndex:0];
            for(unsigned i=0;i<draws;++i) {
                [encoder memoryBarrierWithScope:MTLBarrierScopeTextures afterStages:MTLRenderStageFragment beforeStages:MTLRenderStageFragment];
                [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            }
            [encoder endEncoding];
        }
        if(!completed(cb))return 1;
        auto bytes=static_cast<const uint8_t *>(backing.contents);unsigned bad=0;
        for(NSUInteger at=0;at<backing.length;++at) {
            const bool pixel=at>=offset && at<offset+pitch*height && (at-offset)%pitch<width*4;
            uint8_t expected=0xa5;
            if(pixel){const unsigned channel=(at-offset)%4;expected=channel==3?255:(channel==1?!(draws&1):(draws&1))?255:0;}
            bad+=bytes[at]!=expected;
        }
        printf("RENDER_FEEDBACK unretained=%u view=%u draws=%u bad_bytes=%u guards=exact\n",unretained,view,draws,bad);
        if(bad)return 1;++cases;
    }
    printf("RENDER_FEEDBACK cases=%u passed=1\n",cases);return 0;
}

static int framebufferOrderTest(id<MTLDevice> device, const char *selection) {
    // The fragment reads its color attachment directly. There is no sampled
    // texture alias, explicit barrier or fixed-function blending in this pass.
    NSString *source=@R"MSL(
#include <metal_stdlib>
using namespace metal;
struct OrderedVertex { float4 position [[position]]; float tag [[user(v0), flat]]; };
vertex OrderedVertex ordered_vertex(uint vertexID [[vertex_id]], uint instanceID [[instance_id]]) {
    OrderedVertex result;
    uint corner = vertexID % 3u;
    result.position = float4(corner == 1u ? 3.0f : -1.0f, corner == 2u ? 3.0f : -1.0f, 0.0f, 1.0f);
    result.tag = float(vertexID / 3u + instanceID);
    return result;
}
vertex OrderedVertex ordered_line_vertex(uint vertexID [[vertex_id]], uint instanceID [[instance_id]]) {
    OrderedVertex result;
    // The 96x48 viewport maps these endpoints to (3,11.25) and
    // (93,11.25). Endpoints are outside the scissor and no row is at
    // the half-pixel coverage boundary of the one-pixel wide line.
    result.position = float4(((vertexID & 1u) != 0u) ? 0.9375f : -0.9375f, 0.53125f, 0.0f, 1.0f);
    result.tag = float((vertexID >> 1u) + instanceID);
    return result;
}
fragment float4 ordered_fragment(OrderedVertex input [[stage_in]], float4 previous [[color(0)]]) {
    uint tag = uint(input.tag);
    uint r = uint(previous.r * 128.0f + 0.5f);
    uint g = uint(previous.g * 128.0f + 0.5f);
    uint b = uint(previous.b * 128.0f + 0.5f);
    uint a = uint(previous.a * 128.0f + 0.5f);
    uint nextR = (g ^ (r * (tag * 2u + 3u) + tag * 7u + 3u)) & 127u;
    uint nextG = ((b ^ (tag * 13u + 11u)) + g * 5u) & 127u;
    uint nextB = ((a * 3u + b) ^ (tag * 29u + 37u)) & 127u;
    uint nextA = (r * 11u + (tag ^ (tag >> 4u)) * 3u + 17u) & 127u;
    return float4(float(nextR), float(nextG), float(nextB), float(nextA)) * 0.0078125f;
}
fragment float4 ordered_marker() { return float4(0.125f, 0.25f, 0.375f, 0.75f); }
)MSL";
    enum DrawMode { Indexed, Instances, Split, Strip, Mixed, LineDirect, LineIndexed, LineInstances };
    struct TestCase { const char *name; DrawMode mode; unsigned count; bool wide; };
    constexpr TestCase tests[]={
        {"one", Indexed, 1, false},
        {"indexed-pair", Indexed, 2, false},
        {"indexed", Indexed, 5, true},
        {"instances", Instances, 5, true},
        {"split", Split, 5, true},
        {"strip", Strip, 2, true},
        {"mixed", Mixed, 5, true},
        {"indexed-long", Indexed, 769, false},
        {"instances-long", Instances, 769, false},
        {"line-one", LineDirect, 1, true},
        {"line-direct", LineDirect, 5, true},
        {"line-indexed", LineIndexed, 5, true},
        {"line-instances", LineInstances, 5, true},
        {"line-direct-long", LineDirect, 503, false},
        {"line-indexed-long", LineIndexed, 503, false},
    };
    bool selected=false, testTriangles=false, testLines=false;
    for(const auto &test:tests) {
        if(selection && strcmp(selection,test.name))continue;
        selected=true;
        if(test.mode>=LineDirect)testLines=true;else testTriangles=true;
    }
    if(!selected) { fprintf(stderr,"Unknown framebuffer-order case: %s\n",selection);return 64; }

    // Store multiples of 1/128. These are exact in fp16 and survive a
    // BGRA8 conversion with less than half a step of decoding error.
    struct Pixel { unsigned r,g,b,a; };
    const auto seed=[](NSUInteger x,NSUInteger y) -> Pixel {
        return {unsigned((17+11*x+7*y)&127),unsigned((49+5*x+13*y)&127),
                unsigned((103+19*x+3*y)&127),unsigned((71+3*x+17*y)&127)};
    };
    const auto update=[](Pixel previous,unsigned tag) -> Pixel {
        const auto [r,g,b,a]=previous;
        return {(g^(r*(tag*2+3)+tag*7+3))&127,((b^(tag*13+11))+g*5)&127,
                ((a*3+b)^(tag*29+37))&127,(r*11+(tag^(tag>>4))*3+17)&127};
    };
    const auto store=[](uint8_t *destination,Pixel value,bool half) {
        const auto [r,g,b,a]=value;
        if(half) {
            const __fp16 rgba[]{__fp16(r/128.0f),__fp16(g/128.0f),__fp16(b/128.0f),__fp16(a/128.0f)};
            memcpy(destination,rgba,sizeof(rgba));
        } else {
            const uint8_t bgra[]{uint8_t((b*255+64)/128),uint8_t((g*255+64)/128),
                                 uint8_t((r*255+64)/128),uint8_t((a*255+64)/128)};
            memcpy(destination,bgra,sizeof(bgra));
        }
    };

    NSError *error=nil;
    auto library=[device newLibraryWithSource:source options:nil error:&error];
    auto queue=[device newCommandQueue];
    if(!library || !queue) {
        fprintf(stderr,"Framebuffer order setup: %s\n",error.localizedDescription.UTF8String ?: "no command queue");return 1;
    }
    printf("FRAMEBUFFER_ORDER device=%s\n",class_getName([device class]));
    unsigned cases=0, failed=0;
    for(bool half:{false,true}) {
        constexpr NSUInteger width=96,height=48,offset=256,lineRow=11;
        const NSUInteger cpp=half?8:4, pitch=width*cpp+256, bytes=offset+height*pitch+256;
        const auto format=half?MTLPixelFormatRGBA16Float:MTLPixelFormatBGRA8Unorm;
        const char *formatName=half?"rgba16f":"bgra8";
        auto pd=[MTLRenderPipelineDescriptor new];
        pd.colorAttachments[0].pixelFormat=format;
        id<MTLRenderPipelineState> pipeline=nil, marker=nil, linePipeline=nil;
        auto fragment=[library newFunctionWithName:@"ordered_fragment"];
        if(testTriangles) {
            pd.vertexFunction=[library newFunctionWithName:@"ordered_vertex"];
            pd.fragmentFunction=fragment;
            pipeline=[device newRenderPipelineStateWithDescriptor:pd error:&error];
            pd.fragmentFunction=[library newFunctionWithName:@"ordered_marker"];
            marker=[device newRenderPipelineStateWithDescriptor:pd error:&error];
        }
        if(testLines) {
            pd.vertexFunction=[library newFunctionWithName:@"ordered_line_vertex"];
            pd.fragmentFunction=fragment;
            linePipeline=[device newRenderPipelineStateWithDescriptor:pd error:&error];
        }
        auto descriptor=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:width height:height mipmapped:NO];
        descriptor.storageMode=MTLStorageModeShared;
        descriptor.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead;
        auto backing=[device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
        auto target=[backing newTextureWithDescriptor:descriptor offset:offset bytesPerRow:pitch];
        if((testTriangles && (!pipeline || !marker)) || (testLines && !linePipeline) || !target || !backing.contents) {
            fprintf(stderr,"Framebuffer order %s setup: %s\n",formatName,error.localizedDescription.UTF8String ?: "no target");return 1;
        }
        for(const auto &test:tests) @autoreleasepool {
            if(selection && strcmp(selection,test.name))continue;
            // Each indexed draw uses a nontrivial permutation. In an
            // instanced draw the first primitive's indices are reused.
            const bool line=test.mode>=LineDirect,direct=test.mode==LineDirect;
            const bool instanced=test.mode==Instances || test.mode==LineInstances;
            const unsigned vertices=line?2:3;
            std::vector<unsigned> tags(test.count), indices;
            if(test.mode==Strip) {
                // A-B-C-A gives two coincident triangles with opposite
                // winding and distinct first-vertex tags (0 then 1).
                tags={0,1};indices={0,4,8,9};
            } else {
                for(unsigned i=0;i<test.count;++i) {
                    const unsigned tag=direct || instanced?i:(i*3)%test.count;
                    tags[i]=tag;
                    if(!direct && (!instanced || !i))
                        for(unsigned vertex=0;vertex<vertices;++vertex)indices.push_back(tag*vertices+vertex);
                }
            }
            id<MTLBuffer> indexBuffer=nil;
            if(!direct)indexBuffer=[device newBufferWithBytes:indices.data() length:indices.size()*sizeof(unsigned)
                                                      options:MTLResourceStorageModeShared];
            auto *actual=static_cast<uint8_t *>(backing.contents);
            memset(actual,0xa5,bytes);
            for(NSUInteger y=0;y<height;++y)for(NSUInteger x=0;x<width;++x)
                store(actual+offset+y*pitch+x*cpp,seed(x,y),half);
            const auto triangleScissor=test.wide?MTLScissorRect{5,3,width-11,height-9}:MTLScissorRect{31,7,1,1};
            const auto lineScissor=test.wide?MTLScissorRect{5,9,86,6}:MTLScissorRect{31,9,8,6};
            const auto scissor=line?lineScissor:triangleScissor;
            // Both neighboring rows are inside the scissor. The complete
            // backing compare also checks scissored pixels and row padding.
            const auto covered=line?MTLScissorRect{scissor.x,lineRow,scissor.width,1}:scissor;
            std::vector<uint8_t> expected(actual,actual+bytes);
            for(NSUInteger y=covered.y;y<covered.y+covered.height;++y)for(NSUInteger x=covered.x;x<covered.x+covered.width;++x) {
                auto value=seed(x,y);
                for(auto tag:tags)value=update(value,tag);
                store(expected.data()+offset+y*pitch+x*cpp,value,half);
            }
            const MTLScissorRect markerPixel{width-1,7,1,1};
            if(test.mode==Mixed)
                store(expected.data()+offset+markerPixel.y*pitch+markerPixel.x*cpp,{16,32,48,96},half);
            const auto probe=offset+covered.y*pitch+covered.x*cpp;
            const auto initial=seed(covered.x,covered.y);
            if(line && !memcmp(actual+probe,expected.data()+probe,cpp)) {
                fprintf(stderr,"Framebuffer order %s reference does not distinguish an untouched pixel\n",test.name);return 1;
            }
            auto reversed=initial;
            for(auto tag=tags.rbegin();tag!=tags.rend();++tag)reversed=update(reversed,*tag);
            uint8_t stale[8], reverse[8];
            store(stale,update(initial,tags.back()),half);store(reverse,reversed,half);
            if(test.count>1 && (!memcmp(stale,expected.data()+probe,cpp) || !memcmp(reverse,expected.data()+probe,cpp))) {
                fprintf(stderr,"Framebuffer order %s reference does not distinguish stale or reversed reads\n",test.name);return 1;
            }

            auto pass=[MTLRenderPassDescriptor renderPassDescriptor];
            pass.colorAttachments[0].texture=target;
            pass.colorAttachments[0].loadAction=MTLLoadActionLoad;
            pass.colorAttachments[0].storeAction=MTLStoreActionStore;
            auto command=[queue commandBuffer];
            command.label=[NSString stringWithFormat:@"framebuffer order %s %s",test.name,formatName];
            auto render=[command renderCommandEncoderWithDescriptor:pass];
            if((!direct && !indexBuffer) || !render)return 1;
            [render setRenderPipelineState:line?linePipeline:pipeline];
            [render setScissorRect:scissor];
            if(direct) {
                [render drawPrimitives:MTLPrimitiveTypeLine vertexStart:0 vertexCount:test.count*vertices];
            } else if(test.mode==Split) {
                [render drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:6 indexType:MTLIndexTypeUInt32
                                   indexBuffer:indexBuffer indexBufferOffset:0];
                [render drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:3*(test.count-2) indexType:MTLIndexTypeUInt32
                                   indexBuffer:indexBuffer indexBufferOffset:6*sizeof(unsigned)];
            } else {
                const auto primitive=line?MTLPrimitiveTypeLine:(test.mode==Strip?MTLPrimitiveTypeTriangleStrip:MTLPrimitiveTypeTriangle);
                [render drawIndexedPrimitives:primitive indexCount:indices.size() indexType:MTLIndexTypeUInt32
                                   indexBuffer:indexBuffer indexBufferOffset:0 instanceCount:instanced?test.count:1];
            }
            if(test.mode==Mixed) {
                [render setRenderPipelineState:marker];[render setScissorRect:markerPixel];
                [render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            }
            [render endEncoding];
            printf("FRAMEBUFFER_ORDER case=%s format=%s draws=%u primitives=%u pixels=%lu begin\n",test.name,formatName,
                   test.mode==Split || test.mode==Mixed?2u:1u,test.count,(unsigned long)(covered.width*covered.height));fflush(stdout);
            if(!completed(command)) { ++failed;++cases;continue; }
            unsigned bad=0;
            size_t first=0;
            for(size_t i=0;i<bytes;++i)if(actual[i]!=expected[i]) {
                if(!bad)first=i;
                ++bad;
            }
            printf("FRAMEBUFFER_ORDER case=%s format=%s bad_bytes=%u probe_stale=%u probe_reversed=%u\n",test.name,formatName,bad,
                   test.count>1 && !memcmp(actual+probe,stale,cpp),test.count>1 && !memcmp(actual+probe,reverse,cpp));
            if(line) {
                unsigned badCovered=0;
                for(size_t i=probe;i<probe+covered.width*cpp;++i)badCovered+=actual[i]!=expected[i];
                printf("FRAMEBUFFER_LINE case=%s format=%s row=%lu covered_bad_bytes=%u guard_bad_bytes=%u\n",
                       test.name,formatName,(unsigned long)lineRow,badCovered,bad-badCovered);
            }
            if(bad) {
                fprintf(stderr,"Framebuffer order %s %s byte %zu actual=%02x expected=%02x\n",
                        test.name,formatName,first,actual[first],expected[first]);
                ++failed;
            }
            ++cases;
        }
    }
    printf("FRAMEBUFFER_ORDER cases=%u failed=%u\n",cases,failed);
    return failed?1:0;
}
