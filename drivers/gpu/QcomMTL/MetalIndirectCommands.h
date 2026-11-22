// SPDX-License-Identifier: BSD-2-Clause
#pragma once

namespace MetalICB {
constexpr MTLIndirectCommandType Render=MTLIndirectCommandTypeDraw|MTLIndirectCommandTypeDrawIndexed;
constexpr MTLIndirectCommandType Compute=MTLIndirectCommandTypeConcurrentDispatch;
enum class Kind { None, Draw, DrawIndexed, Groups };

struct Binding {
    MetalLifetime::Reference<QcomMTLBuffer *> buffer;
    NSUInteger offset=0;
};

struct Command {
    Kind kind=Kind::None;
    MetalLifetime::Reference<id> pipeline;
    std::map<NSUInteger,Binding> buffers[2];
    std::map<NSUInteger,NSUInteger> localMemory;
    Binding indices;
    MTLIndexType indexType=MTLIndexTypeUInt16;
    MTLPrimitiveType primitive=MTLPrimitiveTypeTriangle;
    NSUInteger start=0,count=0,instances=0,baseInstance=0;
    NSInteger baseVertex=0;
    MTLSize threads{},local{};
    MTLStageInRegionIndirectArguments stageRegion{};
    bool barrier=false,hasStageRegion=false;
};

static void invalid(NSString *message) {
    [NSException raise:NSInvalidArgumentException format:@"%@",message];
}
}

@class QcomMTLIndirectRenderCommand,QcomMTLIndirectComputeCommand;
@interface QcomMTLIndirectCommandBuffer : QcomMTLBuffer <MTLIndirectCommandBuffer> {
@public
    MTLIndirectCommandBufferDescriptor *_icbDescriptor;
    NSLock *_commandsLock;
    std::map<NSUInteger,MetalICB::Command> _commands;
    NSUInteger _commandCount;
}
- (instancetype)initWithDevice:(QcomMTLDevice *)device descriptor:(MTLIndirectCommandBufferDescriptor *)descriptor
    count:(NSUInteger)count options:(MTLResourceOptions)options;
- (void)copyCommands:(NSRange)range to:(QcomMTLIndirectCommandBuffer *)destination atIndex:(NSUInteger)index;
- (void)snapshotCommands:(NSRange)range into:(std::vector<MetalICB::Command> *)commands;
@end

@interface QcomMTLIndirectCommand : QcomMTLObject {
@public
    QcomMTLIndirectCommandBuffer *_icb;
    NSUInteger _index;
}
- (instancetype)initWithBuffer:(QcomMTLIndirectCommandBuffer *)buffer index:(NSUInteger)index;
- (void)reset;
- (void)bindBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset index:(NSUInteger)index
    limit:(NSUInteger)limit stage:(unsigned)stage;
@end

@interface QcomMTLIndirectRenderCommand : QcomMTLIndirectCommand <MTLIndirectRenderCommand>
@end
@interface QcomMTLIndirectComputeCommand : QcomMTLIndirectCommand <MTLIndirectComputeCommand>
- (MTLRegion)getStageInRegion;
@end

@implementation QcomMTLIndirectCommandBuffer
+ (Protocol *)metalProtocol {return @protocol(MTLIndirectCommandBuffer);}
- (instancetype)initWithDevice:(QcomMTLDevice *)device descriptor:(MTLIndirectCommandBufferDescriptor *)descriptor
    count:(NSUInteger)count options:(MTLResourceOptions)options {
    if(![descriptor isKindOfClass:[MTLIndirectCommandBufferDescriptor class]] || !count || count>65536)return nil;
    descriptor=[descriptor copy];
    const auto types=descriptor.commandTypes;
    if(!types || ((types&~MetalICB::Render) && (types&~MetalICB::Compute)) ||
        descriptor.supportRayTracing || descriptor.supportDynamicAttributeStride ||
        descriptor.maxObjectBufferBindCount || descriptor.maxMeshBufferBindCount ||
        descriptor.maxObjectThreadgroupMemoryBindCount ||
        (descriptor.inheritBuffers && (descriptor.maxVertexBufferBindCount || descriptor.maxFragmentBufferBindCount ||
            descriptor.maxKernelBufferBindCount)) ||
        descriptor.maxVertexBufferBindCount>QGPU_METAL_BUFFER_BINDING_COUNT ||
        descriptor.maxFragmentBufferBindCount>QGPU_METAL_BUFFER_BINDING_COUNT ||
        descriptor.maxKernelBufferBindCount>QGPU_METAL_BUFFER_BINDING_COUNT ||
        (types&MetalICB::Render?descriptor.maxKernelBufferBindCount:
            descriptor.maxVertexBufferBindCount || descriptor.maxFragmentBufferBindCount))return nil;
    if(!(self=[super initWithDevice:device length:count*sizeof(uint32_t) options:options]))return nil;
    _icbDescriptor=descriptor;_commandsLock=[NSLock new];_commandCount=count;
    return self;
}
- (NSUInteger)size {return _commandCount;}
- (MTLResourceID)gpuResourceID {return {0};} // The CPU-recorded table has no bindless GPU representation.
- (uint64_t)gpuAddress {return 0;}
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state {
    const auto previous=[super setPurgeableState:state];
    if(previous==MTLPurgeableStateEmpty || __atomic_load_n(&_purgeableState,__ATOMIC_ACQUIRE)==MTLPurgeableStateEmpty)
        [self resetWithRange:NSMakeRange(0,_commandCount)];
    return previous;
}
- (void)resetWithRange:(NSRange)range {
    if(!validRange(_commandCount,range.location,range.length)){MetalICB::invalid(@"Indirect command range is out of bounds");return;}
    [_commandsLock lock];
    _commands.erase(_commands.lower_bound(range.location),_commands.lower_bound(NSMaxRange(range)));
    [_commandsLock unlock];
}
- (id<MTLIndirectRenderCommand>)indirectRenderCommandAtIndex:(NSUInteger)index {
    if(index>=_commandCount || !(_icbDescriptor.commandTypes&MetalICB::Render)) {
        MetalICB::invalid(@"Indirect render command index or type is invalid");return nil;
    }
    return [[QcomMTLIndirectRenderCommand alloc] initWithBuffer:self index:index];
}
- (id<MTLIndirectComputeCommand>)indirectComputeCommandAtIndex:(NSUInteger)index {
    if(index>=_commandCount || !(_icbDescriptor.commandTypes&MetalICB::Compute)) {
        MetalICB::invalid(@"Indirect compute command index or type is invalid");return nil;
    }
    return [[QcomMTLIndirectComputeCommand alloc] initWithBuffer:self index:index];
}
- (void)copyCommands:(NSRange)range to:(QcomMTLIndirectCommandBuffer *)destination atIndex:(NSUInteger)index {
    // Snapshot first even when both ranges are in the same ICB.
    std::vector<std::pair<NSUInteger,MetalICB::Command>> copied;
    [_commandsLock lock];
    const auto end=_commands.lower_bound(NSMaxRange(range));
    for(auto i=_commands.lower_bound(range.location);i!=end;++i)
        copied.emplace_back(i->first-range.location,i->second);
    [_commandsLock unlock];
    [destination->_commandsLock lock];
    auto &slots=destination->_commands;
    slots.erase(slots.lower_bound(index),slots.lower_bound(index+range.length));
    for(auto &entry:copied)slots.emplace(index+entry.first,std::move(entry.second));
    [destination->_commandsLock unlock];
}
- (void)snapshotCommands:(NSRange)range into:(std::vector<MetalICB::Command> *)commands {
    [_commandsLock lock];
    const auto end=_commands.lower_bound(NSMaxRange(range));
    for(auto i=_commands.lower_bound(range.location);i!=end;++i)
        if(i->second.kind!=MetalICB::Kind::None)commands->push_back(i->second);
    [_commandsLock unlock];
}
@end

@implementation QcomMTLIndirectCommand
- (instancetype)initWithBuffer:(QcomMTLIndirectCommandBuffer *)buffer index:(NSUInteger)index {
    if((self=[super init])){_icb=buffer;_index=index;}
    return self;
}
- (void)reset {[_icb resetWithRange:NSMakeRange(_index,1)];}
- (void)bindBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset index:(NSUInteger)index
    limit:(NSUInteger)limit stage:(unsigned)stage {
    if(_icb->_icbDescriptor.inheritBuffers || index>=limit || ![buffer isKindOfClass:[QcomMTLBuffer class]] ||
        [buffer isKindOfClass:[QcomMTLIndirectCommandBuffer class]] || buffer.device!=_icb.device || offset>buffer.length) {
        MetalICB::invalid(@"Invalid indirect command buffer binding");return;
    }
    [_icb->_commandsLock lock];
    auto &binding=_icb->_commands[_index].buffers[stage][index];
    binding.buffer.set((QcomMTLBuffer *)buffer,false);binding.offset=offset;
    [_icb->_commandsLock unlock];
}
@end

@implementation QcomMTLIndirectRenderCommand
+ (Protocol *)metalProtocol {return @protocol(MTLIndirectRenderCommand);}
- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)pipeline {
    if(_icb->_icbDescriptor.inheritPipelineState || ![pipeline isKindOfClass:[QcomMTLRenderPipeline class]] ||
        pipeline.device!=_icb.device || !pipeline.supportIndirectCommandBuffers) {
        MetalICB::invalid(@"Invalid pipeline for an indirect render command");return;
    }
    [_icb->_commandsLock lock];
    _icb->_commands[_index].pipeline.set(pipeline,false);
    [_icb->_commandsLock unlock];
}
- (void)setVertexBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    [self bindBuffer:buffer offset:offset index:index limit:_icb->_icbDescriptor.maxVertexBufferBindCount stage:0];
}
- (void)setFragmentBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    [self bindBuffer:buffer offset:offset index:index limit:_icb->_icbDescriptor.maxFragmentBufferBindCount stage:1];
}
- (void)drawPrimitives:(MTLPrimitiveType)primitive vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count
    instanceCount:(NSUInteger)instances baseInstance:(NSUInteger)baseInstance {
    if(!(_icb->_icbDescriptor.commandTypes&MTLIndirectCommandTypeDraw)) {
        MetalICB::invalid(@"Indirect command buffer does not permit non-indexed draws");return;
    }
    [_icb->_commandsLock lock];
    auto &slot=_icb->_commands[_index];
    slot.kind=MetalICB::Kind::Draw;slot.primitive=primitive;slot.indices={};
    slot.start=start;slot.count=count;slot.instances=instances;slot.baseInstance=baseInstance;
    [_icb->_commandsLock unlock];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitive indexCount:(NSUInteger)count indexType:(MTLIndexType)indexType
    indexBuffer:(id<MTLBuffer>)indices indexBufferOffset:(NSUInteger)offset instanceCount:(NSUInteger)instances
    baseVertex:(NSInteger)baseVertex baseInstance:(NSUInteger)baseInstance {
    if(!(_icb->_icbDescriptor.commandTypes&MTLIndirectCommandTypeDrawIndexed) || ![indices isKindOfClass:[QcomMTLBuffer class]] ||
        [indices isKindOfClass:[QcomMTLIndirectCommandBuffer class]] || indices.device!=_icb.device || offset>indices.length ||
        (indexType!=MTLIndexTypeUInt16 && indexType!=MTLIndexTypeUInt32)) {
        MetalICB::invalid(@"Invalid indirect indexed draw");return;
    }
    [_icb->_commandsLock lock];
    auto &slot=_icb->_commands[_index];
    slot.kind=MetalICB::Kind::DrawIndexed;slot.primitive=primitive;slot.indexType=indexType;
    slot.indices.buffer.set((QcomMTLBuffer *)indices,false);slot.indices.offset=offset;
    slot.count=count;slot.instances=instances;slot.baseVertex=baseVertex;slot.baseInstance=baseInstance;
    [_icb->_commandsLock unlock];
}
- (void)drawPatches:(NSUInteger)points patchStart:(NSUInteger)start patchCount:(NSUInteger)count
    patchIndexBuffer:(id<MTLBuffer>)patchIndices patchIndexBufferOffset:(NSUInteger)patchOffset
    instanceCount:(NSUInteger)instances baseInstance:(NSUInteger)base
    tessellationFactorBuffer:(id<MTLBuffer>)factorBuffer tessellationFactorBufferOffset:(NSUInteger)factorOffset
    tessellationFactorBufferInstanceStride:(NSUInteger)stride {
    (void)points;(void)start;(void)count;(void)patchIndices;(void)patchOffset;
    (void)instances;(void)base;(void)factorBuffer;(void)factorOffset;(void)stride;
    MetalICB::invalid(@"Indirect command buffers do not support tessellation");
}
- (void)drawIndexedPatches:(NSUInteger)points patchStart:(NSUInteger)start patchCount:(NSUInteger)count
    patchIndexBuffer:(id<MTLBuffer>)patchIndices patchIndexBufferOffset:(NSUInteger)patchOffset
    controlPointIndexBuffer:(id<MTLBuffer>)controlIndices controlPointIndexBufferOffset:(NSUInteger)controlOffset
    instanceCount:(NSUInteger)instances baseInstance:(NSUInteger)base
    tessellationFactorBuffer:(id<MTLBuffer>)factorBuffer tessellationFactorBufferOffset:(NSUInteger)factorOffset
    tessellationFactorBufferInstanceStride:(NSUInteger)stride {
    (void)points;(void)start;(void)count;(void)patchIndices;(void)patchOffset;(void)controlIndices;(void)controlOffset;
    (void)instances;(void)base;(void)factorBuffer;(void)factorOffset;(void)stride;
    MetalICB::invalid(@"Indirect command buffers do not support tessellation");
}
@end

@implementation QcomMTLIndirectComputeCommand
+ (Protocol *)metalProtocol {return @protocol(MTLIndirectComputeCommand);}
- (void)setStageInRegion:(MTLRegion)region {
    MTLStageInRegionIndirectArguments value{};
    if(!stageInputRegion(region,value)) {
        MetalICB::invalid(@"Invalid indirect command stage-in region");return;
    }
    [_icb->_commandsLock lock];
    auto &slot=_icb->_commands[_index];
    slot.stageRegion=value;slot.hasStageRegion=true;
    [_icb->_commandsLock unlock];
}
- (MTLRegion)getStageInRegion {
    MTLStageInRegionIndirectArguments value{};
    [_icb->_commandsLock lock];
    const auto found=_icb->_commands.find(_index);
    if(found!=_icb->_commands.end())value=found->second.stageRegion;
    [_icb->_commandsLock unlock];
    return MTLRegionMake3D(value.stageInOrigin[0],value.stageInOrigin[1],value.stageInOrigin[2],
        value.stageInSize[0],value.stageInSize[1],value.stageInSize[2]);
}
- (void)setComputePipelineState:(id<MTLComputePipelineState>)pipeline {
    if(_icb->_icbDescriptor.inheritPipelineState || ![pipeline isKindOfClass:[QcomMTLComputePipeline class]] ||
        pipeline.device!=_icb.device || !pipeline.supportIndirectCommandBuffers) {
        MetalICB::invalid(@"Invalid pipeline for an indirect compute command");return;
    }
    [_icb->_commandsLock lock];
    _icb->_commands[_index].pipeline.set(pipeline,false);
    [_icb->_commandsLock unlock];
}
- (void)setKernelBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    [self bindBuffer:buffer offset:offset index:index limit:_icb->_icbDescriptor.maxKernelBufferBindCount stage:0];
}
- (void)concurrentDispatchThreadgroups:(MTLSize)threads threadsPerThreadgroup:(MTLSize)local {
    [_icb->_commandsLock lock];
    auto &slot=_icb->_commands[_index];slot.kind=MetalICB::Kind::Groups;slot.threads=threads;slot.local=local;
    [_icb->_commandsLock unlock];
}
- (void)concurrentDispatchThreads:(MTLSize)threads threadsPerThreadgroup:(MTLSize)local {
    // AGX A8 and A9 preserve the existing group record on this selector.
    // Creation still rejects descriptors requesting nonuniform dispatches.
    (void)threads;(void)local;
}
- (void)setThreadgroupMemoryLength:(NSUInteger)length atIndex:(NSUInteger)index {
    if(index>=_icb->_icbDescriptor.maxKernelThreadgroupMemoryBindCount || index>=GPU::Shader::MaxBindings) {
        MetalICB::invalid(@"Indirect threadgroup memory binding is out of bounds");return;
    }
    [_icb->_commandsLock lock];_icb->_commands[_index].localMemory[index]=length;[_icb->_commandsLock unlock];
}
- (void)setBarrierState:(BOOL)value {
    [_icb->_commandsLock lock];_icb->_commands[_index].barrier=value;[_icb->_commandsLock unlock];
}
- (void)setBarrier {[self setBarrierState:YES];}
- (void)clearBarrier {[self setBarrierState:NO];}
@end
