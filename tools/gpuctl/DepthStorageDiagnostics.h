// SPDX-License-Identifier: MIT
#pragma once
// Observe RB's actual D32/S8 addresses inside an owned placement heap. No tile
// permutation is assumed, and no bytes outside the texture allocation may change.
static int depthStorageProbe(id<MTLDevice> device,id<MTLCommandQueue> queue,
    id<MTLRenderPipelineState> pipeline,unsigned width,unsigned height,unsigned samples,bool stencil=false) {
    if(width<8 || height<4 || width>4096 || height>1024)return 2;
    bool clearStorage=false;
    if(const char *value=getenv("QCOM_VISIBILITY_STORAGE_CLEAR")) {
        if(strcmp(value,"1"))return 2;clearStorage=true;
    }
    const NSUInteger guard=getpagesize();
    unsigned extraOffset=0;
    if(const char *value=getenv("QCOM_VISIBILITY_PLANE_OFFSET")) {
        int consumed=0;
        if(sscanf(value,"%u%n",&extraOffset,&consumed)!=1 || !consumed || value[consumed] || extraOffset>65536)return 2;
    }
    const NSUInteger placement=guard+extraOffset;
    auto descriptor=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:stencil?MTLPixelFormatStencil8:MTLPixelFormatDepth32Float
        width:width height:height mipmapped:NO];
    descriptor.storageMode=MTLStorageModePrivate;descriptor.usage=MTLTextureUsageRenderTarget;
    descriptor.sampleCount=samples;if(samples>1)descriptor.textureType=MTLTextureType2DMultisample;
    const auto allocation=[device heapTextureSizeAndAlignWithDescriptor:descriptor];
    if(!allocation.size || !allocation.align || placement%allocation.align)return 1;
    const NSUInteger heapBytes=(placement+guard+allocation.size+4095)&~NSUInteger(4095);
    if(device.maxBufferLength<2*guard || heapBytes>device.maxBufferLength-2*guard)return 2;
    auto heapDescriptor=[MTLHeapDescriptor new];heapDescriptor.type=MTLHeapTypePlacement;
    heapDescriptor.storageMode=MTLStorageModePrivate;heapDescriptor.size=heapBytes;
    auto heap=[device newHeapWithDescriptor:heapDescriptor];
    auto initial=[heap newBufferWithLength:heapBytes options:MTLResourceStorageModePrivate offset:0];
    auto complete=[](id<MTLCommandBuffer> commands)->bool {
        if(!commands)return false;[commands commit];[commands waitUntilCompleted];
        if(commands.status==MTLCommandBufferStatusCompleted)return true;
        fprintf(stderr,"Depth storage command: %s\n",commands.error.localizedDescription.UTF8String);return false;
    };
    auto commands=[queue commandBuffer];auto blit=[commands blitCommandEncoder];
    if(!initial || !blit)return 1;
    [blit fillBuffer:initial range:NSMakeRange(0,heapBytes) value:0xa5];[blit endEncoding];
    if(!complete(commands))return 1;
    [initial makeAliasable];
    auto plane=[heap newTextureWithDescriptor:descriptor offset:placement];
    descriptor.pixelFormat=MTLPixelFormatDepth32Float;
    id<MTLTexture> depth=stencil?[device newTextureWithDescriptor:descriptor]:plane;
    descriptor.pixelFormat=MTLPixelFormatRGBA8Unorm;auto color=[device newTextureWithDescriptor:descriptor];
    auto stateDescriptor=[MTLDepthStencilDescriptor new];stateDescriptor.depthCompareFunction=MTLCompareFunctionAlways;
    stateDescriptor.depthWriteEnabled=!stencil;
    if(stencil) {
        auto face=[MTLStencilDescriptor new];face.stencilCompareFunction=MTLCompareFunctionAlways;
        face.depthStencilPassOperation=MTLStencilOperationReplace;
        stateDescriptor.frontFaceStencil=stateDescriptor.backFaceStencil=face;
    }
    auto state=[device newDepthStencilStateWithDescriptor:stateDescriptor];
    if(!plane || !depth || !color || !state)return 1;
    auto pass=[MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture=color;pass.colorAttachments[0].loadAction=MTLLoadActionDontCare;
    pass.colorAttachments[0].storeAction=MTLStoreActionDontCare;
    pass.depthAttachment.texture=depth;pass.depthAttachment.loadAction=clearStorage && !stencil?MTLLoadActionClear:MTLLoadActionDontCare;
    pass.depthAttachment.clearDepth=1.0;
    pass.depthAttachment.storeAction=stencil?MTLStoreActionDontCare:MTLStoreActionStore;
    if(stencil) {
        pass.stencilAttachment.texture=plane;pass.stencilAttachment.loadAction=clearStorage?MTLLoadActionClear:MTLLoadActionDontCare;
        pass.stencilAttachment.clearStencil=0;
        pass.stencilAttachment.storeAction=MTLStoreActionStore;
    }
    commands=[queue commandBuffer];auto encoder=[commands renderCommandEncoderWithDescriptor:pass];
    if(!encoder)return 1;[encoder setRenderPipelineState:pipeline];[encoder setDepthStencilState:state];
    struct Point {unsigned x,y;uint32_t bits;unsigned hits;};
    std::vector<Point> points;
    for(unsigned y=0;y<4;++y)for(unsigned x=0;x<8;++x)points.push_back({x,y,0,0});
    for(unsigned i=0;i<8;++i) {
        const unsigned x=(width-1)*i/7,y=height-1-i%3;
        bool found=false;for(const auto &p:points)found|=p.x==x && p.y==y;
        if(!found)points.push_back({x,y,0,0});
    }
    // Basis and pairwise bit combinations distinguish bank XOR terms from
    // a simple Morton tile; edge points keep stride-dependent terms visible.
    std::vector<unsigned> xs{0,width-1},ys{0,height-1};
    for(unsigned bit=1;bit<width;bit<<=1)xs.push_back(bit);
    for(unsigned bit=1;bit<height;bit<<=1)ys.push_back(bit);
    for(unsigned y:ys)for(unsigned x:xs) {
        bool found=false;for(const auto &p:points)found|=p.x==x && p.y==y;
        if(!found)points.push_back({x,y,0,0});
    }
    // Keep every stencil value distinct from the untouched A5 sentinel,
    // including the larger coordinate bases admitted by this fixture.
    if(points.size()>254){[encoder endEncoding];return 2;}
    NSMutableArray *live=[NSMutableArray new];
    for(unsigned i=0;i<points.size();++i) {
        auto &p=points[i];const float value=stencil?0.5f:float(i+1)/256.0f;
        if(stencil){p.bits=i+1+(i+1>=0xa5);[encoder setStencilReferenceValue:p.bits];}else memcpy(&p.bits,&value,4);
        auto input=[device newBufferWithBytes:&value length:4 options:MTLResourceStorageModeShared];
        if(!input){[encoder endEncoding];return 1;}[live addObject:input];
        [encoder setVertexBuffer:input offset:0 atIndex:0];
        [encoder setScissorRect:MTLScissorRect{p.x,p.y,1,1}];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    }
    [encoder endEncoding];if(!complete(commands))return 1;
    // Alias only after real retirement. The final buffer reads the whole owned
    // heap, including both guards; it never overlaps a live GPU texture access.
    [plane makeAliasable];
    auto raw=[heap newBufferWithLength:heapBytes options:MTLResourceStorageModePrivate offset:0];
    auto readback=[device newBufferWithLength:heapBytes+2*guard options:MTLResourceStorageModeShared];
    if(!raw || !readback.contents)return 1;memset(readback.contents,0xa5,readback.length);
    commands=[queue commandBuffer];blit=[commands blitCommandEncoder];if(!blit)return 1;
    [blit copyFromBuffer:raw sourceOffset:0 toBuffer:readback destinationOffset:guard size:heapBytes];
    [blit endEncoding];if(!complete(commands))return 1;
    const auto *bytes=static_cast<const uint8_t *>(readback.contents);
    for(NSUInteger i=0;i<readback.length;++i) {
        const bool owned=i>=guard+placement && i<guard+placement+allocation.size;
        if(!owned && bytes[i]!=0xa5) {
            fprintf(stderr,"METAL_PLANE_STORAGE_GUARD samples=%u width=%u height=%u byte=%lu allocation=%lu value=%x\n",
                samples,width,height,(unsigned long)i,(unsigned long)allocation.size,bytes[i]);return 1;
        }
    }
    const auto *words=reinterpret_cast<const uint32_t *>(bytes+guard+placement);
    unsigned changed=0,backgroundUnits=0;const unsigned unitBytes=stencil?1u:4u;
    for(NSUInteger i=0;i<allocation.size/unitBytes;++i) {
        const uint32_t value=stencil?bytes[guard+placement+i]:words[i];
        const uint32_t background=clearStorage?(stencil?0u:0x3f800000u):(stencil?0xa5u:0xa5a5a5a5u);
        if(value==background){++backgroundUnits;continue;}
        bool found=false;
        for(auto &p:points)if(value==p.bits) {
            ++p.hits;found=true;
            if(stencil)printf("METAL_STENCIL_ADDRESS x=%u y=%u raw_byte=%lu value=%u\n",p.x,p.y,(unsigned long)i,value);
            else printf("METAL_DEPTH_ADDRESS x=%u y=%u raw_word=%lu bits=%08x\n",p.x,p.y,(unsigned long)i,value);
            break;
        }
        if(!found){fprintf(stderr,"Unexpected plane storage unit=%lu bits=%08x\n",(unsigned long)i,value);return 1;}
        ++changed;
    }
    for(const auto &p:points)if(p.hits!=samples) {
        fprintf(stderr,"Depth storage coverage x=%u y=%u hits=%u expected=%u\n",p.x,p.y,p.hits,samples);return 1;
    }
    printf("METAL_PLANE_PLACEMENT aspect=%s offset=%lu allocation=%lu guards=pass\n",
        stencil?"S8":"D32",(unsigned long)placement,(unsigned long)allocation.size);
    if(stencil)printf("METAL_STENCIL_STORAGE samples=%u width=%u height=%u allocation=%lu points=%lu changed_bytes=%u guards=pass aliases=after-retirement\n",
        samples,width,height,(unsigned long)allocation.size,(unsigned long)points.size(),changed);
    else printf("METAL_DEPTH_STORAGE samples=%u width=%u height=%u allocation=%lu points=%lu changed_words=%u guards=pass aliases=after-retirement\n",
        samples,width,height,(unsigned long)allocation.size,(unsigned long)points.size(),changed);
    if(clearStorage)printf("METAL_PLANE_CLEAR aspect=%s owned_units=%lu initialized_units=%u point_units=%u guards=pass\n",
        stencil?"S8":"D32",(unsigned long)(allocation.size/unitBytes),backgroundUnits,changed);
    (void)live;return 0;
}
