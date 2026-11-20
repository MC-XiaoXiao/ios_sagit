// SPDX-License-Identifier: GPL-2.0-only
// MSM8998 MSS TCSR ports from Linux v6.12 msm8998.dtsi/qcom_q6v5_mss.c.
#pragma once
#include <BasebandProtocol.h>

namespace Baseband { namespace AXI {
constexpr uint64_t Base = 0x01f60000;
constexpr uint32_t Bytes = 0x20000, ResetID = 108;
constexpr uint32_t Ports[] = {0x3000, 0x5000, 0x4000}; // Q6, modem, non-cache.
constexpr uint32_t Request = 0, Acknowledge = 4, Idle = 8;

inline bool registerOffset(uint32_t offset, bool write) {
    for (auto port : Ports)
        if (offset == port + Request || (!write && (offset == port + Acknowledge || offset == port + Idle)))
            return true;
    return false;
}

// The Board holds CX/MX, proxy/active clocks and exclusive MSS reset ownership
// throughout this operation. A complete reset/drain proof is required before
// reclaiming modem pages. Unlike a best-effort shutdown, a failed halt never
// permits freeing memory or dropping the resource lease. Keep the halt
// requests issued here asserted until the dedicated reset is read back.
template<class IO> class Controller {
    IO &io;
    bool pinned = false, stopped = false;
    Result failure = Result::OK;
    const char *failedStep = nullptr;
    uint32_t failedPort = 0;
    Result quarantine(Result why, const char *step, uint32_t port = 0) {
        pinned = true; failure = why; failedStep = step; failedPort = port;
        return Result::Quarantined;
    }
    Result state(uint32_t reg, bool &set) {
        uint32_t value = 0;
        if (!io.read(reg, value)) return Result::IO;
        if (value > 1) return Result::Invalid;
        set = value != 0; return Result::OK;
    }
    Result waitForDrain(uint32_t port) {
        const auto start = io.nowUS();
        for (unsigned poll = 0; poll <= 1000; ++poll) {
            bool idle = false, ack = false;
            auto r = state(port + Acknowledge, ack);
            if (r == Result::OK && ack) r = state(port + Idle, idle);
            if (r != Result::OK) return r;
            if (idle && ack) return Result::OK;
            if (io.nowUS() - start >= 100000 || poll == 1000) break;
            io.delayUS(100);
        }
        return Result::Timeout;
    }
    Result checkHaltRequests(uint32_t *failed = nullptr) {
        for (const auto port : Ports) {
            bool requested = false;
            const auto r = state(port + Request, requested);
            if (r != Result::OK || requested) {
                if (failed) *failed = port;
                return r == Result::OK ? Result::Busy : r;
            }
        }
        return Result::OK;
    }
public:
    explicit Controller(IO &backend) : io(backend) {}
    bool quarantined() const { return pinned; }
    Result lastFailure() const { return failure; }
    const char *lastFailedStep() const { return failedStep; }
    uint32_t lastFailedPort() const { return failedPort; }
    Result preflight(bool allowColdReset) {
        if (pinned) return Result::Quarantined;
        if (!allowColdReset) return cold();
        // The GCC cold lease checks that both MSS interface clocks are
        // physically gated before it owns/asserts reset. A requested halt
        // at this point instead indicates another Q6 owner or recovery.
        return checkHaltRequests();
    }
    // TCSR IDLE may read low while the MSS interface clocks are gated.
    // The exclusive cold lease has already admitted the gated interfaces.
    Result heldReset() {
        if (pinned) return Result::Quarantined;
        bool reset = false;
        auto r = io.resetState(reset);
        if (r != Result::OK) return r;
        if (!reset) return Result::NotReady;
        return checkHaltRequests();
    }
    // Read-only admission: seeing an idle bus without asserted reset is not
    // proof of a stopped remote. No inherited running modem is taken over.
    Result cold() {
        if (pinned) return Result::Quarantined;
        bool reset = false;
        auto r = io.resetState(reset);
        if (r != Result::OK) return r;
        if (!reset) return Result::NotReady;
        for (auto port : Ports) {
            bool idle = false;
            r = state(port + Idle, idle);
            if (r != Result::OK) return r;
            if (!idle) return Result::NotReady;
        }
        return Result::OK;
    }
    Result quiesceAndReset(bool coreMayRun) {
        if (pinned) return Result::Quarantined;
        bool reset = false;
        auto r = io.resetState(reset);
        if (r != Result::OK) return quarantine(r, "read-reset");
        if (coreMayRun && reset && !stopped) return quarantine(Result::Stale, "reset-before-drain");
        if (stopped && !reset) return quarantine(Result::Stale, "lost-reset");
        uint32_t requested = 0;
        if (coreMayRun && !reset) {
            // Linux v6.12 q6v5proc_halt_axi_port skips ports already idle.
            // Revisit idle ports after waiting on any newly halted ones.
            for (;;) {
                const uint32_t previous = requested;
                for (unsigned i = 0; i < sizeof(Ports) / sizeof(Ports[0]); ++i) {
                    if (requested & (1u << i)) continue;
                    const auto port = Ports[i];
                    bool idle = false;
                    r = state(port + Idle, idle);
                    if (r != Result::OK) return quarantine(r, "read-idle", port);
                    if (idle) continue;
                    if (!io.write(port + Request, 1)) return quarantine(Result::IO, "request-halt", port);
                    requested |= 1u << i;
                    if ((r = waitForDrain(port)) != Result::OK) return quarantine(r, "wait-halt", port);
                }
                if (requested == previous) break;
            }
        }
        if (!reset) {
            if ((r = io.reset(true)) != Result::OK) return quarantine(r, "assert-reset");
            if ((r = io.resetState(reset)) != Result::OK || !reset)
                return quarantine(r == Result::OK ? Result::IO : r, "verify-reset");
        }
        // IDLE is not reliable after reset. The proof is the earlier drain
        // while clocks were live and reset readback, or an unreleased Q6 core.
        for (unsigned i = 0; i < sizeof(Ports) / sizeof(Ports[0]); ++i)
            if ((requested & (1u << i)) && !io.write(Ports[i] + Request, 0))
                return quarantine(Result::IO, "clear-halt", Ports[i]);
        uint32_t port = 0;
        if ((r = checkHaltRequests(&port)) != Result::OK) return quarantine(r, "verify-halt-clear", port);
        stopped = true;
        return Result::OK;
    }
};
}} // namespace Baseband::AXI
