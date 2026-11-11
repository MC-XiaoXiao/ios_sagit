// SPDX-License-Identifier: MIT
// Keep the existing byte guards. Only kernel-authored eligibility flags may
// select UBO loads; a physical write alias retains the guarded SSBO path.
static unsigned qgpu_uniform_mask(nir_shader *nir) {
    unsigned mask=0;
    nir_foreach_function_impl(impl,nir)nir_foreach_block(block,impl)nir_foreach_instr(instr,block) {
        if(instr->type!=nir_instr_type_intrinsic)continue;
        nir_intrinsic_instr *in=nir_instr_as_intrinsic(instr);
        if(in->intrinsic!=nir_intrinsic_load_ubo || !nir_src_is_const(in->src[0]))continue;
        unsigned slot=nir_src_as_uint(in->src[0]);if(slot<8)mask|=1u<<slot;
    }
    return mask;
}
static void qgpu_describe_uniforms(nir_shader *nir,QGPUProgramDescription *p) {
    memset(&p->ubo,0,sizeof(p->ubo));p->ubo.mask=qgpu_uniform_mask(nir);
    if(p->ubo.mask){p->ubo.flagBase=qgpu_base_memory_constants(p);p->bufferMask|=p->ubo.mask;}
}
static bool qgpu_lower_uniform_buffers(nir_shader *nir,QGPUProgramDescription *p) {
    struct util_dynarray loads;util_dynarray_init(&loads,NULL);
    const unsigned bank=nir->info.stage==MESA_SHADER_FRAGMENT?QGPU_FRAGMENT_BUFFER_BASE:0;
    unsigned writes=0,mask=0;
    nir_foreach_function_impl(impl,nir)nir_foreach_block(block,impl)nir_foreach_instr(instr,block) {
        if(instr->type!=nir_instr_type_intrinsic)continue;
        nir_intrinsic_instr *in=nir_instr_as_intrinsic(instr);unsigned source;
        if(in->intrinsic==nir_intrinsic_store_ssbo)source=1;
        else if(in->intrinsic==nir_intrinsic_ssbo_atomic || in->intrinsic==nir_intrinsic_ssbo_atomic_swap)source=0;
        else continue;
        if(!nir_src_is_const(in->src[source]))continue;
        unsigned slot=nir_src_as_uint(in->src[source]);if(slot>=bank && slot-bank<8)writes|=1u<<(slot-bank);
    }
    nir_foreach_function_impl(impl,nir)nir_foreach_block(block,impl)nir_foreach_instr(instr,block) {
        if(instr->type!=nir_instr_type_intrinsic)continue;
        nir_intrinsic_instr *in=nir_instr_as_intrinsic(instr);
        if(in->intrinsic!=nir_intrinsic_load_ssbo || in->def.bit_size!=32 ||
            !(nir_intrinsic_access(in)&ACCESS_NON_WRITEABLE) ||
            (nir_intrinsic_access(in)&(ACCESS_VOLATILE|ACCESS_COHERENT)) ||
            !nir_src_is_const(in->src[0]))continue;
        unsigned slot=nir_src_as_uint(in->src[0]);
        if(slot<bank || slot-bank>=8 || (writes&(1u<<(slot-bank))))continue;
        mask|=1u<<(slot-bank);util_dynarray_append(&loads,nir_intrinsic_instr *,in);
    }
    const unsigned flags=qgpu_base_memory_constants(p);
    util_dynarray_foreach(&loads,nir_intrinsic_instr *,item) {
        nir_intrinsic_instr *in=*item;nir_builder b=nir_builder_at(nir_before_instr(&in->instr));
        unsigned slot=nir_src_as_uint(in->src[0])-bank;
        nir_def *enabled=nir_load_const_ir3(&b,1,32,nir_imm_int(&b,flags),.base=0);
        nir_push_if(&b,nir_ine_imm(&b,nir_iand_imm(&b,enabled,1u<<slot),0));
        nir_def *value=nir_load_ubo(&b,in->num_components,32,nir_imm_int(&b,slot),in->src[1].ssa,
            .access=ACCESS_NON_WRITEABLE,.align_mul=nir_intrinsic_align_mul(in),
            .align_offset=nir_intrinsic_align_offset(in),.range_base=0,.range=UINT32_MAX);
        nir_push_else(&b,NULL);
        nir_intrinsic_instr *fallback=nir_instr_as_intrinsic(nir_instr_clone(nir,&in->instr));
        nir_builder_instr_insert(&b,&fallback->instr);nir_pop_if(&b,NULL);
        nir_def_rewrite_uses(&in->def,nir_if_phi(&b,value,&fallback->def));nir_instr_remove(&in->instr);
    }
    util_dynarray_fini(&loads);
    if(mask) {
        nir->info.num_ubos=util_last_bit(mask);nir->info.first_ubo_is_default_ubo=false;
        nir_foreach_function_impl(impl,nir)nir_metadata_preserve(impl,nir_metadata_none);
        nir_validate_shader(nir,"after guarded uniform buffer alternatives");
    }
    qgpu_describe_uniforms(nir,p);return mask!=0;
}
