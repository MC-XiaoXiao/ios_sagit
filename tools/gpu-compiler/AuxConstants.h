// SPDX-License-Identifier: MIT
// Mesa 24.3.4 ir3_const.h supplies the A5xx constant-table/range conventions.
// Keep ISA and data separate: ir3_shader_assemble includes both in info.size.
static bool qgpu_no_application_ubos(nir_shader *nir) {
    nir_foreach_function_impl(impl,nir)nir_foreach_block(block,impl)nir_foreach_instr(instr,block) {
        if(instr->type!=nir_instr_type_intrinsic)continue;
        const char *name=nir_intrinsic_infos[nir_instr_as_intrinsic(instr)->intrinsic].name;
        if(strstr(name,"ubo") || !strcmp(name,"load_uniform"))return false;
    }
    return true;
}
static bool qgpu_export_aux_constants(const struct ir3_shader_variant *v,QGPUProgramDescription *p,uint32_t *data) {
    const struct ir3_const_state *c=ir3_const_state(v);
    QGPUAuxConstants *a=&p->aux;memset(a,0,sizeof(*a));
    const uint32_t codeBytes=v->constant_data_size?v->info.constant_data_offset:v->info.size;
    if(!codeBytes || (codeBytes&3) || codeBytes>QGPU_MAX_CODE_WORDS*4 ||
        codeBytes<v->instrlen*128 || codeBytes>(v->instrlen+1)*128 ||
        codeBytes>v->info.size)return false;
    // Data starts at Mesa's 64-byte boundary. Pad only the ISA copy to
    // the wire ABI's 128-byte unit; never copy table words as instructions.
    p->codeWords=((codeBytes+127)&~127u)/4;
    const unsigned app=p->ubo.mask;
    if(!v->constant_data_size && !app)return !c->num_ubos && !c->ubo_state.num_enabled;
    if(!v->bin || v->constant_data_size>QGPU_MAX_AUX_BYTES || (v->constant_data_size&3) ||
        v->constant_data_size>v->info.size-codeBytes || c->num_ubos>(app?9u:2u) ||
        (v->constant_data_size && (c->consts_ubo.idx<0 || c->consts_ubo.idx>=(int)c->num_ubos)) ||
        c->ubo_state.num_enabled>QGPU_MAX_AUX_RANGES)return false;
    a->bytes=v->constant_data_size;
    if(v->constlen>c->offsets.ubo) {
        if(!c->num_ubos)return false;
        a->pointerBase=c->offsets.ubo*4;a->pointerCount=c->num_ubos;
        a->constantIndex=a->bytes?c->consts_ubo.idx:0;
    }
    for(unsigned i=0;i<c->ubo_state.num_enabled;++i) {
        const struct ir3_ubo_range *r=&c->ubo_state.range[i];
        if(r->ubo.bindless || r->ubo.global || r->end<r->start || (r->offset|r->start|r->end)&3)return false;
        if(r->offset>=v->constlen*16)continue;
        uint32_t bytes=MIN2(r->end-r->start,v->constlen*16-r->offset);
        if(!bytes)continue;
        if(a->bytes && r->ubo.block==(unsigned)c->consts_ubo.idx)
            a->ranges[a->rangeCount++]=(QGPUAuxRange){r->start/4,r->offset/4,bytes/4};
        else if(r->ubo.block<8 && (app&(1u<<r->ubo.block)))
            p->ubo.ranges[p->ubo.rangeCount++]=(QGPUUniformRange){r->ubo.block,r->start/4,r->offset/4,bytes/4};
        else return false;
    }
    if(a->bytes && !a->pointerCount && !a->rangeCount)return false;
    if(a->bytes)memcpy(data,(const uint8_t *)v->bin+codeBytes,a->bytes);
    return true;
}
