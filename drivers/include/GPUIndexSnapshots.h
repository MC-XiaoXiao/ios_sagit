// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <GPUShaderProtocol.h>
#include <GPUNativeCompletion.h>

namespace GPU { namespace IndexSnapshots {
// One synchronous admission only. Entries name immutable command metadata;
// the caller must still resolve/retain the resource and check every pending
// writer and preceding batch write before using a prepared entry.
struct Plan {
    struct Entry {
        uint64_t sourceOffset=0,sourceBytes=0,elements=0;
        uintptr_t source=0;
        uint32_t resource=0,indexSize=0,count=0,primitive=0,offset=0;
        int32_t baseVertex=0;
        bool ready=false,restartEnabled=false;
        bool matches(const Shader::Draw &d) const {
            return resource==d.indices.resource && sourceOffset==d.indices.offset &&
                sourceBytes==d.indices.bytes && indexSize==d.indexSize &&
                count==d.count && primitive==d.primitive && baseVertex==d.baseVertex &&
                restartEnabled==Shader::primitiveRestartEnabled(d);
        }
    } entries[Native::MaxBatchCommands]{};
    unsigned count=0;
    uint64_t bytes=0,reuses=0,avoidedBytes=0;
    bool reserve(const Shader::Draw &d,bool reuse,uint32_t &offset,unsigned &slot) {
        // Match the prior allocator: resource validity is checked by the caller
        // before lookup, so a null resource still returns BadArgument there.
        if(!d.indexSize || !d.indices.bytes)return false;
        if(reuse)for(unsigned i=0;i<count;++i)if(entries[i].matches(d)) {
            offset=entries[i].offset;slot=i;return true;
        }
        uint32_t next=0;auto total=bytes;
        if(count==Native::MaxBatchCommands || !Native::appendIndexSnapshot(d.indices.bytes,total,next))return false;
        auto &e=entries[count];e.sourceOffset=d.indices.offset;e.sourceBytes=d.indices.bytes;
        e.resource=d.indices.resource;e.indexSize=d.indexSize;e.count=d.count;
        e.primitive=d.primitive;e.baseVertex=d.baseVertex;e.offset=next;
        e.restartEnabled=Shader::primitiveRestartEnabled(d);
        offset=next;slot=count++;bytes=total;return true;
    }
    enum Result {Missing,Prepared,Stale};
    Result lookup(unsigned slot,uintptr_t source,uint64_t &elements) {
        if(slot>=count || !source)return Stale;
        const auto &e=entries[slot];if(!e.ready)return Missing;
        // A matching numeric handle never authorizes a different resolved view.
        if(e.source!=source)return Stale;
        elements=e.elements;++reuses;avoidedBytes+=e.sourceBytes;return Prepared;
    }
    bool prepare(unsigned slot,uintptr_t source,uint64_t elements) {
        if(slot>=count || !source || entries[slot].ready)return false;
        auto &e=entries[slot];e.source=source;e.elements=elements;e.ready=true;return true;
    }
};
} }
