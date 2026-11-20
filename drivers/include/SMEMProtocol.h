// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <BasebandProtocol.h>

namespace QcomSMEMProtocol {
constexpr const char *Function = "QcomSMEMRequest";
constexpr uint32_t GlobalHost = 0xfffe;
constexpr uint32_t ModemHost = 1;
// Legacy AMSS diagnostic items from the sagit downstream SMEM ABI.
constexpr uint32_t ModemDiagnosticError = 6, ModemLegacyCrashLog = 408;
constexpr uint32_t ModemDiagnosticErrorBytes = 200;
constexpr uint32_t ModemCrashReason = 421;
constexpr bool supplementalCrashItem(uint32_t item) {
    return item == ModemDiagnosticError || item == ModemLegacyCrashLog;
}
// MSM8998 SMP2P describes the inbound item first (435) and outbound last (428).
enum ModemItem : uint32_t { AppsToModem = 428, ModemToApps = 435, GLINKDescriptor = 478,
                            GLINKTransmit = 479, GLINKReceive = 480 };
constexpr uint64_t Base = 0x86000000, Bytes = 0x200000;
enum Operation : uint32_t { Lookup, Allocate, Snapshot };
// Kernel-only synchronous protocol. Callers retain/open QcomSMEM while using
// a mapping, and serialize requests/close with their own runtime work loop.
// No scalar or structure user-client method exposes these addresses.
struct Request {
    uint32_t version = 1, size = sizeof(Request);
    Operation operation = Lookup;
    uint32_t host = GlobalHost, item = 0, bytes = 0, reserved = 0, flags = 0;
    uint64_t offset = 0, length = 0;
    void *buffer = nullptr, *mapping = nullptr;
};
constexpr uint32_t Cached = 1, Created = 2;
inline Request modemItem(ModemItem item, uint32_t bytes = 0) {
    Request request;
    request.operation = bytes ? Allocate : Lookup;
    request.host = ModemHost;
    request.item = item;
    request.bytes = bytes;
    return request;
}
inline bool valid(const Request &r) {
    if (r.version != 1 || r.size != sizeof(Request) || r.operation > Snapshot || r.item >= 512 ||
        r.reserved || r.flags || r.offset || r.length || r.mapping ||
        (r.host >= 20 && r.host != GlobalHost) || !r.host) return false;
    if (r.operation == Snapshot) return r.host == GlobalHost && !r.item && r.bytes == Bytes && r.buffer;
    return !r.buffer && (r.operation == Lookup ? !r.bytes : r.item >= 8 && r.bytes && r.bytes <= 65536);
}
inline bool permitted(const Request &r, bool modem) {
    if (!valid(r)) return false;
    if (!modem) {
        return r.operation == Snapshot || (r.operation == Lookup &&
            ((r.host == 2 && r.item >= 478 && r.item <= 480) ||
             ((r.host == 2 || r.host == GlobalHost) && r.item == 429)));
    }
    if (r.host == GlobalHost)
        return r.operation == Lookup && (r.item == ModemCrashReason || supplementalCrashItem(r.item));
    if (r.operation == Snapshot || r.host != ModemHost) return false;
    if (r.operation == Allocate)
        return (r.item == AppsToModem && r.bytes == 340) ||
               (r.item == GLINKDescriptor && r.bytes == 32) ||
               (r.item == GLINKTransmit && r.bytes == 16384);
    return r.item == ModemCrashReason || r.item == ModemToApps || r.item == AppsToModem ||
           (r.item >= GLINKDescriptor && r.item <= GLINKReceive);
}
} // namespace QcomSMEMProtocol
