// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "BasebandQRTR.h"

namespace Baseband { namespace QRTR {

struct PacketHeader {
    uint32_t version = 0, type = 0, bytes = 0;
    uint32_t sourceNode = 0, sourcePort = 0, destinationNode = 0, destinationPort = 0;
    uint32_t qmiID = UINT32_MAX;
    bool confirm = false;
    Result result = Result::NotReady;
};

// Capture fields only while a parsed packet is available. No payload or
// pointer into GLINK's receive storage survives this call.
struct ReceiveTrace {
    static constexpr unsigned History = 4;
    PacketHeader first{}, firstHello{}, recent[History]{};
    Server lastServer{};
    Server ipaServer{};
    uint64_t ipaServerTimeMS = 0;
    uint32_t resumeNode = 0, resumePort = 0;
    uint64_t resumes = 0, acceptedResumes = 0;
    uint64_t control = 0, data = 0, hello = 0, newServer = 0, pdReads = 0, tftpRequests = 0;
    bool tftpReady = false, dirty = false;

    const PacketHeader *atAge(unsigned age) const {
        const uint64_t count = control + data;
        return age < History && age < count ? &recent[(count - 1 - age) % History] : nullptr;
    }

    void received(const Packet &packet, const uint8_t *wire, Result result, bool retry,
                  uint32_t localNode, uint32_t qmiID, bool pdRead, bool tftpRequest, uint64_t nowMS) {
        const uint64_t count = control + data;
        if (retry) {
            auto &last = recent[(count - 1) % History];
            if (last.result == result) return;
            last.result = result;
            if (count == 1) first.result = result;
            if (last.type == Hello && hello == 1) firstHello.result = result;
        } else {
            // parse() normalizes control ports. Keep the raw port numbers so
            // the trace distinguishes a legacy peer from a standard one.
            const uint32_t sourcePort = wire[0] == 1 ? read32(wire + 12) : read16(wire + 10);
            const uint32_t destinationPort = wire[0] == 1 ? read32(wire + 28) : read16(wire + 14);
            const PacketHeader header{wire[0], packet.type, packet.bytes, packet.sourceNode, sourcePort,
                packet.destinationNode, destinationPort, qmiID, packet.confirm, result};
            recent[count % History] = header;
            if (!count) first = header;
            if (packet.type == Data) ++data;
            else ++control;
            if (packet.type == Hello) {
                if (!hello) firstHello = header;
                ++hello;
            }
            if (packet.type == ResumeTX && packet.bytes == 20 && read32(packet.payload) == ResumeTX) {
                ++resumes;
                if (result == Result::OK) ++acceptedResumes;
                resumeNode = read32(packet.payload + 4);
                resumePort = read32(packet.payload + 8);
            }
            if (packet.type == NewServer) {
                ++newServer;
                if (!packet.confirm && packet.sourcePort == Control && packet.destinationPort == Control &&
                    (packet.destinationNode == localNode || packet.destinationNode == Broadcast) &&
                    packet.bytes == 20 && read32(packet.payload) == NewServer) {
                    const Server server{read32(packet.payload + 4), read32(packet.payload + 8),
                        read32(packet.payload + 12), read32(packet.payload + 16), true};
                    if (server.service && server.node != localNode && server.node != Broadcast &&
                        server.port && server.port < Control) {
                        lastServer = server;
                        if (!ipaServer.used && server.service == 0x31 && !server.node && !packet.sourceNode) {
                            ipaServer = server;
                            ipaServerTimeMS = nowMS;
                        }
                    }
                }
            }
            pdReads += pdRead;
            tftpRequests += tftpRequest;
        }
        dirty = true;
    }

    void publishedTFTP(bool published) {
        if (!tftpReady && published) tftpReady = dirty = true;
    }
};

}} // namespace Baseband::QRTR
