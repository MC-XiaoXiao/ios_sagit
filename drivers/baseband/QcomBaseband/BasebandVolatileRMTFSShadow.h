// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "BasebandRMTFSStorage.h"

namespace Baseband { namespace RMTFS {

// This view owns no media or I/O methods. Its backing is the complete RAM
// copy made from one admitted partition before any peer can open a handle.
class ShadowVolume {
    uint8_t *memory = nullptr;
    size_t length = 0;
    unsigned refs = 0;

    Result admit(uint64_t offset, const void *buffer, size_t bytes) const {
        if (!refs) return Result::NotReady;
        return (bytes && !buffer) || ((offset | bytes) & (SectorBytes - 1)) || !range(offset, bytes, length) ?
            Result::Invalid : Result::OK;
    }
public:
    void bind(void *data, size_t bytes) { memory = static_cast<uint8_t *>(data); length = bytes; }
    uint8_t *data() const { return memory; }
    size_t capacity() const { return length; }
    bool opened() const { return refs != 0; }
    Result open() {
        if (!memory) return Result::NotReady;
        if (refs == UINT32_MAX) return Result::Busy;
        ++refs;
        return Result::OK;
    }
    Result close() {
        if (!refs) return Result::Invalid;
        --refs;
        return Result::OK;
    }
    Result sync() const { return refs ? Result::OK : Result::NotReady; }
    Result read(uint64_t offset, void *buffer, size_t bytes) const {
        const auto r = admit(offset, buffer, bytes);
        if (r != Result::OK) return r;
        auto *out = static_cast<uint8_t *>(buffer);
        for (size_t i = 0; i < bytes; ++i) out[i] = memory[offset + i];
        return Result::OK;
    }
    Result write(uint64_t offset, const void *buffer, size_t bytes) {
        const auto r = admit(offset, buffer, bytes);
        if (r != Result::OK) return r;
        const auto *in = static_cast<const uint8_t *>(buffer);
        for (size_t i = 0; i < bytes; ++i) memory[offset + i] = in[i];
        return Result::OK;
    }
};

}} // namespace Baseband::RMTFS
