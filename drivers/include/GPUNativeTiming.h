// SPDX-License-Identifier: MIT
#pragma once
#include <GPUUserProtocol.h>
namespace GPU { namespace Native { namespace Timing {
constexpr uint32_t Selector=0x100e,Version=1;
// CP always-on ticks use retained GPUCC RBBMTIMER/XO19.2MHz, independently
// of GPU core DVFS. CPU before/after bracket a read of that same counter.
struct Sample {
    uint32_t version=Version,bytes=sizeof(Sample);
    uint64_t token=0,epoch=0,begin=0,end=0,cpuBefore=0,cpuAfter=0,gpuAnchor=0;
};
static_assert(sizeof(Sample)==64,"owned retired GPU timing ABI");
class History {
    Sample samples[MaxJobs]{};uint32_t next=0;
public:
    void append(const Sample &sample) {samples[next]=sample;next=(next+1)%MaxJobs;}
    bool copy(uint64_t token,Sample &out) const {
        if(!token)return false;
        for(const auto &s:samples)if(s.token==token){out=s;return true;}
        return false;
    }
};
inline bool nanoseconds(const Sample &s,uint32_t numerator,uint32_t denominator,uint64_t &begin,uint64_t &end) {
    begin=end=0;
    if(s.version!=Version || s.bytes!=sizeof(s) || !s.token || !s.epoch || !s.begin || s.end<s.begin ||
        s.gpuAnchor<s.end || !s.cpuBefore || s.cpuAfter<s.cpuBefore || !numerator || !denominator ||
        s.cpuAfter>UINT64_MAX/numerator || s.gpuAnchor-s.begin>UINT64_MAX/625)return false;
    const uint64_t bracket=(s.cpuAfter-s.cpuBefore)*numerator/denominator;
    if(bracket>100000)return false; // Descheduled or unstable calibration: unavailable, never CPU timing.
    const uint64_t anchor=s.cpuBefore*numerator/denominator+bracket/2;
    const uint64_t delta=(s.gpuAnchor-s.begin)*625/12;
    const uint64_t duration=(s.end-s.begin)*625/12;
    if(delta>anchor || duration>UINT64_MAX-(anchor-delta))return false;
    begin=anchor-delta;end=begin+duration;return begin!=0;
}
} } }
