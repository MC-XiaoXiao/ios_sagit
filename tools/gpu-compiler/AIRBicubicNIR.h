// SPDX-License-Identifier: BSD-2-Clause
// AIR constexpr bicubic over 8-bit unsigned normalized texture channels.
// The measured Metal texel placement and weight grid are documented in
// metal2vulkan at 720ef1ce: lower/sampler/{position,bicubic}.rs and metal/bicubic.rs.

    struct BicubicAxis {
        nir_def *base, *extent, *weights;
        unsigned address;
    };

    BicubicAxis bicubicAxis(nir_def *coord,nir_def *extent,nir_def *small,unsigned address,bool normalized) {
        auto last=nir_iadd_imm(&b,extent,-1);
        auto x=coord;
        if(normalized) {
            if(address==Shader::Repeat) {
                // Repeat first wraps the normalized coordinate. On NPOT axes
                // round the subtraction up, and on POT axes round it down.
                auto period=nir_ffloor(&b,coord);
                auto wrapped=nir_fsub(&b,coord,period);
                auto restored=nir_fadd(&b,wrapped,period);
                auto powerOfTwo=nir_ieq_imm(&b,nir_iand(&b,extent,last),0);
                auto roundUp=nir_b2i32(&b,nir_flt(&b,restored,coord));
                auto roundDown=nir_b2i32(&b,nir_flt(&b,coord,restored));
                x=nir_iadd(&b,wrapped,nir_bcsel(&b,powerOfTwo,nir_ineg(&b,roundDown),roundUp));
            }
            auto product=nir_fmul(&b,x,nir_u2f32(&b,extent));
            // An even product rounded towards zero has its discarded bits
            // equal to exactly half an ULP. Increment the magnitude there.
            auto shift=nir_isub(&b,nir_ushr_imm(&b,product,23),nir_ushr_imm(&b,x,23));
            auto discarded=nir_ishl(&b,nir_umul24(&b,x,extent),nir_isub(&b,u(31),shift));
            x=nir_iadd(&b,product,nir_b2i32(&b,nir_ieq_imm(&b,discarded,0x40000000)));
        }
        // Beyond this interval every tap clamps to the same edge or border.
        x=nir_fmin(&b,nir_fmax(&b,x,nir_imm_float(&b,-2)),nir_u2f32(&b,nir_iadd_imm(&b,extent,2)));
        auto scaled=nir_fmul_imm(&b,x,256.0f);
        auto floor=nir_ffloor(&b,scaled);
        auto nearest=nir_iadd(&b,nir_f2i32(&b,floor),nir_b2i32(&b,nir_fge_imm(&b,nir_fsub(&b,scaled,floor),0.5f)));
        // Texel centers lie at half-integers. The fraction is rounded up
        // at a tie to steps of 1/256.
        auto position=nir_iadd_imm(&b,nearest,-128);
        auto base=nir_ishr_imm(&b,position,8);
        auto k=nir_iand_imm(&b,position,255);
        auto square=nir_umul24(&b,k,k);
        auto cube=nir_umul24(&b,square,k);
        auto linear=nir_ishl_imm(&b,k,8);
        auto inRange=[&](unsigned first,unsigned last) {
            return nir_ult_imm(&b,nir_iadd_imm(&b,k,-int(first)),last-first+1);
        };
        // Apple uses a fixed-point Catmull-Rom table, with two precisions
        // for the cubic term. The resulting weights sum to 65536.
        auto fine=nir_ior(&b,nir_ior(&b,inRange(76,95),inRange(161,176)),nir_ieq_imm(&b,k,255));
        auto cubic=nir_bcsel(&b,fine,nir_ushr_imm(&b,nir_iadd_imm(&b,cube,128),8),
                             nir_ishl_imm(&b,nir_ushr_imm(&b,nir_iadd_imm(&b,cube,2048),12),4));
        auto outerLeft=nir_ishr_imm(&b,nir_isub(&b,nir_ishl_imm(&b,square,1),nir_iadd(&b,cubic,linear)),1);
        auto innerLeft=nir_ushr_imm(&b,nir_iadd_imm(&b,nir_isub(&b,nir_imul_imm(&b,cubic,3),
                                                              nir_imul_imm(&b,square,5)),131073),1);
        auto outerRight=nir_ishr_imm(&b,nir_isub(&b,cubic,square),1);
        auto innerRight=nir_isub(&b,u(65536),nir_iadd(&b,nir_iadd(&b,outerLeft,innerLeft),outerRight));
        auto weights=nir_vec4(&b,nir_bcsel(&b,small,u(0),outerLeft),
                                 nir_bcsel(&b,small,nir_isub(&b,u(65536),linear),innerLeft),
                                 nir_bcsel(&b,small,linear,innerRight),
                                 nir_bcsel(&b,small,u(0),outerRight));
        return {base,extent,weights,address};
    }

    nir_def *bicubicTap(const BicubicAxis &axis,nir_def *tap,nir_def *&valid) {
        auto index=nir_iadd_imm(&b,nir_iadd(&b,axis.base,tap),-1);
        auto extent=axis.extent;
        if(axis.address==Shader::Repeat) {
            // A wrapped footprint extends at most two taps beyond an edge.
            auto positive=nir_bcsel(&b,nir_ilt_imm(&b,index,0),nir_iadd(&b,index,extent),index);
            auto wrapped=nir_bcsel(&b,nir_uge(&b,positive,extent),nir_isub(&b,positive,extent),positive);
            return nir_bcsel(&b,nir_ieq_imm(&b,extent,1),u(0),wrapped);
        }
        if(axis.address>=Shader::ClampToZero)valid=nir_ult(&b,index,extent);
        return nir_imin(&b,nir_imax(&b,index,u(0)),nir_iadd_imm(&b,extent,-1));
    }

    nir_def *bicubicBorder(nir_def *info,unsigned color) {
        auto format=nir_iand_imm(&b,c(info,3),255);
        auto r=nir_ieq_imm(&b,format,Shader::R8),rg=nir_ieq_imm(&b,format,Shader::RG8);
        auto alphaOnly=nir_ieq_imm(&b,format,Shader::A8),missingAlpha=nir_ior(&b,r,rg);
        auto zero=nir_imm_float(&b,0),one=nir_imm_float(&b,1);
        auto alpha=color==2?one:nir_b2f32(&b,color==1?nir_inot(&b,alphaOnly):missingAlpha);
        auto red=color==2?nir_b2f32(&b,nir_inot(&b,alphaOnly)):zero;
        auto green=color==2?nir_b2f32(&b,nir_inot(&b,nir_ior(&b,r,alphaOnly))):zero;
        auto blue=color==2?nir_b2f32(&b,nir_inot(&b,nir_ior(&b,missingAlpha,alphaOnly))):zero;
        return swizzleImage(nir_vec4(&b,red,green,blue,alpha),
                            nir_iand_imm(&b,nir_ushr_imm(&b,c(info,3),16),4095),false);
    }

    nir_def *bicubicNormalized8(nir_def *step) {
        // Convert the exact ratio step / (16*255) to float32. Scale the
        // numerator to [4080, 8160) and divide its mantissa by 255. The
        // divisor is odd after removing the factor 16, so no tie is possible.
        auto exponent=nir_isub(&b,u(12),nir_ufind_msb(&b,nir_umax(&b,step,u(1))));
        auto scaled=nir_ishl(&b,step,exponent);
        auto needsShift=nir_uge_imm(&b,scaled,8160);
        exponent=nir_isub(&b,exponent,nir_b2i32(&b,needsShift));
        scaled=nir_ushr(&b,scaled,nir_b2i32(&b,needsShift));
        auto mantissa=nir_udiv_imm(&b,nir_iadd_imm(&b,nir_ishl_imm(&b,scaled,19),127),255);
        auto bits=nir_iadd(&b,nir_ishl_imm(&b,nir_isub(&b,u(126),exponent),23),mantissa);
        return nir_bcsel(&b,nir_ieq_imm(&b,step,0),u(0),bits);
    }

    nir_def *sampleBicubic(const AIRTextureBinding &binding,nir_def *coord,nir_def *layer,
                          const QGPUConstantSampler &sampler) {
        // This sampler has no mip filter. Explicit levels, gradients, bias
        // and implicit derivatives all read the same base level.
        const bool exact=b.exact;
        b.exact=true;
        auto info=uniform("_qbicubic_info",4,binding.slot);
        auto small=nir_ior(&b,nir_ult_imm(&b,c(info,0),4),nir_ult_imm(&b,c(info,1),4));
        auto s=Shader::addressMode(sampler,0),t=Shader::addressMode(sampler,1);
        auto x=bicubicAxis(c(coord,0),c(info,0),small,s,sampler.normalized);
        auto y=bicubicAxis(c(coord,1),c(info,1),small,t,sampler.normalized);
        auto border=(s>=Shader::ClampToZero || t>=Shader::ClampToZero)?bicubicBorder(info,sampler.borderColor):nullptr;
        if(layer)layer=nir_umin(&b,layer,nir_iadd_imm(&b,c(info,2),-1));
        auto totalHigh=nir_local_variable_create(b.impl,glsl_ivec4_type(),"bicubic_high");
        auto totalLow=nir_local_variable_create(b.impl,glsl_uvec4_type(),"bicubic_low");
        auto row=nir_local_variable_create(b.impl,glsl_ivec4_type(),"bicubic_row");
        auto tapIndex=nir_local_variable_create(b.impl,glsl_uint_type(),"bicubic_tap");
        auto zero=nir_imm_ivec4(&b,0,0,0,0);
        nir_store_var(&b,totalHigh,zero,15);
        nir_store_var(&b,totalLow,zero,15);
        nir_store_var(&b,row,zero,15);
        nir_store_var(&b,tapIndex,u(0),1);
        // Keep a single loop so a shader with several samples still fits
        // the A540 instruction limit. Each row combines before widening.
        auto loop=nir_push_loop(&b);
        loop->control=nir_loop_control_dont_unroll;
        auto index=nir_load_var(&b,tapIndex);
        auto i=nir_iand_imm(&b,index,3),j=nir_ushr_imm(&b,index,2);
        nir_def *validX=nullptr,*validY=nullptr;
        auto tapX=bicubicTap(x,i,validX),tapY=bicubicTap(y,j,validY);
        auto point=layer?nir_vec3(&b,tapX,tapY,layer):nir_vec2(&b,tapX,tapY);
        auto tap=tex(nir_texop_txf,QGPU_BICUBIC_FETCH_BASE+binding.shape*8+binding.slot,point,u(0),
                     nullptr,nullptr,binding.shape);
        auto valid=validX && validY?nir_iand(&b,validX,validY):validX?validX:validY;
        if(valid)tap=nir_bcsel(&b,valid,tap,border);
        auto code=nir_f2i32(&b,nir_fadd_imm(&b,nir_fmul_imm(&b,tap,255.0f),0.5f));
        auto wx=nir_vector_extract(&b,x.weights,i);
        auto sum=nir_iadd(&b,nir_load_var(&b,row),nir_imul24(&b,code,wx));
        nir_push_if(&b,nir_ieq_imm(&b,i,3));
        auto wy=nir_vector_extract(&b,y.weights,j);
        // Reassemble the wide row product from 16-bit pieces. When wy is
        // positive, the low product fits uint32. The negative lobes are
        // small enough for the negative low product to fit int32.
        auto lowProduct=nir_imul24(&b,nir_iand_imm(&b,sum,65535),wy);
        auto highProduct=nir_imul24(&b,nir_ishr_imm(&b,sum,16),wy);
        auto highCarry=nir_bcsel(&b,nir_ilt_imm(&b,wy,0),nir_ishr_imm(&b,lowProduct,16),
                                                          nir_ushr_imm(&b,lowProduct,16));
        auto high=nir_iadd(&b,highProduct,highCarry);
        nir_store_var(&b,totalHigh,nir_iadd(&b,nir_load_var(&b,totalHigh),high),15);
        nir_store_var(&b,totalLow,nir_iadd(&b,nir_load_var(&b,totalLow),nir_iand_imm(&b,lowProduct,65535)),15);
        nir_store_var(&b,row,zero,15);
        nir_push_else(&b,nullptr);
        nir_store_var(&b,row,sum,15);
        nir_pop_if(&b,nullptr);
        nir_store_var(&b,tapIndex,nir_iadd_imm(&b,index,1),1);
        nir_push_if(&b,nir_ieq_imm(&b,index,15));
        nir_jump(&b,nir_jump_break);
        nir_pop_if(&b,nullptr);
        nir_pop_loop(&b,loop);
        // The 8-bit grid has sixteen steps per code. Two weights have
        // 32 fractional bits; 16 are in the low accumulation above.
        auto total=nir_iadd(&b,nir_load_var(&b,totalHigh),nir_ushr_imm(&b,nir_load_var(&b,totalLow),16));
        auto rounded=nir_ishr_imm(&b,nir_iadd_imm(&b,total,2048),12);
        auto result=bicubicNormalized8(nir_imin(&b,nir_imax(&b,rounded,u(0)),u(4080)));
        b.exact=exact;
        return result;
    }
