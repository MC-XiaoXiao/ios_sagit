// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#import <CommonCrypto/CommonDigest.h>
#include <vector>

static int computeStageInputStockTest(id<MTLDevice> device,const char *libraryPath) {
    NSString *path=[NSString stringWithUTF8String:libraryPath];
    if(!path.length)return 1;
    NSError *error=nil;
    auto library=[device newLibraryWithURL:[NSURL fileURLWithPath:path] error:&error];
    auto constants=[MTLFunctionConstantValues new];
    const bool morphNormals=false;
    [constants setConstantValue:&morphNormals type:MTLDataTypeBool atIndex:10];
    auto function=[library newFunctionWithName:@"copy_indexed_u32_generic" constantValues:constants error:&error];
    auto inputs=[MTLStageInputOutputDescriptor stageInputOutputDescriptor];
    inputs.attributes[0].bufferIndex=7;inputs.attributes[0].format=MTLAttributeFormatFloat3;
    inputs.layouts[7].stride=3*sizeof(float);inputs.layouts[7].stepRate=1;
    inputs.layouts[7].stepFunction=MTLStepFunctionThreadPositionInGridXIndexed;
    inputs.indexBufferIndex=5;inputs.indexType=MTLIndexTypeUInt32;
    auto descriptor=[MTLComputePipelineDescriptor new];
    descriptor.computeFunction=function;descriptor.stageInputDescriptor=inputs;
    auto pipeline=function?[device newComputePipelineStateWithDescriptor:descriptor options:MTLPipelineOptionNone
        reflection:nullptr error:&error]:nil;
    if(!pipeline) {
        fprintf(stderr,"Stock VFX stage-in pipeline: %s\n",error.localizedDescription.UTF8String ?: "-");return 1;
    }
    float source[24];for(unsigned i=0;i<24;++i)source[i]=float(i+100);
    const uint32_t indices[]={7,6,5,4,3,2,1,0},remap[]={1,0,2};
    struct {float weight,positionWeight;uint32_t maxIndex;} uniforms{1,1,3};
    auto input=[device newBufferWithBytes:source length:sizeof(source) options:MTLResourceStorageModeShared];
    auto index=[device newBufferWithBytes:indices length:sizeof(indices) options:MTLResourceStorageModeShared];
    auto map=[device newBufferWithBytes:remap length:sizeof(remap) options:MTLResourceStorageModeShared];
    auto output=[device newBufferWithLength:12*sizeof(float) options:MTLResourceStorageModeShared];
    auto queue=[device newCommandQueue];
    if(!input || !index || !map || !output.contents || !queue)return 1;
    memset(output.contents,0xa5,output.length);
    auto command=[queue commandBuffer];auto compute=[command computeCommandEncoder];if(!compute)return 1;
    [compute setComputePipelineState:pipeline];
    [compute setBuffer:input offset:0 atIndex:7];[compute setBuffer:index offset:0 atIndex:5];
    [compute setBuffer:map offset:0 atIndex:2];[compute setBuffer:output offset:0 atIndex:0];
    [compute setBytes:&uniforms length:sizeof(uniforms) atIndex:3];
    [compute setStageInRegion:MTLRegionMake1D(1,3)];
    [compute dispatchThreadgroups:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(4,1,1)];
    [compute endEncoding];
    if(!completed(command))return 1;
    const auto *result=static_cast<const float *>(output.contents);
    for(unsigned i=0;i<3;++i)if(memcmp(result+remap[i]*3,source+indices[i+1]*3,3*sizeof(float))) {
        fprintf(stderr,"Stock VFX stage-in value mismatch thread=%u\n",i);return 1;
    }
    const auto *words=static_cast<const uint32_t *>(output.contents);
    for(unsigned i=9;i<12;++i)if(words[i]!=0xa5a5a5a5u)return 1;
    puts("STOCK_COMPUTE_STAGE_INPUT copy_indexed_u32_generic readback=pass");
    return 0;
}

static int computeStageInputTest(id<MTLDevice> device) {
    static constexpr char air[]=R"AIR(
target datalayout = "e-p:64:64-i64:64-n8:16:32:64"
target triple = "air64-apple-ios13.0.0"
define void @stage_input_read(<3 x float> %position, ptr addrspace(1) %out, i32 %thread) {
    %x = extractelement <3 x float> %position, i32 0
    %y = extractelement <3 x float> %position, i32 1
    %sum = fadd float %x, %y
    %ptr = getelementptr float, ptr addrspace(1) %out, i32 %thread
    store float %sum, ptr addrspace(1) %ptr
    ret void
}
!air.version = !{!0}
!0 = !{i32 2, i32 2, i32 0}
!air.kernel = !{!1}
!1 = !{ptr @stage_input_read, !2, !3}
!2 = !{}
!3 = !{!4,!5,!6}
!4 = !{i32 0, !"air.stage_in", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"float3"}
!5 = !{i32 1, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_name", !"float"}
!6 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint"}
)AIR";
    static constexpr char name[]="stage_input_read";
    // Construct the one-entry, checked portable AIR archive consumed by the
    // public lazy MTLB loader, with the actual per-module SHA-256.
    std::vector<uint8_t> archive(96);
    const auto append=[&](const void *data,size_t bytes) {
        const auto *first=static_cast<const uint8_t *>(data);
        archive.insert(archive.end(),first,first+bytes);
    };
    const auto store=[&](size_t offset,uint64_t value,size_t bytes) {
        for(size_t i=0;i<bytes;++i)archive[offset+i]=uint8_t(value>>(8*i));
    };
    const auto tag=[&](const char *key,const void *value,uint16_t size) {
        append(key,4);uint8_t count[]={uint8_t(size),uint8_t(size>>8)};
        append(count,sizeof(count));append(value,size);
    };
    const uint8_t kind=2,offsets[24]={},metadata[4]={};
    uint8_t hash[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(air,CC_LONG(sizeof(air)-1),hash);
    tag("NAME",name,sizeof(name));tag("TYPE",&kind,1);tag("OFFT",offsets,sizeof(offsets));tag("HASH",hash,sizeof(hash));
    append("ENDT",4);
    const size_t metadataOffset=archive.size(),airOffset=metadataOffset+2*sizeof(metadata);
    append(metadata,sizeof(metadata));append(metadata,sizeof(metadata));append(air,sizeof(air)-1);
    memcpy(archive.data(),"MTLB",4);archive[6]=2;
    store(16,archive.size(),8);store(24,88,8);store(32,metadataOffset-92,8);
    store(40,metadataOffset,8);store(48,sizeof(metadata),8);
    store(56,metadataOffset+sizeof(metadata),8);store(64,sizeof(metadata),8);
    store(72,airOffset,8);store(80,sizeof(air)-1,8);
    store(88,1,4);store(92,metadataOffset-92,4);

    NSError *error=nil;
    auto data=dispatch_data_create(archive.data(),archive.size(),dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0),DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    auto library=[device newLibraryWithData:data error:&error];
    auto function=[library newFunctionWithName:@"stage_input_read"];
    if(!function || function.functionType!=MTLFunctionTypeKernel) {
        fprintf(stderr,"Stage-in library: %s\n",error.localizedDescription.UTF8String ?: "-");return 1;
    }
    auto inputs=[MTLStageInputOutputDescriptor stageInputOutputDescriptor];
    inputs.attributes[0].bufferIndex=7;inputs.attributes[0].format=MTLAttributeFormatFloat3;inputs.attributes[0].offset=4;
    inputs.layouts[7].stride=16;inputs.layouts[7].stepRate=1;inputs.layouts[7].stepFunction=MTLStepFunctionThreadPositionInGridX;
    auto descriptor=[MTLComputePipelineDescriptor new];
    descriptor.computeFunction=function;descriptor.stageInputDescriptor=inputs;
    auto direct=[device newComputePipelineStateWithDescriptor:descriptor options:MTLPipelineOptionNone reflection:nullptr error:&error];
    inputs.layouts[7].stepFunction=MTLStepFunctionThreadPositionInGridXIndexed;
    inputs.indexBufferIndex=5;inputs.indexType=MTLIndexTypeUInt32;
    descriptor.stageInputDescriptor=inputs;
    auto indexed=[device newComputePipelineStateWithDescriptor:descriptor options:MTLPipelineOptionNone reflection:nullptr error:&error];
    NSString *produce=@"#include <metal_stdlib>\nusing namespace metal;\n"
        "kernel void produce_stage_region(device uint *out [[buffer(0)]]) {"
        "out[1]=3u;out[2]=0u;out[3]=0u;out[4]=3u;out[5]=1u;out[6]=1u;}";
    auto producerLibrary=[device newLibraryWithSource:produce options:nil error:&error];
    auto producer=[device newComputePipelineStateWithFunction:[producerLibrary newFunctionWithName:@"produce_stage_region"] error:&error];
    if(!direct || !indexed || !producer) {
        fprintf(stderr,"Stage-in pipelines: %s\n",error.localizedDescription.UTF8String ?: "-");return 1;
    }

    float vertices[32]{};
    const uint32_t indices[]={7,6,5,4,3,2,1,0};
    for(unsigned i=0;i<8;++i){vertices[i*4+1]=float(i);vertices[i*4+2]=float(i)*4.0f;}
    auto input=[device newBufferWithBytes:vertices length:sizeof(vertices) options:MTLResourceStorageModeShared];
    auto index=[device newBufferWithBytes:indices length:sizeof(indices) options:MTLResourceStorageModeShared];
    auto output=[device newBufferWithLength:8*sizeof(float) options:MTLResourceStorageModeShared];
    auto region=[device newBufferWithLength:32 options:MTLResourceStorageModePrivate];
    auto queue=[device newCommandQueue];
    if(!input || !index || !output.contents || !region || !queue)return 1;
    memset(output.contents,0xa5,output.length);

    auto cb=[queue commandBuffer];auto encoder=[cb computeCommandEncoder];
    [encoder setComputePipelineState:producer];[encoder setBuffer:region offset:0 atIndex:0];
    [encoder dispatchThreadgroups:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(1,1,1)];
    [encoder endEncoding];
    encoder=[cb computeCommandEncoder];
    [encoder setComputePipelineState:direct];[encoder setBuffer:input offset:0 atIndex:7];
    [encoder setBuffer:output offset:0 atIndex:0];
    [encoder setStageInRegion:MTLRegionMake1D(2,3)];
    [encoder dispatchThreadgroups:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(4,1,1)];
    [encoder setComputePipelineState:indexed];[encoder setBuffer:index offset:0 atIndex:5];
    [encoder setBuffer:output offset:4*sizeof(float) atIndex:0];
    [encoder setStageInRegionWithIndirectBuffer:region indirectBufferOffset:sizeof(uint32_t)];
    [encoder dispatchThreadgroups:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(4,1,1)];
    [encoder endEncoding];
    if(!completed(cb))return 1;
    const float expected[]={10,15,20,0,20,15,10,0};
    const auto *values=static_cast<const float *>(output.contents);
    for(unsigned i=0;i<8;++i)if(values[i]!=expected[i]) {
        fprintf(stderr,"Compute stage-in readback slot=%u actual=%g expected=%g\n",i,values[i],expected[i]);return 1;
    }
    puts("COMPUTE_STAGE_INPUT direct=pass indexed=pass gpu_indirect_region=pass bounds=pass");
    return 0;
}
