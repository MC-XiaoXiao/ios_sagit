// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "BasebandQRTRService.h"

namespace Baseband { namespace PDMapper {
// Locator layout from Linux qcom_pd_mapper/qcom_pdr_msg; the offered domains
// and QMI instance come from Mi 6 modemr.jsn and modemuw.jsn.
constexpr uint32_t Service = 0x40, ModemInstance = 180;
constexpr uint16_t GetDomainList = 0x21, ReportFailure = 0x24;
constexpr size_t MaximumName = 64, MaximumReason = 256;
constexpr char RootDomain[] = "msm/modem/root_pd", WLANDomain[] = "msm/modem/wlan_pd";

struct QueryResult {
    uint64_t completed = 0;
    char service[MaximumName + 1]{};
    uint16_t error = 0;
    uint8_t domains = 0;
};

inline void copyServiceName(char (&out)[MaximumName + 1],const uint8_t *name,size_t bytes) {
    // Only provider/service identifiers belong in diagnostics.
    bool hasSeparator = false;
    for (size_t i = 0; i < bytes; ++i) {
        const auto ch = name[i];
        if (ch == '/') {
            if (!i || i + 1 == bytes || hasSeparator) return;
            hasSeparator = true;
        } else if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                     (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '.')) return;
    }
    if (hasSeparator) for (size_t i = 0; i < bytes; ++i) out[i] = char(name[i]);
}

inline bool text(const uint8_t *bytes,uint16_t length,size_t max) {
    if (!length || length > max) return false;
    for (unsigned i = 0; i < length; ++i) if (!bytes[i]) return false;
    return true;
}
template<size_t N> bool same(const uint8_t *data,size_t bytes,const char (&name)[N]) {
    if (bytes != N - 1) return false;
    for (size_t i = 0; i < bytes; ++i) if (data[i] != uint8_t(name[i])) return false;
    return true;
}
inline size_t location(uint8_t *out,const char *name) {
    size_t length = 0;
    while (name[length]) ++length;
    out[0] = uint8_t(length);
    for (size_t i = 0; i < length; ++i) out[1 + i] = uint8_t(name[i]);
    write32(out + 1 + length,ModemInstance);
    out[5 + length] = 0;
    write32(out + 6 + length,0);
    return 10 + length;
}
inline size_t response(const QMI::Message &request,uint8_t (&reply)[128],QueryResult *query = nullptr) {
    uint16_t error = 0;
    const uint8_t *name = nullptr, *value = nullptr;
    uint16_t nameBytes = 0, length = 0;
    uint8_t tag = 0;
    uint32_t offset = 0;
    bool detail = false;
    QMI::TLVs fields(request.payload,request.bytes);
    if (request.id == GetDomainList || request.id == ReportFailure) {
        while (fields.next(tag,value,length)) {
            if (tag == 1) {
                if (name || !text(value,length,MaximumName)) { error = 1; break; }
                name = value; nameBytes = length;
            } else if (tag == (request.id == GetDomainList ? 0x10 : 2)) {
                if (detail) { error = 1; break; }
                detail = true;
                if (request.id == GetDomainList) {
                    if (length != 4) { error = 1; break; }
                    offset = read32(value);
                } else if (!text(value,length,MaximumReason)) { error = 1; break; }
            }
        }
        if (!fields.valid() || !name || (request.id == ReportFailure && !detail)) error = 1;
    } else error = 94; // QMI_ERR_NOT_SUPPORTED
    if (query) {
        query->error = error;
        if (!error) copyServiceName(query->service,name,nameBytes);
    }
    reply[0] = 2; write16(reply + 1,4); write16(reply + 3,error ? 1 : 0); write16(reply + 5,error);
    if (error || request.id != GetDomainList) return 7;

    const char *domains[2]{};
    unsigned count = 0;
    if (same(name,nameBytes,"tms/servreg")) domains[count++] = RootDomain;
    if (count || same(name,nameBytes,"wlan/fw") || same(name,nameBytes,"kernel/elf_loader"))
        domains[count++] = WLANDomain;
    reply[7] = 0x10; write16(reply + 8,2); write16(reply + 10,uint16_t(count));
    reply[12] = 0x11; write16(reply + 13,2); write16(reply + 15,1); // database revision
    if (!count) return 17;
    reply[17] = 0x12;
    reply[20] = offset < count ? uint8_t(count - offset) : 0;
    if (query) query->domains = reply[20];
    size_t used = 21;
    for (unsigned i = offset; i < count; ++i) used += location(reply + used,domains[i]);
    write16(reply + 18,uint16_t(used - 20));
    return used;
}

template<class Endpoint> class Server {
    QRTR::ServiceHost<Endpoint> host;
    uint8_t packet[QMI::HeaderBytes + 128]{};
    QueryResult completedQuery;
public:
    explicit Server(Endpoint &endpoint, const QRTR::ControlPeer *peer = nullptr) : host(endpoint,peer) {}
    Result start(uint64_t epoch,uint32_t node,uint64_t now) {
        const auto r = host.start(epoch,node,0x3002,Service,1,1,now);
        if (r == Result::OK) completedQuery = {};
        return r;
    }
    bool owns(const QRTR::Packet &p) const { return host.owns(p); }
    bool awaitsLegacyResume(const QRTR::Packet &p) const { return host.awaitsLegacyResume(p); }
    bool published() const { return host.published(); }
    const QueryResult &lastQuery() const { return completedQuery; }
    void stop() { host.disconnect(); }
    Result feed(uint64_t epoch,const void *data,size_t bytes,uint64_t now) {
        return host.feed(epoch,data,bytes,now);
    }
    Result progress(uint64_t epoch,uint64_t now) {
        auto r = host.progress(epoch,now);
        if (r != Result::NotReady) return r;
        QRTR::ServiceRequest request;
        r = host.request(epoch,request);
        if (r != Result::OK) return r;
        uint8_t payload[128]{};
        QueryResult query;
        const bool isQuery = request.message.id == GetDomainList;
        const size_t bytes = response(request.message,payload,isQuery ? &query : nullptr);
        size_t written = 0;
        r = QMI::reply(packet,sizeof(packet),request.message.transaction,request.message.id,payload,bytes,written);
        if (r == Result::OK) r = host.respond(epoch,packet,written,now);
        if (r == Result::OK && isQuery) {
            query.completed = completedQuery.completed + 1;
            completedQuery = query;
        }
        return r;
    }
};
}} // namespace Baseband::PDMapper
