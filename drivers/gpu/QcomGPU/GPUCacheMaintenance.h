// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdint.h>
namespace GPU { namespace CacheMaintenance {
struct Statistics {
    uint64_t operations=0,bytes=0,duplicateOperations=0,duplicateBytes=0,failures=0;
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
        if(bytes){++stats.operations;stats.bytes+=bytes;}
        if(!root->synchronize()) {
            ++stats.failures;success=false;
            if(stopOnFailure)break;
        }
    }
    return success;
}
} }
