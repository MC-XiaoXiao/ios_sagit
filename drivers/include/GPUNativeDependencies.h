// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <GPUNativeProtocol.h>

namespace GPU { namespace Native { namespace Dependencies {
// Native-only, pointer-free metadata for a standalone barrier job. Never
// accepted by the diagnostic PM4 transport or mixed into shader/pass payloads.
constexpr uint32_t WaitOpcode=0x51445754,MaxSources=MaxJobs;
constexpr uint32_t SubmittedWaitOpcode=0x51445755;
inline bool isWait(uint32_t opcode) {return opcode==WaitOpcode || opcode==SubmittedWaitOpcode;}
constexpr uint32_t StatisticsSelector=0x1008;
struct Statistics {uint32_t version=1,bytes=sizeof(Statistics);uint64_t barriers=0,gpuWaits=0;};
static_assert(sizeof(Statistics)==24,"owned queue dependency statistics ABI");
struct Reference {uint64_t queue=0,identity=0,token=0;};
inline bool valid(const Reference &r) {
    return r.queue && r.queue<=UINT32_MAX && r.identity && r.token && r.token!=UINT64_MAX;
}
inline Command command(const Reference &r,bool submittedOnly=false) {
    return {submittedOnly?SubmittedWaitOpcode:WaitOpcode,0,r.queue,r.identity,uint32_t(r.token),uint32_t(r.token>>32)};
}
inline bool decode(const Command &c,Reference &r) {
    Reference value{c.destination,c.offset,uint64_t(c.bytes)|(uint64_t(c.value)<<32)};
    if(!isWait(c.opcode) || c.reserved || !valid(value))return false;
    r=value;return true;
}
// All metadata belongs to this one barrier. It cannot silently change the
// meaning or offsets of a normal draw/dispatch batch or attachment descriptor.
inline bool layout(const Command *commands,uint32_t count,uint32_t version) {
    if(!commands || !count || count>MaxSources || version!=CommandVersion)return false;
    for(uint32_t i=0;i<count;++i) {
        Reference r;if(!decode(commands[i],r))return false;
        for(uint32_t j=0;j<i;++j)if(commands[j].destination==r.queue && commands[j].offset==r.identity &&
            commands[j].bytes==uint32_t(r.token) && commands[j].value==uint32_t(r.token>>32))return false;
    }
    return true;
}
class Identity {
    uint64_t queue_=0,identity_=0;
public:
    bool bind(const QueueData &queue) {
        if(queue_ || identity_ || !queue.id || queue.id>UINT32_MAX || !queue.uniqueID)return false;
        queue_=queue.id;identity_=queue.uniqueID;return true;
    }
    bool matches(const Reference &r) const {return valid(r) && queue_==r.queue && identity_==r.identity;}
};
enum class State {Ready,Unsubmitted,Device,Retirement,Failed};
enum class Admission {Invalid,Deferred,Ready};
inline Admission admission(bool authorized,bool retired,bool found,bool posted,bool receiptValid,bool submittedOnly) {
    if(!authorized || (!retired && !found) || (!retired && posted && !receiptValid))return Admission::Invalid;
    if(!retired && submittedOnly && !posted)return Admission::Deferred;
    return Admission::Ready;
}
// The caller retains an already-admitted producer. A future/unknown token is
// rejected before this state machine and never becomes a CP polling address.
inline State state(bool done,bool success,bool submitted,bool deviceOnly,bool receiptValid) {
    if(done)return success?State::Ready:State::Failed;
    if(!submitted)return State::Unsubmitted;
    if(!deviceOnly)return State::Retirement;
    return receiptValid?State::Device:State::Failed;
}
} } }
