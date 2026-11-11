// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <GPUNativeDependencies.h>

namespace MetalEvent {
using Reference=GPU::Native::Dependencies::Reference;
enum class Admission {Created,Coalesced,Reached,Full,Invalid,Exhausted};
enum class State {Ready,Pending,Ordered,Device,Failed};
template<unsigned Capacity=GPU::MaxJobs> class Timeline {
    static_assert(Capacity,"event timeline must have bounded signal storage");
public:
    struct Key {uint64_t generation=0;unsigned slot=Capacity;};
    struct Observation {State state=State::Pending;Reference source{};uint32_t error=0;};
private:
    struct Signal {uint64_t generation=0,value=0;Reference source{};} signals_[Capacity]{};
    uint64_t published_=0,generation_=0,failedThrough_=0;
    uint32_t failure_=0;
    static bool same(const Reference &a,const Reference &b) {return a.queue==b.queue && a.identity==b.identity && a.token==b.token;}
public:
    uint64_t published() const {return published_;}
    unsigned pending() const {unsigned n=0;for(const auto &s:signals_)n+=s.generation!=0;return n;}
    // CPU publication is supplied only by the existing actual native
    // retirement path (or the legacy CPU signal after waitNative()).
    void publish(uint64_t value) {if(value>published_)published_=value;}
    Admission announce(uint64_t value,const Reference &source,Key &key) {
        key={};if(value<=published_)return Admission::Reached;
        if(!GPU::Native::Dependencies::valid(source))return Admission::Invalid;
        unsigned empty=Capacity;
        for(unsigned i=0;i<Capacity;++i) {
            auto &s=signals_[i];
            if(!s.generation){if(empty==Capacity)empty=i;continue;}
            if(same(s.source,source)) {
                if(value>s.value)s.value=value;
                key={s.generation,i};return Admission::Coalesced;
            }
        }
        if(empty==Capacity)return Admission::Full;
        if(generation_==UINT64_MAX)return Admission::Exhausted;
        signals_[empty]={++generation_,value,source};key={generation_,empty};return Admission::Created;
    }
    bool complete(Key key,uint32_t error) {
        if(!key.generation || key.slot>=Capacity || signals_[key.slot].generation!=key.generation)return false;
        const auto value=signals_[key.slot].value;
        if(!error)publish(value);
        else if(value>=failedThrough_){failedThrough_=value;failure_=error;}
        signals_[key.slot]={};return true;
    }
    Observation observe(uint64_t value,uint64_t queue=0,uint64_t identity=0) const {
        if(value<=published_)return {State::Ready,{ },0};
        const Signal *selected=nullptr;
        for(const auto &s:signals_)if(s.generation && s.value>=value && (!selected || s.generation<selected->generation))selected=&s;
        if(selected) {
            const auto &source=selected->source;
            return {source.queue==queue && source.identity==identity?State::Ordered:State::Device,source,0};
        }
        return failure_ && value<=failedThrough_?Observation{State::Failed,{},failure_}:Observation{};
    }
};
} // namespace MetalEvent
