// SPDX-License-Identifier: MIT
#pragma once
#include <GPUNativeTiming.h>
namespace MetalExecutionTiming {
// A queue retains only this small value object while GPU jobs remain. It
// owns no command buffer, Metal resources, callbacks or transport locks.
class Interval {
    uint64_t begin_=0,end_=0,epoch_=0;bool invalid_=false;uint32_t references_=1;
public:
    void retain() {__atomic_add_fetch(&references_,1,__ATOMIC_RELAXED);}
    void release() {if(__atomic_sub_fetch(&references_,1,__ATOMIC_ACQ_REL)==0)delete this;}
    void invalidate() {__atomic_store_n(&invalid_,true,__ATOMIC_RELEASE);}
    void append(const GPU::Native::Timing::Sample &sample,uint32_t numerator,uint32_t denominator) {
        uint64_t begin=0,end=0;
        if(!GPU::Native::Timing::nanoseconds(sample,numerator,denominator,begin,end) || (epoch_ && epoch_!=sample.epoch)) {
            invalidate();return;
        }
        epoch_=sample.epoch;
        if(!begin_ || begin<begin_)__atomic_store_n(&begin_,begin,__ATOMIC_RELEASE);
        if(end>end_)__atomic_store_n(&end_,end,__ATOMIC_RELEASE);
    }
    double seconds(bool end) const {
        if(__atomic_load_n(&invalid_,__ATOMIC_ACQUIRE))return 0;
        return double(__atomic_load_n(end?&end_:&begin_,__ATOMIC_ACQUIRE))/1000000000.0;
    }
};
}
