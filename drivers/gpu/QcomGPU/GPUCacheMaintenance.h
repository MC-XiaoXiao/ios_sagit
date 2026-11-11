// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdint.h>
#include <GPUMappingBounds.h>
namespace GPU { namespace CacheMaintenance {
struct Statistics {
    uint64_t operations=0,bytes=0,duplicateOperations=0,duplicateBytes=0,failures=0;
    uint64_t wholeBackingBytes=0,selectedTransitions=0;
};
// All views synchronize their complete root descriptor. Coalesce only that
// exact identity within one ownership transition. Different descriptors can
// have overlapping physical pages and different extents; keep both operations.
// No state survives a GPU submission, retirement, or recovery epoch.
template<class Buffer> bool synchronize(Buffer *const *buffers,uint32_t count,
    Statistics &stats,bool stopOnFailure) {
    bool success=true;
    for(uint32_t i=0;i<count;++i) {
        const auto *root=buffers[i]->backing();
        bool duplicate=false;
        for(uint32_t j=0;j<i;++j)if(buffers[j]->backing()==root){duplicate=true;break;}
        const uint64_t bytes=root->cacheMaintenanceBytes();
        if(duplicate) {
            if(bytes){++stats.duplicateOperations;stats.duplicateBytes+=bytes;}
            continue;
        }
        if(bytes){++stats.operations;stats.bytes+=bytes;stats.wholeBackingBytes+=bytes;}
        if(!root->synchronize()) {
            ++stats.failures;success=false;
            if(stopOnFailure)break;
        }
    }
    return success;
}
// The exact immutable plan used to authorize this job's PTEs also bounds its
// cache footprint. Unknown/overflow/full texture accesses retain whole-root
// maintenance. Separate physical aliases are never coalesced by this helper.
template<class Buffer> bool canReduce(Buffer *const *buffers,uint32_t count,const MappingBounds::Plan &plan) {
    if(!plan.valid(count))return false;
    for(uint32_t i=0;i<count;++i) {
        const auto *root=buffers[i]->backing();
        if(!root->cacheMaintenanceBytes() || !plan.known(i) || plan.full(i) || plan.overflow(i))continue;
        MappingBounds::RootSelection selected;
        if(!MappingBounds::selectRoot(&plan,buffers,count,i,selected) || selected.fallback)continue;
        uint64_t bytes=0;
        const bool valid=MappingBounds::visitSelected(&plan,selected,[&](const MappingBounds::PageSpan &span) {
            const auto first=span.first-root->address;
            auto end=span.end-root->address;if(end>root->length)end=root->length;
            if(first<end)bytes+=end-first;return true;
        });
        if(valid && bytes<root->cacheMaintenanceBytes())return true;
    }
    return false;
}
template<class Buffer> bool synchronizeSelected(Buffer *const *buffers,uint32_t count,
    const MappingBounds::Plan &plan,Statistics &stats,bool stopOnFailure) {
    if(!plan.valid(count)){++stats.failures;return false;}
    ++stats.selectedTransitions;bool success=true;
    for(uint32_t i=0;i<count;++i) {
        const auto *root=buffers[i]->backing();bool duplicate=false;
        for(uint32_t j=0;j<i;++j)if(buffers[j]->backing()==root){duplicate=true;break;}
        const auto bytes=root->cacheMaintenanceBytes();
        if(duplicate) {
            if(bytes){++stats.duplicateOperations;stats.duplicateBytes+=bytes;}
            continue;
        }
        if(!bytes)continue;
        stats.wholeBackingBytes+=bytes;
        MappingBounds::RootSelection selected;
        bool coherent=MappingBounds::selectRoot(&plan,buffers,count,i,selected);
        if(coherent) {
            const bool visited=MappingBounds::visitSelected(&plan,selected,[&](const MappingBounds::PageSpan &span) {
                const auto first=span.first-root->address;
                auto end=span.end-root->address;if(end>root->length)end=root->length;
                // PTE coverage is page rounded; the original descriptor's
                // cache operation must stay within its actual byte length.
                if(first>=end)return true;
                ++stats.operations;stats.bytes+=end-first;
                if(root->synchronizeRange(first,end-first))return true;
                ++stats.failures;coherent=false;return !stopOnFailure;
            });
            if(!visited && coherent){++stats.failures;coherent=false;}
        } else ++stats.failures;
        success&=coherent;if(!coherent && stopOnFailure)break;
    }
    return success;
}
} }
