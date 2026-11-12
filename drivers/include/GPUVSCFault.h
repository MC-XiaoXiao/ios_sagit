// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace GPU { namespace VSCFault {
constexpr uint32_t Version=1,Capacity=16,SampleBytes=64;
enum Flags : uint32_t {Malformed=1,OutsideScratch=2,CapacityExceeded=4,AfterHalt=8};
struct Stream {
    uint64_t address,sizeAddress;
    uint32_t reportedSize,capturedBytes,bins,selectedBins;
    uint8_t data[SampleBytes];
};
struct Snapshot {
    uint32_t version,bytes,count,flags,pid,sequence,parsedWords,reserved;
    uint64_t rootAddress,scratchAddress;
    Stream streams[Capacity];
};
static_assert(sizeof(Stream)==96 && sizeof(Snapshot)==1584,"bounded VSC fault snapshot ABI");
inline bool span(uint64_t base,uint64_t bytes,uint64_t address,uint64_t count,uint64_t &offset) {
    if(address<base)return false;
    offset=address-base;return offset<=bytes && count<=bytes-offset && offset<=SIZE_MAX;
}
// Parse only the retained kernel-generated root. Never follow an IB address
// or inspect a client resource. Both VSC pointers must belong to this exact
// job's still-owned private scratch; all reads remain within that allocation.
inline bool extract(const uint32_t *root,uint32_t words,uint64_t rootAddress,
    const uint8_t *scratch,uint64_t scratchBytes,uint64_t scratchAddress,Snapshot &out) {
    __builtin_memset(&out,0,sizeof(out));out.version=Version;out.bytes=sizeof(out);
    out.rootAddress=rootAddress;out.scratchAddress=scratchAddress;
    if(!root || !scratch || !words || words>16384 || scratchBytes>SIZE_MAX)return false;
    for(uint32_t at=0;at<words;) {
        const uint32_t header=root[at++],kind=header>>28;
        if(!header)break;
        if(kind!=4 && kind!=7){out.flags|=Malformed;break;}
        const uint32_t count=header&(kind==4?0x7fu:0x3fffu);
        if(count>words-at){out.flags|=Malformed;break;}
        const auto *p=root+at;
        if(kind==7 && ((header>>16)&0x7f)==0x2f) {
            if(count!=5){out.flags|=Malformed;break;}
            const uint32_t bins=(p[0]>>16)&63,bin=(p[0]>>22)&31;
            if(!bins || bins>32 || bin>=bins){out.flags|=Malformed;break;}
            const uint64_t address=p[1]|(uint64_t(p[2])<<32),sizeAddress=p[3]|(uint64_t(p[4])<<32);
            uint64_t dataOffset=0,sizeOffset=0;
            if(!span(scratchAddress,scratchBytes,address,1,dataOffset) ||
                !span(scratchAddress,scratchBytes,sizeAddress,4,sizeOffset))out.flags|=OutsideScratch;
            else {
                uint32_t index=0;
                while(index<out.count && (out.streams[index].address!=address || out.streams[index].sizeAddress!=sizeAddress))++index;
                if(index==Capacity)out.flags|=CapacityExceeded;
                else {
                    auto &stream=out.streams[index];
                    if(index==out.count) {
                        ++out.count;stream.address=address;stream.sizeAddress=sizeAddress;stream.bins=bins;
                        __builtin_memcpy(&stream.reportedSize,scratch+sizeOffset,4);
                        const uint64_t available=scratchBytes-dataOffset;
                        stream.capturedBytes=uint32_t(available<SampleBytes?available:SampleBytes);
                        __builtin_memcpy(stream.data,scratch+dataOffset,stream.capturedBytes);
                    }
                    stream.selectedBins|=1u<<bin;
                }
            }
        }
        at+=count;out.parsedWords=at;
    }
    return out.count!=0;
}
} }
