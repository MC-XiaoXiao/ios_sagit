// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdint.h>

namespace GPU { namespace MemoryPressure {
constexpr uint32_t Selector=0x100b,Version=1,MaxDrain=4;
enum Level : uint32_t { Normal,Warning,Critical };
enum Operation : uint32_t { Query,Report,Drain };
enum Flags : uint32_t { More=1,Blocked=2,Stale=4 };
struct Request {
    uint32_t version=Version,operation=Query,level=Normal,budget=0;
    uint64_t generation=0;
};
struct Snapshot {
    uint32_t version=Version,bytes=sizeof(Snapshot),level=Normal,flags=0;
    uint64_t generation=1,notifications=0,drains=0,droppedBuffers=0,droppedBytes=0,deferred=0;
    uint64_t cachedBuffers=0,cachedBytes=0;
};
static_assert(sizeof(Request)==24 && sizeof(Snapshot)==80,"memory pressure wire layout");
inline bool valid(const Request &r) {
    if(r.version!=Version || r.operation>Drain)return false;
    if(r.operation==Query)return !r.level && !r.budget && !r.generation;
    if(r.operation==Report)return r.level<=Critical && !r.budget && !r.generation;
    return !r.level && r.budget && r.budget<=MaxDrain && r.generation;
}
inline void add(uint64_t &value,uint64_t amount=1) {
    value=amount>UINT64_MAX-value?UINT64_MAX:value+amount;
}
// A dispatch memorypressure source ORs pending flags. Combined elevated and
// normal flags have no recoverable ordering; remain conservative until a
// subsequent unambiguous NORMAL. Unknown/private flags do not change policy.
inline bool dispatchLevel(uint64_t flags,Level &out) {
    if(flags&4)out=Critical;
    else if(flags&2)out=Warning;
    else if(flags&1)out=Normal;
    else return false;
    return true;
}
// Gate-owned advisory leases. One client's NORMAL/close cannot revoke another
// client's elevated pressure. Slots belong to the existing native registry.
template<unsigned Clients> class Controller {
    uint32_t levels_[Clients]{};
    Snapshot state_;
public:
    const Snapshot &state() const {return state_;}
    bool cacheAllowed() const {return state_.level==Normal;}
    bool report(unsigned slot,uint32_t level) {
        if(slot>=Clients || level>Critical || state_.generation==UINT64_MAX)return false;
        levels_[slot]=level;state_.level=Normal;
        for(auto value:levels_)if(value>state_.level)state_.level=value;
        ++state_.generation;add(state_.notifications);return true;
    }
    void remove(unsigned slot) {
        if(slot>=Clients)return;
        levels_[slot]=Normal;state_.level=Normal;
        for(auto value:levels_)if(value>state_.level)state_.level=value;
        // At exhaustion, draining remains disabled; teardown must still clear
        // its lease. Never wrap an old continuation back into validity.
        if(state_.generation!=UINT64_MAX)++state_.generation;
    }
    bool beginDrain(const Request &r,Snapshot &out) {
        out=state_;
        if(!valid(r) || r.operation!=Drain || r.generation!=state_.generation ||
            state_.generation==UINT64_MAX || state_.level!=Critical) {
            out.flags|=Stale;return false;
        }
        add(state_.drains);out=state_;return true;
    }
    void dropped(uint64_t bytes) {add(state_.droppedBuffers);add(state_.droppedBytes,bytes);}
    void defer() {add(state_.deferred);}
};

// One invocation bounds owned-reference destruction, not merely the number
// of nonempty pools visited. Recheck health before each release because DMA
// completion/unmap can fault after an earlier successful release.
template<typename Ready,typename Take,typename Release,typename Count>
void drain(unsigned budget,Ready ready,Take take,Release release,Count count) {
    for(unsigned i=0;i<budget;++i) {
        if(!ready())break;
        auto *buffer=take();if(!buffer)break;
        const auto bytes=buffer->length;release(buffer);count(bytes);
    }
}
} }
