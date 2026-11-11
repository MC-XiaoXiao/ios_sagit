// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace GPU { namespace JobRing {
// Detach one owned record to the old tail without a whole-record stack copy.
// No allocation, destruction or callback while slots hold partial byte swaps.
// The owner gate must exclude observers until the rotation has finished.
template<class Job> bool detach(Job *jobs,uint32_t capacity,uint32_t head,uint32_t &count,uint32_t offset,uint32_t &tail) {
    static_assert(__is_trivially_copyable(Job),"job ownership moves as object representation");
    if(!jobs || !capacity || head>=capacity || !count || count>capacity || offset>=count)return false;
    for(uint32_t n=offset;n+1<count;++n) {
        auto *a=reinterpret_cast<unsigned char *>(&jobs[(head+n)%capacity]);
        auto *b=reinterpret_cast<unsigned char *>(&jobs[(head+n+1)%capacity]);
        size_t byte=0;
        for(;byte+sizeof(uint64_t)<=sizeof(Job);byte+=sizeof(uint64_t)) {
            uint64_t left,right;
            __builtin_memcpy(&left,a+byte,sizeof(left));__builtin_memcpy(&right,b+byte,sizeof(right));
            __builtin_memcpy(a+byte,&right,sizeof(right));__builtin_memcpy(b+byte,&left,sizeof(left));
        }
        for(;byte<sizeof(Job);++byte){const auto saved=a[byte];a[byte]=b[byte];b[byte]=saved;}
    }
    tail=(head+--count)%capacity;return true;
}
} }
