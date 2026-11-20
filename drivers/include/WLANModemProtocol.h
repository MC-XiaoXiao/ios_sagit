// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdint.h>

namespace WLANModem {
constexpr const char *Function = "ModemWLFWRequest";
constexpr uint32_t Service = 0x45, Version = 1, MaxPayload = 8192;
constexpr uint16_t FirmwareReady = 0x21, MSAReady = 0x2b;
enum class Operation : uint32_t { Open, Submit, Receive, Close, Check };

// The modem workloop copies borrowed Submit/Receive buffers before returning.
struct Request {
    uint32_t version = 1;
    Operation operation = Operation::Open;
    uint32_t port = 0;
    uint16_t message = 0;
    uint8_t type = 0, reserved = 0;
    void *payload = nullptr;
    uint32_t size = 0;
};
inline bool valid(const Request &r) {
    if (r.version != 1 || r.type || r.reserved || r.size > MaxPayload) return false;
    switch (r.operation) {
    case Operation::Open: return !r.port && !r.message && !r.size && !r.payload;
    case Operation::Submit:
        return r.port && r.message >= 0x20 && r.message <= 0x34 && (bool(r.size) == bool(r.payload));
    case Operation::Receive: return r.port && !r.message && r.size && r.payload;
    case Operation::Close:
    case Operation::Check: return r.port && !r.message && !r.size && !r.payload;
    }
    return false;
}
}
