// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdint.h>
namespace GPU {namespace MetalTiming {
constexpr uint32_t Version=1,ReportSelector=0x1005,CopySelector=0x1006,Capacity=4096;
enum Stage : uint32_t { Library=1,Function,RenderPipeline,ComputePipeline,CompilerLock,AIRInspect,AIRLower,Backend,Commit,QueueRun,ProgramRegister,Present,PresentAtTime,PresentAfterDuration,PresentOptions,RenderEncoder,RenderEncoding,RenderEnd,KernelAllocation,KernelMapping,KernelIndexSnapshot,Preparation=RenderEncoder };
// QueueRun detail: four16-bit counts (batch attempts, index boundaries,
// other operation/dependency boundaries, capacity boundaries). argument:
// full batches[0:15], private-clear/client-index pairs[16:31], maximum batch resources[32:63].
// Preparation (stage16) detail identifies the API; argument is bytes for
// resources and zero for encoder creation. Native IDs/pointers identify the
// resource, while encoder creation uses the command-buffer timing identity.
enum PreparationKind : uint32_t { Encoder=0,ClientBufferImport,BufferAllocation,SurfaceImport,ResourceRelease,ClientReleaseCallback,AllocationLock,NativeAllocation,ImportLock,NativeImport,ReleaseLock,NativeRelease };
// NativeAllocation argument: rounded bytes[0:31], MTLResourceOptions[32:63].
// RenderEncoding spans encoder lifetime; detail/argument are elapsed Mach ticks
// inside draw encoding / inline-data setters. These are subsets of the span.
// RenderEnd detail bytes0..3: active, clear, stored and64-pixel-pitch masks;
// upper32bits: width | height<<16. argument: eight4-bit color formats,
// framebuffer-read mask[32:39], load mask[40:47], GMEM mode (1 bypass,2 replay,3 VSC)[48:49],
// planned tiled pass[50], hardware/layout candidate[51].
// KernelAllocation (stage19): one successful descriptor construction. PID is
// the caller; compositor is unclassified. identity: bytes[0:31], IOBuffer
// options[32:63]. detail: allocation ticks[0:31], kernel-map ticks[32:63].
// Pageable allocations include temporary UPL prepare/IOFlush/prefault in the
// map slot, and complete in the unmap slot. argument: full-clear ticks[0:31],
// unmap/complete ticks[32:63]. begin/end enclose all four phases, each uint32.
// KernelMapping (stage20): one successful native descriptor DMA mapping.
// identity: bytes[0:31], shared-cache backing[32]. detail: descriptor-prepare
// ticks[0:31], DMA command construction/map/segment ticks[32:63]. argument:
// physical-page index ticks[0:31], retained-leaf verification ticks[32:63].
// Four packed unsigned32 durations are subsets of begin/end, which also
// include descriptor layout checks, object creation and readiness checks.
// KernelIndexSnapshot (stage21): one indexed draw. identity is index bytes;
// argument is the operation ordinal. detail packs source-read ticks[0:31]
// and cached validation ticks[32:63]. begin/end enclose reading, validation
// and publication to the GPU snapshot. Failed validation is also recorded.
struct Record {uint32_t version=Version,stage=0;uint64_t begin=0,end=0,identity=0,detail=0,argument=0;};
struct Sample {Record record;uint64_t received=0;uint32_t pid=0,compositor=0;};
struct History {
    uint32_t version=Version,bytes=sizeof(History),count=0,next=0;
    uint64_t total=0,now=0,timebaseTicks=1000000,timebaseNS=0;
    Sample samples[Capacity];
    void append(const Record &r,uint64_t received,uint32_t pid,bool compositor) {
        samples[next]={r,received,pid,uint32_t(compositor)};
        next=(next+1)%Capacity;if(count<Capacity)++count;++total;
    }
};
static_assert(sizeof(Record)==48 && sizeof(Sample)==64 && sizeof(History)==262192,"Metal CPU timing ABI");
}}
