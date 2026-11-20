// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "BasebandRMTFSStorage.h"
#include "BasebandSecureIO.h"

namespace Baseband {
Result readRMTFSPolicy(RMTFS::StoragePolicy &, uint64_t epoch);
// IOMedia and one prepared DMA buffer stay retained through every completed
// synchronous operation. The caller serializes this object on its work loop.
// All four original NV partitions require an exact explicit boot policy.
class NativeRMTFSStorage final : public RMTFS::StorageIO {
    struct Context;
    Context *context = nullptr;
public:
    NativeRMTFSStorage() = default;
    NativeRMTFSStorage(const NativeRMTFSStorage &) = delete;
    NativeRMTFSStorage &operator=(const NativeRMTFSStorage &) = delete;
    ~NativeRMTFSStorage();
    Result bind(IOService *, const RMTFS::StoragePolicy &, const uint32_t *abort);
    Result acquireShared(NativeAssignment &); // MSS reset/resource lease held
    Result retireShared(bool remoteStopped); // after AXI drain/reset only
    bool close();
    void quarantine();
    bool quarantined() const;
    bool ready() const override;
    Result open(unsigned part) override;
    Result close(unsigned part) override;
    Result size(unsigned part, uint64_t &bytes) override;
    Result read(unsigned part, uint64_t offset, void *buffer, size_t bytes) override;
    Result write(unsigned part, uint64_t offset, const void *buffer, size_t bytes) override;
    Result sync(unsigned part) override;
    Result readShared(uint64_t physical, void *buffer, size_t bytes) override;
    Result writeShared(uint64_t physical, const void *buffer, size_t bytes) override;
};
} // namespace Baseband
