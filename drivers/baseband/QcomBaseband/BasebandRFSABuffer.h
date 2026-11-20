// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <BasebandProtocol.h>

namespace Baseband { namespace RFSA {

// The backend owns the prepared descriptor. A failed, completed share can
// unwind locally. Once shared, only a proven remote stop permits revoke/free.
template<class IO> class Buffer {
    IO &io;
    Region region{};
    bool shared = false, pinned = false;

    Result pin() {
        pinned = true;
        io.pinRFSA();
        return Result::Quarantined;
    }
public:
    explicit Buffer(IO &backend) : io(backend) {}
    const Region *activeRegion() const { return shared && !pinned ? &region : nullptr; }

    Result acquire(Region &out) {
        out = {};
        if (pinned) return Result::Quarantined;
        if (shared) { out = region; return Result::OK; }
        auto r = io.allocateRFSA(region);
        if (r != Result::OK) return r == Result::Quarantined ? pin() : r;
        r = io.changeRFSA(region, true);
        if (r != Result::OK) {
            if (r == Result::Quarantined || !io.completeRFSA()) return pin();
            region = {};
            return r;
        }
        shared = true;
        out = region;
        return Result::OK;
    }

    Result retire(bool remoteStopped) {
        if (pinned) return Result::Quarantined;
        if (!shared) return Result::OK;
        if (!remoteStopped) return pin();
        if (io.changeRFSA(region, false) != Result::OK || !io.completeRFSA()) return pin();
        shared = false;
        region = {};
        return Result::OK;
    }
};

}} // namespace Baseband::RFSA
