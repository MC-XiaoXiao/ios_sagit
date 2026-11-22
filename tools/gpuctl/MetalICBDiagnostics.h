// SPDX-License-Identifier: BSD-2-Clause
#pragma once

static int indirectCommandBufferTest(id<MTLDevice> device) {
    auto failed=[](const char *phase,id<MTLCommandBuffer> commands=nil) {
        fprintf(stderr,"ICB phase=%s status=%lu code=%ld error=%s\n",phase,(unsigned long)commands.status,
            (long)commands.error.code,commands.error.localizedDescription.UTF8String ?: "-");
        return 1;
    };
    NSError *error=nil;
    auto library=diagnosticLibrary(device);
    auto queue=[device newCommandQueue];
    auto pd=[MTLRenderPipelineDescriptor new];
    pd.vertexFunction=[library newFunctionWithName:@"position"];
    pd.fragmentFunction=[library newFunctionWithName:@"color"];
    pd.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;pd.supportIndirectCommandBuffers=YES;
    auto pipeline=[device newRenderPipelineStateWithDescriptor:pd error:&error];
    auto cd=[MTLComputePipelineDescriptor new];cd.computeFunction=[library newFunctionWithName:@"add"];
    cd.supportIndirectCommandBuffers=YES;
    auto computePipeline=[device newComputePipelineStateWithDescriptor:cd options:MTLPipelineOptionNone reflection:nullptr error:&error];
    if(!library || !queue || !pipeline.supportIndirectCommandBuffers || !computePipeline.supportIndirectCommandBuffers ||
        ![device respondsToSelector:@selector(newIndirectCommandBufferWithDescriptor:maxCommandCount:options:)]) {
        fprintf(stderr,"ICB pipeline setup failed: %s\n",error.localizedDescription.UTF8String ?: "-");return 1;
    }

    auto rd=[MTLIndirectCommandBufferDescriptor new];
    rd.commandTypes=MTLIndirectCommandTypeDraw|MTLIndirectCommandTypeDrawIndexed;
    rd.inheritBuffers=NO;rd.inheritPipelineState=NO;rd.maxVertexBufferBindCount=1;
    auto source=[device newIndirectCommandBufferWithDescriptor:rd maxCommandCount:4 options:MTLResourceStorageModePrivate];
    auto copied=[device newIndirectCommandBufferWithDescriptor:rd maxCommandCount:4 options:MTLResourceStorageModeShared];
    if(source.size!=4 || copied.size!=4 || source.device!=device || copied.device!=device)return failed("render-table");
    auto quad=[&](float left,float right) {
        const float p[]={left,-1,0,1, right,-1,0,1, left,1,0,1,
            right,-1,0,1, right,1,0,1, left,1,0,1};
        return [device newBufferWithBytes:p length:sizeof(p) options:MTLResourceStorageModeShared];
    };
    const uint16_t indexValues[]={0,1,2,3,4,5};
    auto left=quad(-1,0),right=quad(0,1);
    auto indices=[device newBufferWithBytes:indexValues length:sizeof(indexValues) options:MTLResourceStorageModeShared];
    auto leftCommand=[source indirectRenderCommandAtIndex:0],rightCommand=[source indirectRenderCommandAtIndex:1];
    if(!left || !right || !indices || !leftCommand || !rightCommand)return failed("render-resources");
    [leftCommand setRenderPipelineState:pipeline];[leftCommand setVertexBuffer:left offset:0 atIndex:0];
    [leftCommand drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6 instanceCount:1 baseInstance:0];
    [rightCommand setRenderPipelineState:pipeline];[rightCommand setVertexBuffer:right offset:0 atIndex:0];
    [rightCommand drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:6 indexType:MTLIndexTypeUInt16
        indexBuffer:indices indexBufferOffset:0 instanceCount:1 baseVertex:0 baseInstance:0];
    MTLIndirectCommandBufferExecutionRange selection={1,2};
    auto rangeUpload=[device newBufferWithBytes:&selection length:sizeof(selection) options:MTLResourceStorageModeShared];
    auto range=[device newBufferWithLength:16 options:MTLResourceStorageModePrivate];
    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:64 height:16 mipmapped:NO];
    td.storageMode=MTLStorageModeShared;td.usage=MTLTextureUsageRenderTarget;
    auto texture=[device newTextureWithDescriptor:td];
    if(!rangeUpload || !range || !texture)return failed("render-range-resources");
    auto encodePass=[&](id<MTLCommandBuffer> buffer) {
        auto descriptor=[MTLRenderPassDescriptor renderPassDescriptor];
        descriptor.colorAttachments[0].texture=texture;descriptor.colorAttachments[0].storeAction=MTLStoreActionStore;
        descriptor.colorAttachments[0].loadAction=MTLLoadActionClear;descriptor.colorAttachments[0].clearColor=MTLClearColorMake(0,0,0,1);
        auto encoder=[buffer renderCommandEncoderWithDescriptor:descriptor];
        [encoder useResource:left usage:MTLResourceUsageRead stages:MTLRenderStageVertex];
        [encoder useResource:right usage:MTLResourceUsageRead stages:MTLRenderStageVertex];
        [encoder useResource:indices usage:MTLResourceUsageRead stages:MTLRenderStageVertex];
        return encoder;
    };
    auto checkPixels=[&](bool drawLeft,bool drawRight) {
        uint8_t pixels[64*16*4];
        [texture getBytes:pixels bytesPerRow:256 fromRegion:MTLRegionMake2D(0,0,64,16) mipmapLevel:0];
        for(unsigned i=0;i<64*16;++i) {
            bool expected=(i%64<32)?drawLeft:drawRight;
            const auto *pixel=pixels+4*i;
            if(pixel[0]!=(expected?64:0) || pixel[1]!=(expected?128:0) || pixel[2]!=(expected?191:0) || pixel[3]!=255) {
                fprintf(stderr,"ICB render at %u,%u returned %u,%u,%u,%u\n",i%64,i/64,pixel[0],pixel[1],pixel[2],pixel[3]);return false;
            }
        }
        return true;
    };
    auto first=[queue commandBuffer];
    auto blit=[first blitCommandEncoder];if(!blit)return failed("blit",first);
    [blit fillBuffer:range range:NSMakeRange(0,16) value:0xa5];
    [blit copyFromBuffer:rangeUpload sourceOffset:0 toBuffer:range destinationOffset:4 size:sizeof(selection)];
    [blit copyIndirectCommandBuffer:source sourceRange:NSMakeRange(0,2) destination:copied destinationIndex:1];
    [blit resetCommandsInBuffer:copied withRange:NSMakeRange(2,1)];
    [blit optimizeIndirectCommandBuffer:copied withRange:NSMakeRange(1,2)];[blit endEncoding];
    auto render=encodePass(first);if(!render)return failed("private-range-pass",first);
    [render executeCommandsInBuffer:copied indirectBuffer:range indirectBufferOffset:4];[render endEncoding];
    if(!completed(first) || !checkPixels(true,false))return failed("private-range-render",first);
    auto second=[queue commandBuffer];render=encodePass(second);if(!render)return failed("indexed-pass",second);
    [render executeCommandsInBuffer:source withRange:NSMakeRange(1,1)];[render endEncoding];
    if(!completed(second) || !checkPixels(false,true))return failed("indexed-render",second);
    [rightCommand reset];
    [source resetWithRange:NSMakeRange(0,1)];
    auto empty=[queue commandBuffer];render=encodePass(empty);if(!render)return failed("empty-pass",empty);
    [render executeCommandsInBuffer:source withRange:NSMakeRange(0,4)];[render endEncoding];
    if(!completed(empty) || !checkPixels(false,false))return failed("reset-empty-render",empty);

    auto kd=[MTLIndirectCommandBufferDescriptor new];
    kd.commandTypes=MTLIndirectCommandTypeConcurrentDispatch;
    kd.inheritPipelineState=YES;kd.inheritBuffers=NO;kd.maxKernelBufferBindCount=2;
    auto kernels=[device newIndirectCommandBufferWithDescriptor:kd maxCommandCount:4 options:MTLResourceStorageModePrivate];
    auto input=[device newBufferWithLength:128*4 options:MTLResourceStorageModeShared];
    auto output=[device newBufferWithLength:128*4 options:MTLResourceStorageModeShared];
    if(kernels.size!=4 || !input.contents || !output.contents)return failed("compute-resources");
    auto *values=static_cast<uint32_t *>(input.contents);
    for(unsigned i=0;i<128;++i)values[i]=i*17;
    memset(output.contents,0x5a,output.length);
    for(unsigned i=0;i<2;++i) {
        auto record=[kernels indirectComputeCommandAtIndex:i+1];if(!record)return failed("compute-slot");
        [record setKernelBuffer:input offset:i*64*4 atIndex:0];[record setKernelBuffer:output offset:i*64*4 atIndex:1];
        if(i)[record setBarrier];
        [record concurrentDispatchThreadgroups:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
    }
    auto dispatch=[queue commandBuffer];auto compute=[dispatch computeCommandEncoder];if(!compute)return failed("compute-encoder",dispatch);
    [compute setComputePipelineState:computePipeline];[compute useResource:input usage:MTLResourceUsageRead];
    [compute useResource:output usage:MTLResourceUsageWrite];
    [compute executeCommandsInBuffer:kernels withRange:NSMakeRange(1,3)];[compute endEncoding];
    if(!completed(dispatch))return failed("compute-dispatch",dispatch);
    const auto *observed=static_cast<const uint32_t *>(output.contents);
    for(unsigned i=0;i<128;++i)if(observed[i]!=values[i]+7) {
        fprintf(stderr,"ICB compute mismatch at %u: %u\n",i,observed[i]);return 1;
    }

    auto rejected=[queue commandBuffer];
    compute=[rejected computeCommandEncoder];if(!compute)return failed("range-negative-encoder",rejected);
    [compute executeCommandsInBuffer:kernels withRange:NSMakeRange(3,2)];[compute endEncoding];
    [rejected commit];[rejected waitUntilCompleted];
    if(rejected.status!=MTLCommandBufferStatusError || rejected.error.code!=MTLCommandBufferErrorInvalidResource)
        return failed("reject-range",rejected);
    puts("CPU indirect command buffers: GPU render and compute readback, private execution range, copy/reset and bounds passed");
    return 0;
}

static int gpuIndirectCommandBufferTest(id<MTLDevice> device) {
    NSError *error=nil;
    // Apple's A9 AIR intrinsic signatures and the static argument layout
    // are exercised by the production raw AIR loader and A540 compiler.
    static const char source[]=R"AIR(
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f16:16:16-f32:32:32-v96:128:128-n8:16:32"
target triple = "air64-apple-ios13.0.0"

%Resources = type {ptr addrspace(1),ptr addrspace(1),ptr addrspace(1),ptr addrspace(1),i32}

define void @encode_commands(ptr addrspace(2) readonly %resources, ptr addrspace(1) %report) {
entry:
  %renderICB = load ptr addrspace(1), ptr addrspace(2) %resources, align 8
  %computeICBSlot = getelementptr %Resources, ptr addrspace(2) %resources, i32 0, i32 1
  %computeICB = load ptr addrspace(1), ptr addrspace(2) %computeICBSlot, align 8
  %renderPipelineSlot = getelementptr %Resources, ptr addrspace(2) %resources, i32 0, i32 2
  %renderPipeline = load ptr addrspace(1), ptr addrspace(2) %renderPipelineSlot, align 8
  %computePipelineSlot = getelementptr %Resources, ptr addrspace(2) %resources, i32 0, i32 3
  %computePipeline = load ptr addrspace(1), ptr addrspace(2) %computePipelineSlot, align 8
  %indexSlot = getelementptr %Resources, ptr addrspace(2) %resources, i32 0, i32 4
  %index = load i32, ptr addrspace(2) %indexSlot, align 4
  call void @air.set_pipeline_state_render_command(ptr addrspace(1) %renderICB,i32 %index,ptr addrspace(1) %renderPipeline)
  call void @air.draw_primitives_render_command(ptr addrspace(1) %renderICB,i32 %index,i32 3,i32 0,i32 6,i32 1,i32 0)
  call void @air.set_pipeline_state_compute_command(ptr addrspace(1) %computeICB,i32 %index,ptr addrspace(1) %computePipeline)
  call void @air.concurrent_dispatch_threadgroups_compute_command(ptr addrspace(1) %computeICB,i32 %index,<3 x i32> <i32 1,i32 1,i32 1>,<3 x i32> <i32 64,i32 1,i32 1>)
  %renderSize = call i32 @air.get_size_command_buffer(ptr addrspace(1) %renderICB)
  %computeSize = call i32 @air.get_size_command_buffer(ptr addrspace(1) %computeICB)
  store i32 %renderSize, ptr addrspace(1) %report, align 4
  %second = getelementptr i32, ptr addrspace(1) %report, i32 1
  store i32 %computeSize, ptr addrspace(1) %second, align 4
  ret void
}

declare void @air.set_pipeline_state_render_command(ptr addrspace(1),i32,ptr addrspace(1))
declare void @air.set_pipeline_state_compute_command(ptr addrspace(1),i32,ptr addrspace(1))
declare void @air.draw_primitives_render_command(ptr addrspace(1),i32,i32,i32,i32,i32,i32)
declare void @air.concurrent_dispatch_threadgroups_compute_command(ptr addrspace(1),i32,<3 x i32>,<3 x i32>)
declare i32 @air.get_size_command_buffer(ptr addrspace(1))

!air.kernel = !{!0}
!air.version = !{!10}
!air.language_version = !{!11}
!0 = !{ptr @encode_commands,!1,!2}
!1 = !{}
!2 = !{!3,!9}
!3 = !{i32 0,!"air.indirect_buffer",!"air.buffer_size",i32 40,!"air.location_index",i32 0,i32 1,!"air.read",!"air.address_space",i32 2,!"air.struct_type_info",!4,!"air.arg_type_size",i32 40,!"air.arg_type_align_size",i32 8,!"air.arg_type_name",!"Resources",!"air.arg_name",!"resources"}
!4 = !{i32 0,i32 8,i32 0,!"command_buffer",!"renderICB",!"air.indirect_argument",!5,i32 8,i32 8,i32 0,!"command_buffer",!"computeICB",!"air.indirect_argument",!6,i32 16,i32 8,i32 0,!"render_pipeline_state",!"renderPipeline",!"air.indirect_argument",!7,i32 24,i32 8,i32 0,!"compute_pipeline_state",!"computePipeline",!"air.indirect_argument",!8,i32 32,i32 4,i32 0,!"uint",!"index",!"air.indirect_argument",!12}
!5 = !{i32 0,!"air.command_buffer",!"air.location_index",i32 0,i32 1,!"air.arg_type_name",!"command_buffer",!"air.arg_name",!"renderICB"}
!6 = !{i32 1,!"air.command_buffer",!"air.location_index",i32 1,i32 1,!"air.arg_type_name",!"command_buffer",!"air.arg_name",!"computeICB"}
!7 = !{i32 2,!"air.render_pipeline_state",!"air.location_index",i32 2,i32 1,!"air.arg_type_name",!"render_pipeline_state",!"air.arg_name",!"renderPipeline"}
!8 = !{i32 3,!"air.compute_pipeline_state",!"air.location_index",i32 3,i32 1,!"air.arg_type_name",!"compute_pipeline_state",!"air.arg_name",!"computePipeline"}
!9 = !{i32 1,!"air.buffer",!"air.buffer_size",i32 8,!"air.location_index",i32 1,i32 1,!"air.write",!"air.address_space",i32 1,!"air.arg_type_size",i32 4,!"air.arg_type_align_size",i32 4,!"air.arg_type_name",!"uint",!"air.arg_name",!"report"}
!10 = !{i32 2,i32 2,i32 0}
!11 = !{!"Metal",i32 2,i32 2,i32 0}
!12 = !{i32 4,!"air.indirect_constant",!"air.location_index",i32 4,i32 1,!"air.arg_type_name",!"uint",!"air.arg_name",!"index"}
)AIR";
    auto data=dispatch_data_create(source,sizeof(source)-1,dispatch_get_global_queue(0,0),^{});
    auto library=[device newLibraryWithData:data error:&error];
    auto function=[library newFunctionWithName:@"encode_commands"];
    auto producer=[device newComputePipelineStateWithFunction:function error:&error];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    MTLArgument *reflection=nil;
    auto arguments=[function newArgumentEncoderWithBufferIndex:0 reflection:&reflection];
#pragma clang diagnostic pop
    auto fields=reflection.bufferStructType.members;
    if(!producer || arguments.encodedLength!=40 || fields.count!=5 ||
        fields[0].dataType!=MTLDataTypeIndirectCommandBuffer || fields[1].dataType!=MTLDataTypeIndirectCommandBuffer ||
        fields[2].dataType!=MTLDataTypeRenderPipeline || fields[3].dataType!=MTLDataTypeComputePipeline) {
        fprintf(stderr,"GPU ICB compiler/reflection: %s\n",error.localizedDescription.UTF8String ?: "-");
        return 1;
    }

    auto diagnostic=diagnosticLibrary(device);
    auto rd=[MTLRenderPipelineDescriptor new];
    rd.vertexFunction=[diagnostic newFunctionWithName:@"position"];
    rd.fragmentFunction=[diagnostic newFunctionWithName:@"color"];
    rd.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;
    rd.supportIndirectCommandBuffers=YES;
    auto renderPipeline=[device newRenderPipelineStateWithDescriptor:rd error:&error];
    auto cd=[MTLComputePipelineDescriptor new];
    cd.computeFunction=[diagnostic newFunctionWithName:@"add"];
    cd.supportIndirectCommandBuffers=YES;
    auto computePipeline=[device newComputePipelineStateWithDescriptor:cd options:MTLPipelineOptionNone
        reflection:nullptr error:&error];
    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:16 height:16 mipmapped:NO];
    td.usage=MTLTextureUsageRenderTarget;
    td.storageMode=MTLStorageModeShared;
    auto target=[device newTextureWithDescriptor:td];
    auto renderICBD=[MTLIndirectCommandBufferDescriptor new];
    renderICBD.commandTypes=MTLIndirectCommandTypeDraw;
    renderICBD.inheritBuffers=YES;
    renderICBD.inheritPipelineState=NO;
    renderICBD.maxKernelThreadgroupMemoryBindCount=31;
    auto computeICBD=[MTLIndirectCommandBufferDescriptor new];
    computeICBD.commandTypes=MTLIndirectCommandTypeConcurrentDispatch;
    computeICBD.inheritBuffers=YES;
    computeICBD.inheritPipelineState=NO;
    computeICBD.maxKernelThreadgroupMemoryBindCount=31;
    auto queue=[device newCommandQueue];
    const float quad[]={-1,-1,0,1,1,-1,0,1,-1,1,0,1,1,-1,0,1,1,1,0,1,-1,1,0,1};
    auto positions=[device newBufferWithBytes:quad length:sizeof(quad) options:MTLResourceStorageModeShared];
    auto table=[device newBufferWithLength:arguments.encodedLength options:MTLResourceStorageModeShared];
    auto report=[device newBufferWithLength:16 options:MTLResourceStorageModeShared];
    auto input=[device newBufferWithLength:64*4 options:MTLResourceStorageModeShared];
    auto output=[device newBufferWithLength:65*4 options:MTLResourceStorageModeShared];
    if(!renderPipeline || !computePipeline || !target || !positions || !table || !report || !input || !output || !queue) {
        fprintf(stderr,"GPU ICB setup: %s\n",error.localizedDescription.UTF8String ?: "-");
        return 1;
    }
    auto values=static_cast<uint32_t *>(input.contents);
    for(unsigned i=0;i<64;++i)values[i]=27*i+5;
    [arguments setArgumentBuffer:table offset:0];
    auto index=static_cast<uint32_t *>([arguments constantDataAtIndex:4]);
    if(!index)return 1;

    auto produce=[&](id<MTLCommandBuffer> command,id<MTLIndirectCommandBuffer> renderICB,id<MTLIndirectCommandBuffer> computeICB) {
        auto encoder=[command computeCommandEncoder];
        if(!encoder)return false;
        [encoder setComputePipelineState:producer];
        [encoder setBuffer:table offset:0 atIndex:0];
        [encoder setBuffer:report offset:0 atIndex:1];
        [encoder useResource:renderICB usage:MTLResourceUsageWrite];
        [encoder useResource:computeICB usage:MTLResourceUsageWrite];
        [encoder dispatchThreadgroups:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(1,1,1)];
        [encoder endEncoding];
        return true;
    };
    auto replay=[&](id<MTLCommandBuffer> command,id<MTLIndirectCommandBuffer> renderICB,id<MTLIndirectCommandBuffer> computeICB) {
        auto renderPass=[MTLRenderPassDescriptor renderPassDescriptor];
        renderPass.colorAttachments[0].texture=target;
        renderPass.colorAttachments[0].loadAction=MTLLoadActionClear;
        renderPass.colorAttachments[0].clearColor=MTLClearColorMake(0,0,0,1);
        renderPass.colorAttachments[0].storeAction=MTLStoreActionStore;
        auto render=[command renderCommandEncoderWithDescriptor:renderPass];
        if(!render)return false;
        [render setVertexBuffer:positions offset:0 atIndex:0];
        [render executeCommandsInBuffer:renderICB withRange:NSMakeRange(0,renderICB.size)];
        [render endEncoding];
        auto compute=[command computeCommandEncoder];
        if(!compute)return false;
        [compute setBuffer:input offset:0 atIndex:0];
        [compute setBuffer:output offset:0 atIndex:1];
        [compute executeCommandsInBuffer:computeICB withRange:NSMakeRange(0,computeICB.size)];
        [compute endEncoding];
        return true;
    };
    auto verify=[&](bool expected) {
        const auto *sizes=static_cast<const uint32_t *>(report.contents);
        const auto *result=static_cast<const uint32_t *>(output.contents);
        if(sizes[0]!=4 || sizes[1]!=3 || sizes[2]!=0x5a5a5a5a || sizes[3]!=0x5a5a5a5a ||
            result[64]!=0x5a5a5a5a) {
            fprintf(stderr,"GPU ICB report counts=%u,%u guards=%08x,%08x,%08x\n",
                sizes[0],sizes[1],sizes[2],sizes[3],result[64]);
            return false;
        }
        for(unsigned i=0;i<64;++i) {
            const auto wanted=expected?values[i]+7:0x5a5a5a5a;
            if(result[i]!=wanted) {
                fprintf(stderr,"GPU ICB compute [%u] expected=%08x actual=%08x\n",i,wanted,result[i]);
                return false;
            }
        }
        uint8_t pixels[16*16*4];
        [target getBytes:pixels bytesPerRow:64 fromRegion:MTLRegionMake2D(0,0,16,16) mipmapLevel:0];
        const uint8_t drawn[]={64,128,191,255},empty[]={0,0,0,255};
        for(unsigned i=0;i<16*16;++i) {
            const auto *pixel=pixels+4*i;
            if(memcmp(pixel,expected?drawn:empty,4)) {
                fprintf(stderr,"GPU ICB render [%u,%u] = %u,%u,%u,%u\n",
                    i%16,i/16,pixel[0],pixel[1],pixel[2],pixel[3]);
                return false;
            }
        }
        return true;
    };
    for(unsigned pass=0;pass<2;++pass) {
        auto renderICB=[device newIndirectCommandBufferWithDescriptor:renderICBD maxCommandCount:4 options:MTLResourceStorageModePrivate];
        auto computeICB=[device newIndirectCommandBufferWithDescriptor:computeICBD maxCommandCount:3 options:MTLResourceStorageModePrivate];
        if(!renderICB || !computeICB)return 1;
        @try {
            if(pass==0) {
                [arguments setIndirectCommandBuffer:renderICB atIndex:0];
                [arguments setIndirectCommandBuffer:computeICB atIndex:1];
                [arguments setRenderPipelineState:renderPipeline atIndex:2];
                [arguments setComputePipelineState:computePipeline atIndex:3];
            } else {
                const id<MTLIndirectCommandBuffer> icbs[]={renderICB,computeICB};
                const id<MTLRenderPipelineState> renders[]={renderPipeline};
                const id<MTLComputePipelineState> computes[]={computePipeline};
                [arguments setIndirectCommandBuffers:icbs withRange:NSMakeRange(0,2)];
                [arguments setRenderPipelineStates:renders withRange:NSMakeRange(2,1)];
                [arguments setComputePipelineStates:computes withRange:NSMakeRange(3,1)];
            }
        } @catch(NSException *exception) {
            fprintf(stderr,"GPU ICB argument binding failed in pass %u: %s\n",pass,
                exception.reason.UTF8String ?: "-");
            return 1;
        }
        memset(output.contents,0x5a,output.length);
        memset(report.contents,0x5a,report.length);
        *index=pass+1;
        auto command=[queue commandBuffer];
        if(!produce(command,renderICB,computeICB) || !replay(command,renderICB,computeICB) ||
            !completed(command) || !verify(true)) {
            fprintf(stderr,"GPU ICB production/replay failed in pass %u\n",pass);
            return 1;
        }
        if(!pass)continue;

        auto renderCopy=[device newIndirectCommandBufferWithDescriptor:renderICBD maxCommandCount:4 options:MTLResourceStorageModeShared];
        auto computeCopy=[device newIndirectCommandBufferWithDescriptor:computeICBD maxCommandCount:3 options:MTLResourceStorageModeShared];
        auto copied=[queue commandBuffer];
        auto blit=[copied blitCommandEncoder];
        if(!renderCopy || !computeCopy || !blit)return 1;
        [blit copyIndirectCommandBuffer:renderICB sourceRange:NSMakeRange(0,renderICB.size) destination:renderCopy destinationIndex:0];
        [blit copyIndirectCommandBuffer:computeICB sourceRange:NSMakeRange(0,computeICB.size) destination:computeCopy destinationIndex:0];
        [blit endEncoding];
        memset(output.contents,0x5a,output.length);
        if(!replay(copied,renderCopy,computeCopy) || !completed(copied) || !verify(true)) {
            fprintf(stderr,"GPU ICB copy failed\n");
            return 1;
        }

        auto bounds=[queue commandBuffer];
        auto reset=[bounds blitCommandEncoder];
        if(!reset)return 1;
        [reset resetCommandsInBuffer:renderICB withRange:NSMakeRange(0,renderICB.size)];
        [reset resetCommandsInBuffer:computeICB withRange:NSMakeRange(0,computeICB.size)];
        [reset endEncoding];
        *index=UINT32_MAX;
        memset(output.contents,0x5a,output.length);
        if(!produce(bounds,renderICB,computeICB) || !replay(bounds,renderICB,computeICB) ||
            !completed(bounds) || !verify(false)) {
            fprintf(stderr,"GPU ICB reset or bounds validation failed\n");
            return 1;
        }

        // The argument descriptor is CPU writable. Only bytes that still
        // match a live typed binding may authorize a GPU pipeline.
        auto bytes=static_cast<uint8_t *>(table.contents);
        bytes[fields[2].offset+4]=1;
        *index=1;
        auto rejected=[queue commandBuffer];
        if(!produce(rejected,renderICB,computeICB))return 1;
        [rejected commit];[rejected waitUntilCompleted];
        if(rejected.status!=MTLCommandBufferStatusError ||
            rejected.error.code!=MTLCommandBufferErrorInvalidResource)return 1;

        [arguments setRenderPipelineState:nil atIndex:2];
        memset(report.contents,0x5a,report.length);
        auto missing=[queue commandBuffer];
        if(!produce(missing,renderICB,computeICB) || !replay(missing,renderICB,computeICB))return 1;
        [missing commit];[missing waitUntilCompleted];
        const auto *sizes=static_cast<const uint32_t *>(report.contents);
        if(missing.status!=MTLCommandBufferStatusError ||
            missing.error.code!=MTLCommandBufferErrorInvalidResource || sizes[0]!=4 || sizes[1]!=3) {
            fprintf(stderr,"GPU ICB replay accepted a record without a pipeline\n");
            return 1;
        }
    }
    puts("GPU indirect command buffers: six argument setters, A540 draw and dispatch, size, copy/reset, index and token guards passed");
    return 0;
}
