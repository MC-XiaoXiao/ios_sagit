// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "BasebandQRTRService.h"

namespace Baseband { namespace RFSA {
// MiCode sagit 5853fcdb, drivers/uio/msm_sharedmem/.
constexpr uint32_t Service = 0x1c, Instance = 1, Client = 1;
constexpr uint8_t Version = 1;
constexpr uint16_t GetBufferAddress = 0x23;
constexpr uint64_t SharedBytes = 0x200000;
constexpr uint16_t NoMemory = 0x02, InternalError = 0x03, EncodingError = 0x3a, NotSupported = 0x5e;

template<class Endpoint> class Server {
    QRTR::ServiceHost<Endpoint> host;
    Region shared{};
    uint64_t answered = 0;

    uint16_t requestError(const QMI::Message &message) const {
        if (message.id != GetBufferAddress) return NotSupported;
        if (!message.bytes || message.bytes > 14) return EncodingError;
        QMI::TLVs fields(message.payload,message.bytes);
        // The vendor service decodes into a zero-initialized request.
        uint32_t client = 0, size = 0;
        unsigned present = 0;
        uint8_t tag;
        uint16_t bytes;
        const uint8_t *value;
        while (fields.next(tag,value,bytes)) {
            if (tag >= 0x10) continue;
            if ((tag != 1 && tag != 2) || bytes != 4 || (present & (1U << tag))) return EncodingError;
            present |= 1U << tag;
            if (tag == 1) client = read32(value);
            else size = read32(value);
        }
        if (!fields.valid()) return EncodingError;
        if (!size) return NoMemory;
        if (client != Client) return InternalError;
        return size <= shared.bytes ? 0 : NoMemory;
    }
public:
    explicit Server(Endpoint &endpoint,const QRTR::ControlPeer *peer = nullptr) : host(endpoint,peer) {}

    // The owner must retain a physically contiguous, SCM-authorized region
    // for the modem until remote access has been stopped and revoked.
    Result start(uint64_t epoch,uint32_t node,uint32_t port,const Region &region,uint64_t now) {
        if (!region.valid() || region.bytes != SharedBytes || port == QRTR::LegacyControl) return Result::Invalid;
        const auto result = host.start(epoch,node,port,Service,Version,Instance,now);
        if (result == Result::OK) { shared = region; answered = 0; }
        return result;
    }
    bool owns(const QRTR::Packet &packet) const { return host.owns(packet); }
    bool awaitsLegacyResume(const QRTR::Packet &packet) const { return host.awaitsLegacyResume(packet); }
    bool published() const { return host.published(); }
    uint64_t answeredRequests() const { return answered; }
    void stop() { host.disconnect(); shared = {}; }
    Result feed(uint64_t epoch,const void *data,size_t bytes,uint64_t now) {
        return host.feed(epoch,data,bytes,now);
    }
    Result progress(uint64_t epoch,uint64_t now) {
        auto result = host.progress(epoch,now);
        if (result != Result::NotReady) return result;
        QRTR::ServiceRequest request;
        result = host.request(epoch,request);
        if (result != Result::OK) return result;

        const uint16_t error = requestError(request.message);
        uint8_t payload[18]{};
        payload[0] = 2;
        write16(payload + 1,4);
        write16(payload + 3,error ? 1 : 0);
        write16(payload + 5,error);
        if (!error) {
            payload[7] = 0x10;
            write16(payload + 8,8);
            write64(payload + 10,shared.address);
        }
        uint8_t reply[QMI::HeaderBytes + sizeof(payload)];
        size_t written = 0;
        result = QMI::reply(reply,sizeof(reply),request.message.transaction,request.message.id,
            payload,error ? 7 : sizeof(payload),written);
        if (result != Result::OK) return result;
        result = host.respond(epoch,reply,written,now);
        if (result == Result::OK) ++answered;
        return result;
    }
};
}} // namespace Baseband::RFSA
