// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdint.h>
namespace GPU { namespace AddressSpaceReuse {
constexpr uint32_t Version=1;
// A memory-retention bound, not an A540 performance crossover threshold.
constexpr uint64_t MaxCachedPages=256;
constexpr const char *Property="GPUAddressSpaceReuse";
struct Snapshot {
    uint32_t version=Version,bytes=120;
    uint64_t enabled=0,cachedPages=0,limit=MaxCachedPages;
    uint64_t attempts=0,hits=0,capacityFallbacks=0;
    uint64_t keptLeaves=0,changedLeaves=0,revokedLeaves=0;
    uint64_t publishedPages=0,skippedPublications=0,inserts=0,rejected=0,epoch=1;
};
static_assert(sizeof(Snapshot)==120,"address-space reuse statistics ABI");
} }
