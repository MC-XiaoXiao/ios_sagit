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
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    MTLArgument *reflection=nil;
    auto reflected=[cachedFunction newArgumentEncoderWithBufferIndex:0 reflection:&reflection];
    auto dst=[reflection.bufferStructType memberByName:@"dst"];
    auto indicesField=[reflection.bufferStructType memberByName:@"indices"];
    auto countField=[reflection.bufferStructType memberByName:@"numVertices"];
    if(!reflection || reflection.type!=MTLArgumentTypeBuffer || reflection.index!=0 || !reflection.active ||
        reflection.bufferDataType!=MTLDataTypeStruct || reflection.bufferDataSize!=24 ||
        reflection.bufferAlignment!=8 || !reflection.bufferPointerType.elementIsArgumentBuffer ||
        reflection.bufferStructType.members.count!=4 || !dst || dst.offset!=0 || dst.argumentIndex!=0 ||
        dst.pointerType.elementType!=MTLDataTypeFloat || !indicesField ||
        indicesField.offset!=8 || indicesField.argumentIndex!=1 ||
        indicesField.pointerType.elementType!=MTLDataTypeUInt || !countField ||
        countField.offset!=20 || countField.argumentIndex!=3 || countField.dataType!=MTLDataTypeUInt)return false;
#pragma clang diagnostic pop
    if(!reflected || reflected.encodedLength!=24 || reflected.alignment!=8 ||
        [cachedFunction newArgumentEncoderWithBufferIndex:1] ||
        [reflected newArgumentEncoderForBufferAtIndex:0] ||
        [reflected newArgumentEncoderForBufferAtIndex:64]) {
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
static bool runTextureTest(id<MTLDevice> device) {
    NSError *error=nil;
    static const char rawAIR[]=R"AIR(
source_filename = "qcom_argument_texture_readback"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-n8:16:32"
target triple = "air64-apple-ios13.7.0"

%ArgumentResources = type { ptr addrspace(1), ptr addrspace(1), ptr addrspace(2), ptr addrspace(2), float, [4 x i8] }

define void @argument_texture_readback(ptr addrspace(2) readonly %resources, ptr addrspace(1) %results) {
entry:
  %textureAddress = getelementptr %ArgumentResources, ptr addrspace(2) %resources, i64 0, i32 0
  %texture = load ptr addrspace(1), ptr addrspace(2) %textureAddress, align 8
  %samplerAddress = getelementptr %ArgumentResources, ptr addrspace(2) %resources, i64 0, i32 2
  %sampler = load ptr addrspace(2), ptr addrspace(2) %samplerAddress, align 8
  %texture2Address = getelementptr %ArgumentResources, ptr addrspace(2) %resources, i64 0, i32 1
  %texture2 = load ptr addrspace(1), ptr addrspace(2) %texture2Address, align 8
  %sampler2Address = getelementptr %ArgumentResources, ptr addrspace(2) %resources, i64 0, i32 3
  %sampler2 = load ptr addrspace(2), ptr addrspace(2) %sampler2Address, align 8
  %xAddress = getelementptr %ArgumentResources, ptr addrspace(2) %resources, i64 0, i32 4
  %x = load float, ptr addrspace(2) %xAddress, align 4
  %coord = insertelement <2 x float> <float 0.0, float 0.5>, float %x, i32 0
  %sample = call {<4 x float>, i8} @air.sample_texture_2d.v4f32(ptr addrspace(1) %texture, ptr addrspace(2) %sampler, <2 x float> %coord, i1 false, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %texels = extractvalue {<4 x float>, i8} %sample, 0
  store <4 x float> %texels, ptr addrspace(1) %results, align 16
  %sample2 = call {<4 x float>, i8} @air.sample_texture_2d.v4f32(ptr addrspace(1) %texture2, ptr addrspace(2) %sampler2, <2 x float> %coord, i1 false, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %texels2 = extractvalue {<4 x float>, i8} %sample2, 0
  %result2 = getelementptr <4 x float>, ptr addrspace(1) %results, i64 1
  store <4 x float> %texels2, ptr addrspace(1) %result2, align 16
  ret void
}
declare {<4 x float>, i8} @air.sample_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32)
!air.kernel = !{!0}
!0 = !{ptr @argument_texture_readback, !1, !2}
!1 = !{}
!2 = !{!3, !10}
!3 = !{i32 0, !"air.indirect_buffer", !"air.buffer_size", i32 40, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.struct_type_info", !4, !"air.arg_type_size", i32 40, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"ArgumentResources", !"air.arg_name", !"resource"}
!4 = !{i32 0, i32 8, i32 0, !"texture2d<float, sample>", !"image0", !"air.indirect_argument", !5, i32 8, i32 8, i32 0, !"texture2d<float, sample>", !"image1", !"air.indirect_argument", !6, i32 16, i32 8, i32 0, !"sampler", !"sampler0", !"air.indirect_argument", !7, i32 24, i32 8, i32 0, !"sampler", !"sampler1", !"air.indirect_argument", !8, i32 32, i32 4, i32 0, !"float", !"x", !"air.indirect_argument", !9}
!5 = !{i32 0, !"air.texture", !"air.location_index", i32 100, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"image0"}
!6 = !{i32 1, !"air.texture", !"air.location_index", i32 101, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"image1"}
!7 = !{i32 2, !"air.sampler", !"air.location_index", i32 102, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"sampler0"}
!8 = !{i32 3, !"air.sampler", !"air.location_index", i32 103, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"sampler1"}
!9 = !{i32 4, !"air.indirect_constant", !"air.location_index", i32 104, i32 1, !"air.arg_type_name", !"float", !"air.arg_name", !"x"}
!10 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.write", !"air.arg_type_name", !"float4", !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16}
!air.version = !{!11}
!air.language_version = !{!12}
!11 = !{i32 2, i32 2, i32 0}
!12 = !{!"Metal", i32 2, i32 1, i32 0}
)AIR";
    auto data=dispatch_data_create(rawAIR,sizeof(rawAIR)-1,dispatch_get_global_queue(0,0),^{});
    auto library=[device newLibraryWithData:data error:&error];
    auto function=[library newFunctionWithName:@"argument_texture_readback"];
    auto pipeline=function?[device newComputePipelineStateWithFunction:function error:&error]:nil;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    MTLArgument *reflection=nil;
    auto e=[function newArgumentEncoderWithBufferIndex:0 reflection:&reflection];
    auto image=[reflection.bufferStructType memberByName:@"image1"];
    auto sampler=[reflection.bufferStructType memberByName:@"sampler1"];
    if(!image || image.offset!=8 || image.argumentIndex!=101 || image.dataType!=MTLDataTypeTexture ||
        image.textureReferenceType.textureType!=MTLTextureType2D || !sampler || sampler.offset!=24 ||
        sampler.argumentIndex!=103 || sampler.dataType!=MTLDataTypeSampler)return false;
#pragma clang diagnostic pop
    if(!pipeline || !e || e.encodedLength!=40 || e.alignment!=8) {
        fprintf(stderr,"ARGUMENT_TEXTURE cannot create pipeline/layout: %s\n",error.localizedDescription.UTF8String);
        return false;
    }

    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:2 height:1 mipmapped:NO];
    td.usage=MTLTextureUsageShaderRead;
    td.storageMode=MTLStorageModeShared;
    auto first=[device newTextureWithDescriptor:td], second=[device newTextureWithDescriptor:td];
    auto samplerDescriptor=[MTLSamplerDescriptor new];
    auto ineligible=[device newSamplerStateWithDescriptor:samplerDescriptor];
    samplerDescriptor.supportArgumentBuffers=YES;
    auto nearest=[device newSamplerStateWithDescriptor:samplerDescriptor];
    samplerDescriptor.minFilter=samplerDescriptor.magFilter=MTLSamplerMinMagFilterLinear;
    auto linear=[device newSamplerStateWithDescriptor:samplerDescriptor];
    auto output=[device newBufferWithLength:64 options:MTLResourceStorageModeShared];
    auto arguments=[device newBufferWithLength:128 options:MTLResourceStorageModeShared];
    auto queue=[device newCommandQueue];
    if(!first || !second || !ineligible || !nearest || !linear || !output.contents || !arguments.contents || !queue)
        return false;
    const uint8_t rowA[]={255,0,0,255,0,255,0,255},rowB[]={0,0,255,255,0,255,0,255};
    [first replaceRegion:MTLRegionMake2D(0,0,2,1) mipmapLevel:0 withBytes:rowA bytesPerRow:sizeof(rowA)];
    [second replaceRegion:MTLRegionMake2D(0,0,2,1) mipmapLevel:0 withBytes:rowB bytesPerRow:sizeof(rowB)];
    [e setArgumentBuffer:arguments offset:16];
    const id<MTLTexture> textures[]={first,second};
    [e setTextures:textures withRange:NSMakeRange(100,2)];
    [e setSamplerState:nearest atIndex:102];
    [e setSamplerState:linear atIndex:103];
    *static_cast<float *>([e constantDataAtIndex:104])=0.375f;
    bool gated=false;
    @try {[e setSamplerState:ineligible atIndex:102];}
    @catch(NSException *exception) {gated=[exception.name isEqualToString:NSInvalidArgumentException];}
    if(!gated)return false;
    auto record=[&] {
        auto commands=[queue commandBuffer];
        auto encoder=[commands computeCommandEncoder];
        [encoder setComputePipelineState:pipeline];
        [encoder setBuffer:arguments offset:16 atIndex:0];
        [encoder setBuffer:output offset:0 atIndex:1];
        [encoder useResource:first usage:MTLResourceUsageRead];
        [encoder useResource:second usage:MTLResourceUsageRead];
        [encoder dispatchThreads:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(1,1,1)];
        [encoder endEncoding];
        return commands;
    };
    auto commands=record();
    const id<MTLSamplerState> samplers[]={linear,nearest};
    [e setSamplerStates:samplers withRange:NSMakeRange(102,2)];
    [e setTexture:second atIndex:100];
    [e setTexture:first atIndex:101];
    if(!completed(commands))return false;
    const float expected[]={0,0.25f,0.75f,1,1,0,0,1};
    auto actual=static_cast<const float *>(output.contents);
    for(unsigned i=0;i<8;++i) {
        if(!(fabsf(actual[i]-expected[i])<=0.006f)) {
            fprintf(stderr,"ARGUMENT_TEXTURE component=%u expected=%g got=%g\n",i,expected[i],actual[i]);
            return false;
        }
    }
    auto rejected=record();
    [e setTexture:nil atIndex:101];
    [rejected commit];[rejected waitUntilCompleted];
    if(rejected.status!=MTLCommandBufferStatusError || rejected.error.code!=MTLCommandBufferErrorInvalidResource)
        return false;
    puts("ARGUMENT_TEXTURE readback=pass precommit_rebind=pass sampler_flag=pass missing_texture=reject");
    return true;
}
static bool runRenderTest(id<MTLDevice> device) {
    NSError *error=nil;
    static const char rawAIR[]=R"AIR(
source_filename = "qcom_argument_render_readback"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-n8:16:32"
target triple = "air64-apple-ios13.7.0"

%VertexResource = type { ptr addrspace(2) }
%FragmentResources = type { ptr addrspace(1), ptr addrspace(2), float, [4 x i8] }

define <4 x float> @argument_render_vertex(ptr addrspace(2) readonly %resources, i32 %vertex) {
entry:
  %array = load ptr addrspace(2), ptr addrspace(2) %resources, align 8
  %wide = zext i32 %vertex to i64
  %coord = getelementptr <4 x float>, ptr addrspace(2) %array, i64 %wide
  %position = load <4 x float>, ptr addrspace(2) %coord, align 16
  ret <4 x float> %position
}
define <4 x float> @argument_render_fragment(ptr addrspace(2) readonly %resources) {
entry:
  %textureAddress = getelementptr %FragmentResources, ptr addrspace(2) %resources, i64 0, i32 0
  %texture = load ptr addrspace(1), ptr addrspace(2) %textureAddress, align 8
  %samplerAddress = getelementptr %FragmentResources, ptr addrspace(2) %resources, i64 0, i32 1
  %sampler = load ptr addrspace(2), ptr addrspace(2) %samplerAddress, align 8
  %xAddress = getelementptr %FragmentResources, ptr addrspace(2) %resources, i64 0, i32 2
  %x = load float, ptr addrspace(2) %xAddress, align 4
  %coord = insertelement <2 x float> <float 0.0, float 0.5>, float %x, i32 0
  %sample = call {<4 x float>, i8} @air.sample_texture_2d.v4f32(ptr addrspace(1) %texture, ptr addrspace(2) %sampler, <2 x float> %coord, i1 false, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %texels = extractvalue {<4 x float>, i8} %sample, 0
  ret <4 x float> %texels
}
declare {<4 x float>, i8} @air.sample_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32)

!air.vertex = !{!0}
!air.fragment = !{!10}
!air.version = !{!20}
!air.language_version = !{!21}

!0 = !{ptr @argument_render_vertex, !1, !3}
!1 = !{!2}
!2 = !{!"air.position", !"air.arg_type_name", !"float4"}
!3 = !{!4,!7}
!4 = !{i32 0, !"air.indirect_buffer", !"air.buffer_size", i32 8, !"air.location_index", i32 2, i32 1, !"air.read", !"air.address_space", i32 2, !"air.struct_type_info", !5, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"VertexResource", !"air.arg_name", !"resource"}
!5 = !{i32 0, i32 8, i32 0, !"float4", !"positions", !"air.indirect_argument", !6}
!6 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.arg_type_name", !"float4", !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_name", !"positions"}
!7 = !{i32 1, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"vertex"}
!10 = !{ptr @argument_render_fragment, !11, !13}
!11 = !{!12}
!12 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!13 = !{!14}
!14 = !{i32 0, !"air.indirect_buffer", !"air.buffer_size", i32 24, !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 2, !"air.struct_type_info", !15, !"air.arg_type_size", i32 24, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"FragmentResources", !"air.arg_name", !"resource"}
!15 = !{i32 0, i32 8, i32 0, !"texture2d<float, sample>", !"image", !"air.indirect_argument", !16, i32 8, i32 8, i32 0, !"sampler", !"filter", !"air.indirect_argument", !17, i32 16, i32 4, i32 0, !"float", !"x", !"air.indirect_argument", !18}
!16 = !{i32 0, !"air.texture", !"air.location_index", i32 100, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"image"}
!17 = !{i32 1, !"air.sampler", !"air.location_index", i32 101, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"filter"}
!18 = !{i32 2, !"air.indirect_constant", !"air.location_index", i32 102, i32 1, !"air.arg_type_name", !"float", !"air.arg_name", !"x"}
!20 = !{i32 2, i32 2, i32 0}
!21 = !{!"Metal", i32 2, i32 1, i32 0}
)AIR";
    auto archive=dispatch_data_create(rawAIR,sizeof(rawAIR)-1,dispatch_get_global_queue(0,0),^{});
    auto library=[device newLibraryWithData:archive error:&error];
    auto vertex=[library newFunctionWithName:@"argument_render_vertex"];
    auto fragment=[library newFunctionWithName:@"argument_render_fragment"];
    auto vd=[MTLRenderPipelineDescriptor new];
    vd.vertexFunction=vertex;vd.fragmentFunction=fragment;
    vd.colorAttachments[0].pixelFormat=MTLPixelFormatRGBA8Unorm;
    auto pipeline=vertex && fragment?[device newRenderPipelineStateWithDescriptor:vd error:&error]:nil;
    auto ve=[vertex newArgumentEncoderWithBufferIndex:2];
    auto fe=[fragment newArgumentEncoderWithBufferIndex:1];
    if(!pipeline || !ve || ve.encodedLength!=8 || !fe || fe.encodedLength!=24) {
        fprintf(stderr,"ARGUMENT_RENDER pipeline/layout: %s\n",error.localizedDescription.UTF8String);
        return false;
    }
    const float vertices[]={-1,-1,0,1, 3,-1,0,1, -1,3,0,1},degenerate[12]={};
    auto good=[device newBufferWithBytes:vertices length:sizeof(vertices) options:MTLResourceStorageModeShared];
    auto bad=[device newBufferWithBytes:degenerate length:sizeof(degenerate) options:MTLResourceStorageModeShared];
    auto arguments=[device newBufferWithLength:128 options:MTLResourceStorageModeShared];
    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:2 height:1 mipmapped:NO];
    td.storageMode=MTLStorageModeShared;td.usage=MTLTextureUsageShaderRead;
    auto red=[device newTextureWithDescriptor:td],blue=[device newTextureWithDescriptor:td];
    td.width=td.height=32;td.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead;
    auto output=[device newTextureWithDescriptor:td];
    auto sd=[MTLSamplerDescriptor new];
    sd.supportArgumentBuffers=YES;
    auto nearest=[device newSamplerStateWithDescriptor:sd];
    sd.minFilter=sd.magFilter=MTLSamplerMinMagFilterLinear;
    auto linear=[device newSamplerStateWithDescriptor:sd];
    auto queue=[device newCommandQueue];
    if(!good || !bad || !arguments || !red || !blue || !output || !nearest || !linear || !queue)return false;
    const uint8_t rowA[]={255,0,0,255,0,255,0,255},rowB[]={0,0,255,255,0,255,0,255};
    [red replaceRegion:MTLRegionMake2D(0,0,2,1) mipmapLevel:0 withBytes:rowA bytesPerRow:sizeof(rowA)];
    [blue replaceRegion:MTLRegionMake2D(0,0,2,1) mipmapLevel:0 withBytes:rowB bytesPerRow:sizeof(rowB)];
    [ve setArgumentBuffer:arguments offset:16];
    [fe setArgumentBuffer:arguments offset:64];
    [ve setBuffer:bad offset:0 atIndex:0];
    [fe setTexture:red atIndex:100];
    [fe setSamplerState:nearest atIndex:101];
    *static_cast<float *>([fe constantDataAtIndex:102])=0.375f;
    auto pass=[MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture=output;
    pass.colorAttachments[0].loadAction=MTLLoadActionClear;
    pass.colorAttachments[0].clearColor=MTLClearColorMake(0,0,0,1);
    pass.colorAttachments[0].storeAction=MTLStoreActionStore;
    auto record=[&] {
        auto commands=[queue commandBuffer];
        auto encoder=[commands renderCommandEncoderWithDescriptor:pass];
        [encoder setRenderPipelineState:pipeline];
        [encoder setVertexBuffer:arguments offset:16 atIndex:2];
        [encoder setFragmentBuffer:arguments offset:64 atIndex:1];
        [encoder useResource:good usage:MTLResourceUsageRead stages:MTLRenderStageVertex];
        [encoder useResource:bad usage:MTLResourceUsageRead stages:MTLRenderStageVertex];
        [encoder useResource:red usage:MTLResourceUsageRead stages:MTLRenderStageFragment];
        [encoder useResource:blue usage:MTLResourceUsageRead stages:MTLRenderStageFragment];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [encoder endEncoding];
        return commands;
    };
    auto commands=record();
    [ve setBuffer:good offset:0 atIndex:0];
    [fe setTexture:blue atIndex:100];
    [fe setSamplerState:linear atIndex:101];
    if(!completed(commands))return false;
    uint8_t pixels[32*32*4]={};
    [output getBytes:pixels bytesPerRow:32*4 fromRegion:MTLRegionMake2D(0,0,32,32) mipmapLevel:0];
    for(unsigned i=0;i<32*32;++i)if(pixels[i*4] || abs(int(pixels[i*4+1])-64)>1 ||
        abs(int(pixels[i*4+2])-191)>1 || pixels[i*4+3]!=255) {
        fprintf(stderr,"ARGUMENT_RENDER pixel=%u rgba=%u,%u,%u,%u\n",i,pixels[i*4],pixels[i*4+1],pixels[i*4+2],pixels[i*4+3]);
        return false;
    }
    auto alias=record();
    [fe setTexture:output atIndex:100];
    [alias commit];[alias waitUntilCompleted];
    if(alias.status!=MTLCommandBufferStatusError || alias.error.code!=MTLCommandBufferErrorInvalidResource)
        return false;
    puts("ARGUMENT_RENDER vertex_buffer=pass fragment_sample=pass precommit_rebind=pass feedback_alias=reject pixels=1024");
    return true;
}
}
