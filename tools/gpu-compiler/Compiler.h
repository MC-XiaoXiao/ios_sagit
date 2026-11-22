// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <GPUJITProtocol.h>
#ifdef __cplusplus
#include <string>
#include <vector>
#include "FunctionConstants.h"
namespace GPU { namespace Compiler {
struct Entry {
    std::string name, glsl;
    QGPUProgramDescription reflection{};
    unsigned stageRegionBinding=UINT32_MAX;
    unsigned postTessellationIndexBinding=UINT32_MAX;
};
// MTLAttributeDescriptorArrayInternal supports attribute locations 0..30.
constexpr unsigned StageInputAttributeCount=31;
enum class StageInputType { Float, Int, Uint };
enum class StageInputStep { Constant, X, Y, IndexedX, IndexedY };
struct StageInputAttribute {
    unsigned location, buffer, offset, stride, components;
    StageInputType type;
    StageInputStep step;
};
struct StageInputLayout {
    std::vector<StageInputAttribute> attributes;
    unsigned indexBuffer=UINT32_MAX, indexBytes=0;
};
bool lowerAIRStageInput(const void *,size_t,std::vector<Entry> &,std::string &,const std::string &,
    const std::vector<FunctionConstantValue> &,const StageInputLayout &);
bool inspectAIRStageInput(const void *,size_t,const std::string &,bool &,std::string &);
struct PostTessellationLayout {
    unsigned controlPointBuffer=UINT32_MAX, stride=0, offset=0;
    bool indexed=false;
};
bool inspectAIRPostTessellation(const void *,size_t,const std::string &,bool &,std::string &);
bool lowerAIRPostTessellation(const void *,size_t,std::vector<Entry> &,std::string &,const std::string &,
    const std::vector<FunctionConstantValue> &,const PostTessellationLayout &);
enum class ArgumentResource : uint8_t {
    Constant, Buffer, Texture, Sampler, IndirectCommands, RenderPipeline, ComputePipeline
};
inline bool argumentPipelineResource(ArgumentResource resource) {
    return resource == ArgumentResource::RenderPipeline || resource == ArgumentResource::ComputePipeline;
}

// Internal GPU-to-CPU ICB record. A token names a registered pipeline on
// the destination ICB. The record never contains a GPU or CPU address.
constexpr unsigned MaxGPUIndirectCommands = 4096;
enum class GPUIndirectCommandKind : uint32_t { Empty, Draw, Threadgroups };
struct GPUIndirectCommand {
    uint32_t kind, pipelineToken;
    uint32_t arguments[6];
    uint32_t reserved[8];
};
static_assert(sizeof(GPUIndirectCommand) == 64);
struct ArgumentBufferMember {
    unsigned index=0,offset=0,bytes=0;
    unsigned slot=UINT32_MAX,stride=0,bufferAlignment=0;
    ArgumentResource kind=ArgumentResource::Constant;
    unsigned textureShape=0,textureAccess=0;
    bool readOnly=false,half=false,unsignedInteger=false;
    unsigned metalDataType=0,bufferAccess=0;
    std::string name;
};
struct ArgumentBufferLayout {
    unsigned binding=0,length=0,alignment=0;
    std::vector<ArgumentBufferMember> members;
    std::string name;
    bool active=false;
};
bool lowerMSL(const std::string &, std::vector<Entry> &, std::string &);
bool inspectAIREntries(const void *,size_t,std::vector<std::string> &,std::string &);
bool inspectAIRConstants(const void *,size_t,const std::string &,std::vector<FunctionConstant> &,unsigned &,std::string &);
bool lowerAIR(const void *, size_t, std::vector<Entry> &, std::string &, const std::string &selected = {},
    const std::vector<FunctionConstantValue> &constants = {});
// Serializes Mesa's standalone front end and IR3 globals. No subprocesses,
// executable CPU mappings or temporary shader files.
bool compile(const std::vector<Entry> &, uint64_t, std::vector<QGPUProgramImage> &, std::string &);
enum class AIRRoute { GLSL, NIR, GLSLFallback };
struct AIRCompileInfo {
    AIRRoute route=AIRRoute::GLSL;
    bool lowerFailed=false,nirFailureCacheHit=false;
    uint64_t lowerNS=0,backendNS=0;
    std::string nirDiagnostic;
};
struct AIRVisibleFunction { std::string name;std::vector<uint8_t> air; };
bool inspectAIRLinkage(const void *,size_t,const std::string &,unsigned &,bool &,std::string &);
bool inspectAIRLinkage(const void *,size_t,const std::string &,unsigned &,bool &,std::string &,bool *argumentBuffers);
bool inspectAIRArgumentBuffers(const void *,size_t,const std::string &,unsigned,const std::vector<FunctionConstantValue> &,
    std::vector<ArgumentBufferLayout> &,std::string &);
bool specializeVisibleAIR(const void *,size_t,const std::string &,const std::vector<FunctionConstantValue> &,std::vector<uint8_t> &,std::string &);
bool linkVisibleAIR(const void *,size_t,const std::string &,const std::vector<AIRVisibleFunction> &,
    const std::vector<FunctionConstantValue> &,std::vector<uint8_t> &,std::string &);
// Selected functions and whole AIR libraries try the direct frontend first. Every unsuccessful
// attempt is discarded before the existing GLSL compiler is invoked.
// Both routes use the same compiler mutex as compile().
bool compileAIR(const void *,size_t,uint64_t,std::vector<QGPUProgramImage> &,std::string &,
    const std::string &selected={},const std::vector<FunctionConstantValue> &constants={},
    AIRCompileInfo *info=nullptr,bool preferNIR=true);
} }
extern "C" {
#endif
__attribute__((visibility("default"))) int qgpu_compile_glsl(const char *, unsigned, QGPUProgramImage *, char *, unsigned);
#ifndef __APPLE__
int qgpu_check_buffer_guards(void);
#endif
#ifdef __cplusplus
}
#endif
