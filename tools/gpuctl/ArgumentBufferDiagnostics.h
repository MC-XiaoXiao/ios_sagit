// SPDX-License-Identifier: BSD-2-Clause
#pragma once

namespace ArgumentBufferDiagnostics {
static id<MTLArgumentEncoder> manualEncoder(id<MTLDevice> device) {
    NSMutableArray<MTLArgumentDescriptor *> *members=[NSMutableArray new];
    for(NSUInteger index=0;index<4;++index) {
        auto descriptor=[MTLArgumentDescriptor argumentDescriptor];
        descriptor.index=index;
        descriptor.dataType=index<2?MTLDataTypePointer:MTLDataTypeUInt;
        descriptor.access=index?MTLBindingAccessReadOnly:MTLBindingAccessReadWrite;
        [members addObject:descriptor];
    }
    return [device newArgumentEncoderWithArguments:members];
}
static bool runShader(id<MTLDevice> device,id<MTLLibrary> library,NSString *name,bool indexed) {
    NSError *error=nil;
    auto function=[library newFunctionWithName:name constantValues:[MTLFunctionConstantValues new] error:&error];
    if(!function) {
        fprintf(stderr,"%s: %s\n",name.UTF8String,error.localizedDescription.UTF8String);
        return false;
    }
    auto pipeline=[device newComputePipelineStateWithFunction:function error:&error];
    if(!pipeline) {
        fprintf(stderr,"%s pipeline: %s\n",name.UTF8String,error.localizedDescription.UTF8String);
        return false;
    }
    auto cachedFunction=[library newFunctionWithName:name];
    auto reflected=[cachedFunction newArgumentEncoderWithBufferIndex:0];
    if(!reflected || reflected.encodedLength!=24 || reflected.alignment!=8 ||
        [cachedFunction newArgumentEncoderWithBufferIndex:1]) {
        fprintf(stderr,"%s: unexpected reflected argument layout\n",name.UTF8String);
        return false;
    }
    auto argumentEncoder=indexed?manualEncoder(device):reflected;
    if(!argumentEncoder || argumentEncoder.encodedLength!=reflected.encodedLength ||
        argumentEncoder.alignment!=reflected.alignment || argumentEncoder.device!=device)return false;
    constexpr NSUInteger VertexCount=4,SourceWords=VertexCount*3,OutputStride=5,Prefix=16;
    constexpr uint32_t Guard=0x12345678u;
    const NSUInteger argumentOffset=16+argumentEncoder.encodedLength;
    auto arguments=[device newBufferWithLength:128 options:MTLResourceStorageModeShared];
    auto indices=[device newBufferWithLength:64 options:MTLResourceStorageModeShared];
    auto source=[device newBufferWithLength:Prefix+SourceWords*sizeof(uint32_t) options:MTLResourceStorageModeShared];
    const NSUInteger outputBytes=Prefix+VertexCount*OutputStride*sizeof(uint32_t);
    auto before=[device newBufferWithLength:outputBytes options:MTLResourceStorageModeShared];
    auto after=[device newBufferWithLength:outputBytes options:MTLResourceStorageModeShared];
    if(!arguments.contents || !indices.contents || !source.contents || !before.contents || !after.contents)return false;
    const uint32_t permutation[]={2,0,3,1};
    memcpy(static_cast<uint8_t *>(indices.contents)+Prefix,permutation,sizeof(permutation));
    auto input=reinterpret_cast<uint32_t *>(static_cast<uint8_t *>(source.contents)+Prefix);
    for(NSUInteger word=0;word<SourceWords;++word)input[word]=0x3f800000u+uint32_t(word)*32768;
    auto initialize=[&](id<MTLBuffer> buffer) {
        auto words=static_cast<uint32_t *>(buffer.contents);
        for(NSUInteger word=0;word<buffer.length/sizeof(*words);++word)words[word]=Guard;
    };
    initialize(before);initialize(after);
    [argumentEncoder setArgumentBuffer:arguments startOffset:16 arrayElement:1];
    const id<MTLBuffer> bindings[]={before,indices};
    const NSUInteger offsets[]={Prefix,Prefix};
    [argumentEncoder setBuffers:bindings offsets:offsets withRange:NSMakeRange(0,2)];
    *static_cast<uint32_t *>([argumentEncoder constantDataAtIndex:2])=OutputStride;
    *static_cast<uint32_t *>([argumentEncoder constantDataAtIndex:3])=VertexCount;
    auto queue=[device newCommandQueue];
    if(!queue)return false;
    auto record=[&]() -> id<MTLCommandBuffer> {
        auto commands=[queue commandBuffer];
        auto encoder=[commands computeCommandEncoder];
        if(!encoder)return nil;
        [encoder setComputePipelineState:pipeline];
        [encoder setBuffer:arguments offset:argumentOffset atIndex:0];
        [encoder setBuffer:source offset:Prefix atIndex:1];
        [encoder useResource:before usage:MTLResourceUsageWrite];
        [encoder useResource:after usage:MTLResourceUsageWrite];
        [encoder useResource:indices usage:MTLResourceUsageRead];
        [encoder dispatchThreads:MTLSizeMake(VertexCount,1,1) threadsPerThreadgroup:MTLSizeMake(VertexCount,1,1)];
        [encoder endEncoding];
        return commands;
    };
    auto commands=record();
    if(!commands)return false;
    // Shared argument data may change between encoding and commit.
    [argumentEncoder setBuffer:after offset:Prefix atIndex:0];
    [commands commit];[commands waitUntilCompleted];
    if(commands.status!=MTLCommandBufferStatusCompleted) {
        fprintf(stderr,"%s: %s\n",name.UTF8String,commands.error.localizedDescription.UTF8String);
        return false;
    }
    const auto prior=static_cast<const uint32_t *>(before.contents);
    const auto output=static_cast<const uint32_t *>(after.contents);
    for(NSUInteger word=0;word<before.length/sizeof(*prior);++word)
        if(prior[word]!=Guard)return false;
    for(NSUInteger word=0;word<Prefix/sizeof(*output);++word)
        if(output[word]!=Guard)return false;
    const auto pixels=output+Prefix/sizeof(*output);
    for(NSUInteger vertex=0;vertex<VertexCount;++vertex) {
        const auto origin=indexed?vertex:permutation[vertex];
        for(NSUInteger word=0;word<OutputStride;++word)
            if(pixels[vertex*OutputStride+word]!=(word<3?input[origin*3+word]:Guard))return false;
    }
    initialize(after);
    auto corrupt=record();
    if(!corrupt)return false;
    memset(static_cast<uint8_t *>(arguments.contents)+argumentOffset,0,sizeof(uint64_t));
    [corrupt commit];[corrupt waitUntilCompleted];
    if(corrupt.status!=MTLCommandBufferStatusError || corrupt.error.code!=MTLCommandBufferErrorInvalidResource)return false;
    for(NSUInteger word=0;word<after.length/sizeof(*output);++word)
        if(output[word]!=Guard)return false;
    printf("ARGUMENT_BUFFER %s words=%lu before_commit_rebind=pass guard=pass altered_pointer=reject\n",
        name.UTF8String,(unsigned long)SourceWords);
    return true;
}
static int run(id<MTLDevice> device,const char *path) {
    NSError *error=nil;
    NSString *file=[NSString stringWithUTF8String:path];
    NSData *data=file?[NSData dataWithContentsOfFile:file options:0 error:&error]:nil;
    if(!data.length) {
        fprintf(stderr,"Cannot read original SceneKit library: %s\n",error.localizedDescription.UTF8String?:"invalid path");
        return 1;
    }
    auto archive=dispatch_data_create(data.bytes,data.length,dispatch_get_global_queue(0,0),DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    auto library=[device newLibraryWithData:archive error:&error];
    if(!library) {
        fprintf(stderr,"Cannot load original SceneKit library: %s\n",error.localizedDescription.UTF8String);
        return 1;
    }
    return runShader(device,library,@"scn_osd_synchronize_coarse_positions",false) &&
        runShader(device,library,@"scn_osd_synchronize_indexed_coarse_positions",true)?0:1;
}
}
