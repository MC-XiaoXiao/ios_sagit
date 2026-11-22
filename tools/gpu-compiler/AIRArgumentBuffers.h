// SPDX-License-Identifier: BSD-2-Clause
// Included in AIRRuntime.cpp after the checked LLVM metadata helpers.
namespace {
constexpr unsigned MaxArgumentBufferBytes=4096;
constexpr unsigned MaxArgumentBufferFields=64;

enum class AIRCommandOperation { Unsupported, Size, SetRenderPipeline, SetComputePipeline, Draw, Threadgroups };

AIRCommandOperation airCommandOperation(const std::string &name) {
    if(name=="air.get_size_command_buffer")return AIRCommandOperation::Size;
    if(name=="air.set_pipeline_state_render_command")return AIRCommandOperation::SetRenderPipeline;
    if(name=="air.set_pipeline_state_compute_command")return AIRCommandOperation::SetComputePipeline;
    if(name=="air.draw_primitives_render_command")return AIRCommandOperation::Draw;
    if(name=="air.concurrent_dispatch_threadgroups_compute_command")return AIRCommandOperation::Threadgroups;
    return AIRCommandOperation::Unsupported;
}

void argumentCommandUses(LLVMValueRef value,ArgumentResource kind) {
    for(auto use=LLVMGetFirstUse(value);use;use=LLVMGetNextUse(use)) {
        auto instruction=LLVMGetUser(use);
        if(!LLVMIsACallInst(instruction))fail("argument-buffer command resource escapes");
        auto callee=LLVMGetCalledValue(instruction);
        if(!LLVMIsAFunction(callee) || LLVMCountBasicBlocks(callee))fail("argument-buffer command resource escapes");
        const auto operation=airCommandOperation(name(callee));
        unsigned operand=0;
        if(kind==ArgumentResource::RenderPipeline && operation==AIRCommandOperation::SetRenderPipeline)operand=2;
        else if(kind==ArgumentResource::ComputePipeline && operation==AIRCommandOperation::SetComputePipeline)operand=2;
        else if(kind!=ArgumentResource::IndirectCommands || operation==AIRCommandOperation::Unsupported)
            fail("argument-buffer command resource type");
        const unsigned count=LLVMGetNumArgOperands(instruction);
        if(operand>=count || LLVMGetOperand(instruction,operand)!=value)
            fail("argument-buffer command resource operand");
        for(unsigned i=0;i<count;++i)
            if(i!=operand && LLVMGetOperand(instruction,i)==value)fail("argument-buffer command resource operand");
    }
}

struct AIRArgumentBufferPlan {
    std::vector<ArgumentBufferLayout> layouts;
    std::map<LLVMValueRef,ArgumentBufferMember> resourceLoads;
};

uint64_t argumentFieldOffset(LLVMTargetDataRef layout,LLVMValueRef instruction,uint64_t offset) {
    if(LLVMGetInstructionOpcode(instruction)==LLVMBitCast)return offset;
    auto element=LLVMGetGEPSourceElementType(instruction);
    for(unsigned i=1;i<unsigned(LLVMGetNumOperands(instruction));++i) {
        auto index=number(LLVMGetOperand(instruction,i));
        uint64_t bytes;
        if(i>1 && LLVMGetTypeKind(element)==LLVMStructTypeKind) {
            if(index>=LLVMCountStructElementTypes(element))fail("argument-buffer struct index");
            bytes=LLVMOffsetOfElement(layout,element,unsigned(index));
            element=LLVMStructGetTypeAtIndex(element,unsigned(index));
        } else {
            if(i>1) {
                const auto kind=LLVMGetTypeKind(element);
                if(kind!=LLVMArrayTypeKind && kind!=LLVMVectorTypeKind)fail("argument-buffer field offset");
                element=LLVMGetElementType(element);
            }
            if(LLVMGetTypeKind(element)==LLVMScalableVectorTypeKind)fail("argument-buffer scalable vector field");
            const auto stride=LLVMABISizeOfType(layout,element);
            if(!stride || index>MaxArgumentBufferBytes/stride)fail("argument-buffer field index");
            bytes=index*stride;
        }
        if(bytes>MaxArgumentBufferBytes-offset)fail("argument-buffer field offset");
        offset+=bytes;
    }
    return offset;
}

void argumentBufferUses(LLVMTargetDataRef layout,LLVMValueRef argument,
    const ArgumentBufferLayout &buffer,std::map<unsigned,std::vector<LLVMValueRef>> &loads) {
    std::vector<std::pair<LLVMValueRef,uint64_t>> pending{{argument,0}};
    std::set<LLVMValueRef> visited;
    while(!pending.empty()) {
        const auto item=pending.back();pending.pop_back();
        auto value=item.first;
        if(!visited.insert(value).second)continue;
        if(visited.size()>1024)fail("argument-buffer use limit");
        for(auto use=LLVMGetFirstUse(value);use;use=LLVMGetNextUse(use)) {
            auto user=LLVMGetUser(use);
            if(!LLVMIsAInstruction(user) || LLVMGetOperand(user,0)!=value)
                fail("argument-buffer pointer escapes");
            const auto opcode=LLVMGetInstructionOpcode(user);
            if(opcode==LLVMGetElementPtr || opcode==LLVMBitCast) {
                pending.emplace_back(user,argumentFieldOffset(layout,user,item.second));
                continue;
            }
            if(opcode!=LLVMLoad || LLVMGetVolatile(user) || LLVMGetOrdering(user)!=LLVMAtomicOrderingNotAtomic)
                fail("argument-buffer pointer is mutable or escapes");
            auto type=LLVMTypeOf(user);
            if(LLVMGetTypeKind(type)==LLVMScalableVectorTypeKind)fail("argument-buffer scalable vector load");
            const auto bytes=LLVMStoreSizeOfType(layout,type);
            if(!bytes)fail("argument-buffer load size");
            const bool pointer=LLVMGetTypeKind(type)==LLVMPointerTypeKind;
            auto field=std::find_if(buffer.members.begin(),buffer.members.end(),[&](const ArgumentBufferMember &candidate) {
                return item.second>=candidate.offset && bytes<=candidate.bytes &&
                    item.second-candidate.offset<=candidate.bytes-bytes;
            });
            if(field==buffer.members.end() || pointer!=(field->kind!=ArgumentResource::Constant))
                fail("argument-buffer load crosses a field or reads resource bytes");
            if(pointer) {
                const auto space=LLVMGetPointerAddressSpace(type);
                const bool validSpace=field->kind==ArgumentResource::Texture?space==1:
                    field->kind==ArgumentResource::Sampler?space==2:
                    field->kind==ArgumentResource::Buffer?space==1 || (space==2 && field->readOnly):space==1;
                if(item.second!=field->offset || bytes!=field->bytes || !validSpace)fail("argument-buffer resource address space");
                if(field->kind==ArgumentResource::IndirectCommands || argumentPipelineResource(field->kind))
                    argumentCommandUses(user,field->kind);
                if(loads[field->index].size()>=1024)fail("argument-buffer resource load limit");
                loads[field->index].push_back(user);
            }
        }
    }
}

GraphicsTextureBindings airTextureSlots(const std::vector<LLVMValueRef> &declarations) {
    GraphicsTextureBindings slots;
    for(auto md:declarations)
        if(AIRSpecialization::enabled(md) && has(md,"air.texture") &&
            !slots.add(number(field(md,"air.location_index"))))fail("NIR texture slots");
    slots.prepare();
    return slots;
}

AIRArgumentBufferPlan airArgumentBufferPlan(LLVMValueRef function,LLVMTargetDataRef layout,
    const std::vector<LLVMValueRef> &declarations,unsigned stage,Shader::BufferBindingMap &slots) {
    AIRArgumentBufferPlan out;
    std::vector<LLVMValueRef> arguments;
    for(auto metadata:declarations) {
        if(!has(metadata,"air.indirect_buffer") || !AIRSpecialization::enabled(metadata))continue;
        const auto position=number(node(metadata).at(0));
        const auto binding=number(field(metadata,"air.location_index"));
        const auto length=number(field(metadata,"air.arg_type_size"));
        const auto alignment=number(field(metadata,"air.arg_type_align_size"));
        if(position>=LLVMCountParams(function) || binding>=QGPU_METAL_BUFFER_BINDING_COUNT ||
            !length || length>MaxArgumentBufferBytes || !alignment || alignment>length ||
            (alignment&(alignment-1)) || length%alignment ||
            slots.physical(unsigned(binding))!=Shader::MaxBindings)
            fail("invalid argument-buffer layout");
        auto argument=LLVMGetParam(function,unsigned(position));
        auto type=LLVMTypeOf(argument);
        if(LLVMGetTypeKind(type)!=LLVMPointerTypeKind ||
            (LLVMGetPointerAddressSpace(type)!=1 && LLVMGetPointerAddressSpace(type)!=2) ||
            slots.add(unsigned(binding))==Shader::MaxBindings)fail("argument-buffer binding");
        auto members=node(field(metadata,"air.struct_type_info"));
        if(members.empty() || members.size()%7 || members.size()/7>MaxArgumentBufferFields)
            fail("argument-buffer fields require the iOS 13 static layout");
        ArgumentBufferLayout buffer{unsigned(binding),unsigned(length),unsigned(alignment),{},
            text(field(metadata,"air.arg_name")),LLVMGetFirstUse(argument)!=nullptr};
        unsigned end=0;
        std::set<unsigned> indices;
        for(size_t i=0;i<members.size();i+=7) {
            const auto offset=number(members[i]);
            const auto bytes=number(members[i+1]);
            if(offset<end || offset>length || !bytes || bytes>length-offset || number(members[i+2]) ||
                text(members[i+5])!="air.indirect_argument")fail("argument-buffer member range or nested layout");
            auto description=members[i+6];
            const auto index=number(field(description,"air.location_index"));
            if(index>UINT32_MAX || !indices.insert(unsigned(index)).second)
                fail("argument-buffer argument index");
            ArgumentBufferMember member{};
            member.index=unsigned(index);member.offset=unsigned(offset);member.bytes=unsigned(bytes);
            member.name=text(members[i+4]);
            const auto spelling=text(members[i+3]);
            member.metalDataType=constantType(spelling);
            for(auto matrix:{"float","half"}) {
                size_t prefix=std::strlen(matrix);
                if(spelling.size()==prefix+3 && spelling.compare(0,prefix,matrix)==0 &&
                    spelling[prefix]>='2' && spelling[prefix]<='4' && spelling[prefix+1]=='x' &&
                    spelling[prefix+2]>='2' && spelling[prefix+2]<='4')
                    member.metalDataType=(prefix==5?7u:20u)+3u*(spelling[prefix]-'2')+(spelling[prefix+2]-'2');
            }
            if(!has(description,"air.indirect_constant")) {
                if(bytes!=8 || offset%8 || alignment<8)fail("argument-buffer resource layout");
                if(has(description,"air.texture")) {
                    AIRTextureBinding texture;
                    if(!airTextureMetadata(text(field(description,"air.arg_type_name")),texture) ||
                        (texture.access!=1 && texture.access!=4) || (stage!=Shader::Compute && texture.unsignedInteger))
                        fail("argument-buffer texture must be read-only");
                    member.kind=ArgumentResource::Texture;
                    member.textureShape=texture.shape;member.textureAccess=texture.access;
                    member.half=texture.half;member.unsignedInteger=texture.unsignedInteger;
                } else if(has(description,"air.sampler")) {
                    if(text(field(description,"air.arg_type_name"))!="sampler")
                        fail("argument-buffer sampler type");
                    member.kind=ArgumentResource::Sampler;
                } else if(has(description,"air.command_buffer") || has(description,"air.render_pipeline_state") ||
                          has(description,"air.compute_pipeline_state")) {
                    auto type=text(field(description,"air.arg_type_name"));
                    if(stage!=Shader::Compute || type!=spelling)fail("argument-buffer command resource stage or type");
                    if(type=="command_buffer" && has(description,"air.command_buffer"))
                        member.kind=ArgumentResource::IndirectCommands;
                    else if(type=="render_pipeline_state" && has(description,"air.render_pipeline_state"))
                        member.kind=ArgumentResource::RenderPipeline;
                    else if(type=="compute_pipeline_state" && has(description,"air.compute_pipeline_state"))
                        member.kind=ArgumentResource::ComputePipeline;
                    else fail("argument-buffer command resource type");
                } else {
                    if(!has(description,"air.buffer") ||
                        (!has(description,"air.read") && !has(description,"air.read_write") && !has(description,"air.write")))
                        fail("argument-buffer resource type");
                    const auto stride=number(field(description,"air.arg_type_size"));
                    const auto resourceAlignment=number(field(description,"air.arg_type_align_size"));
                    if(!stride || stride>UINT32_MAX || !resourceAlignment || resourceAlignment>stride ||
                        (resourceAlignment&(resourceAlignment-1)))fail("argument-buffer buffer layout");
                    member.kind=ArgumentResource::Buffer;member.readOnly=has(description,"air.read");
                    member.bufferAccess=member.readOnly?0u:has(description,"air.read_write")?1u:2u;
                    if(stage==Shader::Vertex && !member.readOnly)fail("vertex argument buffers require read-only storage");
                    if(has(description,"air.struct_type_info"))member.metalDataType=1; // MTLDataTypeStruct
                    member.stride=unsigned(stride);member.bufferAlignment=unsigned(resourceAlignment);
                }
            }
            end=unsigned(offset+bytes);
            buffer.members.push_back(member);
        }
        arguments.push_back(argument);
        out.layouts.push_back(std::move(buffer));
    }
    if(out.layouts.empty())return out;
    const auto textures=airTextureSlots(declarations);
    uint32_t textureMask=0,samplerMask=0;
    for(auto metadata:declarations) {
        if(!AIRSpecialization::enabled(metadata))continue;
        if(has(metadata,"air.visible_function_table") || has(metadata,"air.imageblock"))
            fail("argument buffers cannot be combined with function tables or imageblocks");
        if(has(metadata,"air.texture")) {
            textureMask|=1u<<textures.physical(number(field(metadata,"air.location_index")));
        } else if(has(metadata,"air.sampler")) {
            const auto slot=number(field(metadata,"air.location_index"));
            if(slot>=QGPU_COMPUTE_IMAGE_COUNT)fail("argument-buffer direct sampler slot");
            samplerMask|=1u<<slot;
        }
    }
    for(size_t i=0;i<out.layouts.size();++i) {
        auto &buffer=out.layouts[i];
        std::map<unsigned,std::vector<LLVMValueRef>> loads;
        argumentBufferUses(layout,arguments[i],buffer,loads);
        for(auto &member:buffer.members) {
            auto loaded=loads.find(member.index);
            if(loaded==loads.end())continue;
            if(argumentPipelineResource(member.kind)) {
                member.slot=buffer.binding;
            } else if(member.kind==ArgumentResource::Buffer || member.kind==ArgumentResource::IndirectCommands) {
                unsigned logical=QGPU_METAL_BUFFER_BINDING_COUNT;
                do {
                    if(!logical)fail("argument-buffer logical slot limit");
                    --logical;
                } while(slots.physical(logical)!=Shader::MaxBindings);
                if(slots.add(logical)==Shader::MaxBindings)fail("argument-buffer native buffer limit");
                member.slot=logical;
            } else {
                auto &occupied=member.kind==ArgumentResource::Texture?textureMask:samplerMask;
                unsigned slot=QGPU_COMPUTE_IMAGE_COUNT;
                do {
                    if(!slot)fail("argument-buffer native image or sampler limit");
                    --slot;
                } while(occupied&(1u<<slot));
                occupied|=1u<<slot;
                member.slot=slot;
            }
            for(auto load:loaded->second)out.resourceLoads.emplace(load,member);
        }
    }
    return out;
}
}
