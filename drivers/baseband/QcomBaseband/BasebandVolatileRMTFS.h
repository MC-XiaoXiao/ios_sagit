// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "BasebandRMTFSStorage.h"
#include "BasebandSecureIO.h"

namespace Baseband {

Result readVolatileRMTFSPolicy(RMTFS::StoragePolicy &, uint64_t epoch);

// QcomBaseband's WLAN-only work loop owns and serializes this backend.
// Source media close before the RMTFS service opens its first RAM handle.
class VolatileRMTFSStorage final : public RMTFS::StorageIO {
    struct Context;
    Context *context = nullptr;
    Result available(unsigned part) const;
public:
    VolatileRMTFSStorage() = default;
    VolatileRMTFSStorage(const VolatileRMTFSStorage &) = delete;
    VolatileRMTFSStorage &operator=(const VolatileRMTFSStorage &) = delete;
    ~VolatileRMTFSStorage();
    Result bind(IOService *, const RMTFS::StoragePolicy &, NativeAssignment &, const uint32_t *abort);
    bool close();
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
