// SPDX-License-Identifier: GPL-2.0-only
// Qualcomm SIP memory assignment, Linux v6.12 qcom_scm.c / qcom_scm-smc.c.
#pragma once
#include <BasebandProtocol.h>

namespace Baseband { namespace Secure {
constexpr uint32_t HLOS = 3, MSS = 15;
constexpr size_t ScratchBytes = 320;
struct Registers { uint64_t x[8]{}; };
constexpr uint32_t function(uint32_t service, uint32_t command) {
    return 0x02000000 | (service << 8) | command;
}
struct Reply { Result result; uint64_t value; int32_t monitor; };

// Scratch is retained physically contiguous memory, outside every region being
// reassigned. It is never a stack/kernel/userspace virtual pointer in an SMC.
// Backend.publish() cleans the scratch cache and performs the required barrier.
// The caller encloses probe/change and every interrupted continuation/retry in
// one SecureMonitorRunAction, shared with the other SCM clients.
template<class Backend> class Assignment {
    Backend &io;
    uint8_t *scratch;
    uint64_t physical;
    bool use64 = true, ready = false, pinned = false;
    Reply invoke(uint32_t service, uint32_t command, uint32_t info,
                 uint64_t a, uint64_t b, uint64_t c, uint64_t d, bool fast = false) {
        const Registers original{{function(service, command) | (use64 ? 0x40000000 : 0) |
            (fast ? 0x80000000 : 0), info, a, b, c, d, 0, 0}};
        for (unsigned busy = 0; busy <= 20; ++busy) {
            uint64_t fn = original.x[0], cookie = 0;
            Registers r{};
            for (unsigned interrupted = 0; ; ++interrupted) {
                r = original; r.x[0] = fn; r.x[6] = cookie; io.smc(r);
                if (int32_t(r.x[0]) != 1) break;
                if (interrupted == 1023) { pinned = true; return {Result::Quarantined, 0, 1}; }
                fn = 1; cookie = r.x[6];
            }
            const auto monitor = int32_t(r.x[0]);
            switch (monitor) {
            case 0: return {Result::OK, r.x[1], 0};
            case -1: case -4: return {Result::Unsupported, 0, monitor};
            case -2: case -3: return {Result::Invalid, 0, monitor};
            case -5: return {Result::NoMemory, 0, monitor};
            case -12:
                if (busy == 20) return {Result::Busy, 0, monitor};
                io.delayMS(30); break;
            default:
                // WAITQ_SLEEP/unknown continuation is never a completed call.
                pinned = true; return {Result::Quarantined, 0, monitor};
            }
        }
        pinned = true; return {Result::Quarantined, 0, INT32_MIN};
    }
    Result assignVMs(const Region &region, const uint32_t *source, unsigned sources,
                     const uint32_t *destination, const uint32_t *permission, unsigned destinations) {
        if (pinned) return Result::Quarantined;
        if (!ready) return Result::NotReady;
        if (!region.valid() || overlaps(region.address, region.bytes, physical, ScratchBytes))
            return Result::Invalid;
        for (size_t i = 0; i < ScratchBytes; ++i) scratch[i] = 0;
        for (unsigned i = 0; i < sources; ++i) write32(scratch + 4 * i, source[i]);
        write64(scratch + 64, region.address); write64(scratch + 72, region.bytes);
        for (unsigned i = 0; i < destinations; ++i) {
            write32(scratch + 128 + 24 * i, destination[i]);
            write32(scratch + 132 + 24 * i, permission[i]);
        }
        // Seven possible extended slots begin at argument 3, padded with zero.
        // mem_map pointer/size and source pointer occupy x2/x3/x4; x5 is physical.
        const uint64_t args[4] = {sources * 4u, physical + 128, destinations * 24u, 0};
        const unsigned argumentOffset = destinations > 2 ? 256 : 192;
        for (unsigned i = 0; i < 4; ++i) {
            if (use64) write64(scratch + argumentOffset + i * 8, args[i]);
            else write32(scratch + argumentOffset + i * 4, uint32_t(args[i]));
        }
        if (!io.publish(scratch, physical, ScratchBytes)) return Result::IO;
        const auto r = invoke(12, 22, 0x1117, physical + 64, 16, physical, physical + argumentOffset);
        if (r.result != Result::OK) return r.result;
        return r.value ? Result::Authentication : Result::OK;
    }
public:
    Assignment(Backend &backend, void *buffer, uint64_t address)
        : io(backend), scratch(static_cast<uint8_t *>(buffer)), physical(address) {}
    bool quarantined() const { return pinned; }
    bool is64() const { return use64; }
    Result probe() {
        if (pinned) return Result::Quarantined;
        if (!scratch || !physical || (physical & 63) ||
            !range(physical, ScratchBytes, uint64_t(1) << 32)) return Result::Invalid;
        if (ready) return Result::OK;
        // is_call_available is read-only. SMC32 fallback is limited to an
        // explicit unsupported convention; no retry after an ambiguous reply.
        for (unsigned i = 0; i < 2; ++i) {
            use64 = !i;
            const auto r = invoke(6, 1, 1, function(6, 1), 0, 0, 0, true);
            if (r.result == Result::OK && r.value == 1) {
                const auto available = invoke(6, 1, 1, function(12, 22), 0, 0, 0);
                if (available.result != Result::OK) return available.result;
                if (available.value != 1) return Result::Unsupported;
                ready = true; return Result::OK;
            }
            if (r.result != Result::OK && r.result != Result::Unsupported && r.result != Result::Invalid)
                return r.result;
        }
        return Result::Unsupported;
    }
    Result change(const Region &region, Ownership current, Ownership next, bool confirm = false,
                  uint32_t hostPermissions = 7) {
        if (pinned) return Result::Quarantined;
        if (!ready) return Result::NotReady;
        if (!region.valid() || current == Ownership::Unknown || next == Ownership::Unknown ||
            (hostPermissions != 6 && hostPermissions != 7) ||
            overlaps(region.address, region.bytes, physical, ScratchBytes)) return Result::Invalid;
        if (current == next && !confirm) return Result::OK;
        // A reserved address does not prove initial HLOS access. The Board
        // requests a real MP_ASSIGN completion before touching its payload.
        if (confirm && (current != Ownership::Host || next != Ownership::Host)) return Result::Invalid;
        unsigned sources = 0, destinations = 0;
        uint32_t source[2], destination[2], permission[2];
        if (current != Ownership::Modem) source[sources++] = HLOS;
        if (current != Ownership::Host) source[sources++] = MSS;
        if (next != Ownership::Modem) { destination[destinations] = HLOS; permission[destinations++] = hostPermissions; }
        if (next != Ownership::Host) { destination[destinations] = MSS; permission[destinations++] = 6; }
        return assignVMs(region, source, sources, destination, permission, destinations);
    }
    // WLFW MSA permissions: MSS/WLAN R/W, plus the CE VMID for nonsecure MSA.
    Result changeWLAN(const Region &region, bool wasShared, bool share, bool secure) {
        constexpr uint32_t host[] = {HLOS}, remote[] = {MSS, 0x18, 0x19}, readWrite[] = {6, 6, 6};
        const unsigned remoteCount = secure ? 2 : 3;
        return assignVMs(region, wasShared ? remote : host, wasShared ? remoteCount : 1,
                         share ? remote : host, readWrite, share ? remoteCount : 1);
    }
};
}} // namespace Baseband::Secure
