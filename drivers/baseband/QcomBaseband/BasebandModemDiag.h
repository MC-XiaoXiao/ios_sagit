// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "BasebandQRTR.h"

namespace Baseband { namespace ModemDiag {
// MiCode sagit (5853fcdb), drivers/char/diag/diagfwd_socket.c and
// diag_masks.c. DIAG's nameservice instances are literal, not QMI versions.
constexpr uint32_t Service = 0x1001, ModemNode = 0;
constexpr uint32_t ControlInstance = 0, DataInstance = 2;

struct Stats {
    bool controlPublished = false, dataPublished = false;
    bool firstControlCommandValid = false, peerFeatureValid = false;
    uint32_t controlPackets = 0, dataPackets = 0, malformedControlPackets = 0;
    uint32_t featureReplies = 0, completedHandshakes = 0, resumeReplies = 0;
    uint32_t firstControlCommand = 0, peerFeatureMask = 0, sentFeatureMask = 0;
    uint64_t discardedBytes = 0;
};

template<class Endpoint> class Sink {
    static constexpr uint32_t Features = 8, RealtimeMode = 3, BufferMode = 17;
    static constexpr uint32_t ReceiveFeatures = (1u << 0) | (1u << 13);
    static constexpr uint32_t PeerBuffering = 1u << 10;
    enum class Handshake { Waiting, Feature, Realtime, Streaming, Complete };
    struct Channel {
        uint32_t instance = 0, localPort = 0, peerPort = 0;
        bool announce = true, resume = false;
    };

    Endpoint &link;
    const QRTR::ControlPeer *controlPeer;
    Channel control{}, data{};
    Handshake handshake = Handshake::Waiting;
    Stats counters{};
    uint64_t epoch = 0, lastTime = 0;
    uint32_t local = 0, offeredFeatures = 0;
    bool active = false;

    static bool validPort(uint32_t port) {
        return port && port < QRTR::Control && port != QRTR::LegacyControl;
    }
    Result check(uint64_t generation, uint64_t now) {
        if (!active || generation != epoch) return Result::Stale;
        if (now < lastTime) return Result::Invalid;
        lastTime = now;
        return Result::OK;
    }
    Result send(const QRTR::Packet &packet, uint64_t now) {
        uint8_t wire[32 + 44];
        size_t bytes = 0;
        const auto r = QRTR::encode(wire, sizeof(wire), packet, bytes);
        return r == Result::OK ? link.send(epoch, wire, bytes, now) : r;
    }
    static bool parseControl(const QRTR::Packet &packet, bool &featureSeen, uint32_t &mask) {
        for (size_t offset = 0; offset < packet.bytes;) {
            if (packet.bytes - offset < 8) return false;
            const auto *record = packet.payload + offset;
            const uint32_t length = read32(record + 4);
            if (length > packet.bytes - offset - 8) return false;
            if (read32(record) == Features) {
                if (length < 5 || featureSeen) return false;
                const uint32_t maskBytes = read32(record + 8);
                if (!maskBytes || maskBytes > length - 4) return false;
                for (unsigned i = 0; i < maskBytes && i < sizeof(mask); ++i)
                    mask |= uint32_t(record[12 + i]) << (8 * i);
                featureSeen = true;
            }
            offset += 8 + length;
        }
        return true;
    }
    Result announce(Channel &channel, bool &published, uint64_t now) {
        const auto remote = controlPeer ? controlPeer->address() : QRTR::ControlAddress{ModemNode, QRTR::Control};
        if (remote.node != ModemNode || (controlPeer && controlPeer->replyPending())) return Result::Busy;
        uint8_t payload[20]{};
        write32(payload, QRTR::NewServer); write32(payload + 4, Service);
        write32(payload + 8, channel.instance); write32(payload + 12, local);
        write32(payload + 16, channel.localPort);
        const auto r = send({QRTR::NewServer, local, remote.port, ModemNode, remote.port,
                             false, payload, sizeof(payload)}, now);
        if (r == Result::OK) { channel.announce = false; published = true; }
        return r;
    }
    Result resume(Channel &channel, uint64_t now) {
        uint8_t payload[20]{};
        QRTR::Flow flow;
        // The sagit IPC Router uses control-to-control receive confirmations.
        if (controlPeer && controlPeer->address().node == ModemNode)
            flow.resumeControlPort = controlPeer->address().port;
        const auto r = send(QRTR::resumePacket(payload, local, channel.localPort,
                                              ModemNode, channel.peerPort, &flow), now);
        if (r == Result::OK) { channel.resume = false; ++counters.resumeReplies; }
        return r;
    }
    Result sendControl(uint64_t now) {
        // Only fixed host control records are issued after FEATURE negotiation.
        // These use the stock four-byte feature mask and v1 mode records.
        uint8_t payload[44]{};
        uint32_t length = 0;
        Handshake next = Handshake::Complete;
        switch (handshake) {
            case Handshake::Feature:
                write32(payload, Features); write32(payload + 8, 4);
                write32(payload + 12, offeredFeatures & ReceiveFeatures);
                length = 8; next = Handshake::Realtime;
                break;
            case Handshake::Realtime:
                write32(payload, RealtimeMode); write32(payload + 8, 1);
                write32(payload + 12, 1); write32(payload + 16, 1);
                length = 36;
                if (offeredFeatures & PeerBuffering) next = Handshake::Streaming;
                break;
            case Handshake::Streaming:
                write32(payload, BufferMode); write32(payload + 8, 1);
                length = 6; // Stream 0 in streaming mode.
                break;
            default: return Result::NotReady;
        }
        write32(payload + 4, length);
        const auto r = send({QRTR::Data, local, control.localPort, ModemNode, control.peerPort,
                             false, payload, 8 + length}, now);
        if (r == Result::OK) {
            if (handshake == Handshake::Feature) {
                ++counters.featureReplies;
                counters.sentFeatureMask = read32(payload + 12);
            }
            if (next == Handshake::Complete) ++counters.completedHandshakes;
            handshake = next;
        }
        return r;
    }
    void detach(Channel &channel) {
        channel.peerPort = 0;
        channel.resume = false;
        if (&channel == &control) handshake = Handshake::Waiting;
    }
public:
    explicit Sink(Endpoint &endpoint, const QRTR::ControlPeer *peer = nullptr)
        : link(endpoint), controlPeer(peer) {}

    Result start(uint64_t generation, uint32_t node, uint32_t controlPort, uint32_t dataPort, uint64_t now) {
        if (active || !generation || generation <= epoch || node == ModemNode || node == QRTR::Broadcast ||
            !validPort(controlPort) || !validPort(dataPort) || controlPort == dataPort) return Result::Invalid;
        epoch = generation; local = node; lastTime = now; active = true;
        control = {ControlInstance, controlPort}; data = {DataInstance, dataPort};
        counters = {}; handshake = Handshake::Waiting; offeredFeatures = 0;
        return Result::OK;
    }
    void disconnect() { active = false; }
    const Stats &stats() const { return counters; }
    bool published() const { return active && counters.controlPublished && counters.dataPublished; }
    // The bounded handshake sends at most three records. It does not request
    // a confirmation from the modem and cannot own a shared legacy RESUME.
    bool awaitsLegacyResume(const QRTR::Packet &) const { return false; }
    bool owns(const QRTR::Packet &packet) const {
        return active && packet.type == QRTR::Data && packet.destinationNode == local &&
            (packet.destinationPort == control.localPort || packet.destinationPort == data.localPort);
    }
    Result feed(uint64_t generation, const void *wire, size_t bytes, uint64_t now) {
        auto r = check(generation, now);
        if (r != Result::OK) return r;
        QRTR::Packet packet;
        r = QRTR::parse(wire, bytes, packet);
        if (r != Result::OK) return r;
        if (packet.sourceNode != ModemNode) return Result::NotReady;
        if (owns(packet)) {
            const bool isControl = packet.destinationPort == control.localPort;
            auto &channel = isControl ? control : data;
            if (!(isControl ? counters.controlPublished : counters.dataPublished) ||
                !validPort(packet.sourcePort) || (channel.peerPort && channel.peerPort != packet.sourcePort))
                return Result::NotReady;
            if (packet.confirm && channel.resume) return Result::Busy;
            channel.peerPort = packet.sourcePort;
            if (packet.confirm) channel.resume = true;
            if (isControl) {
                ++counters.controlPackets;
                if (!counters.firstControlCommandValid && packet.bytes >= 8 &&
                    read32(packet.payload + 4) <= packet.bytes - 8) {
                    counters.firstControlCommand = read32(packet.payload);
                    counters.firstControlCommandValid = true;
                }
                bool featureSeen = false;
                uint32_t mask = 0;
                if (!parseControl(packet, featureSeen, mask)) ++counters.malformedControlPackets;
                else if (featureSeen) {
                    counters.peerFeatureMask = mask;
                    counters.peerFeatureValid = true;
                    if (handshake == Handshake::Waiting) {
                        offeredFeatures = mask;
                        handshake = Handshake::Feature;
                    }
                }
            } else {
                ++counters.dataPackets;
                counters.discardedBytes += packet.bytes;
            }
            return Result::OK;
        }
        if ((packet.destinationNode != local && packet.destinationNode != QRTR::Broadcast) || packet.confirm ||
            packet.sourcePort != QRTR::Control || packet.destinationPort != QRTR::Control ||
            packet.bytes != 20 || read32(packet.payload) != packet.type) return Result::NotReady;
        if (packet.type == QRTR::Hello) {
            control.announce = data.announce = true;
        } else if (packet.type == QRTR::NewLookup) {
            const uint32_t service = read32(packet.payload + 4), instance = read32(packet.payload + 8);
            if (service && service != Service) return Result::NotReady;
            if (instance == ControlInstance) control.announce = true;
            if (!instance || instance == DataInstance) data.announce = true;
        } else if (packet.type == QRTR::Bye || packet.type == QRTR::Exit) {
            detach(control); detach(data);
            control.announce = data.announce = true;
            counters.controlPublished = counters.dataPublished = false;
        } else if (packet.type == QRTR::DeleteClient && read32(packet.payload + 4) == ModemNode) {
            const uint32_t port = read32(packet.payload + 8);
            if (control.peerPort == port) detach(control);
            if (data.peerPort == port) detach(data);
        } else return Result::NotReady;
        return Result::OK;
    }
    Result progress(uint64_t generation, uint64_t now) {
        const auto r = check(generation, now);
        if (r != Result::OK) return r;
        if (control.resume) return resume(control, now);
        if (data.resume) return resume(data, now);
        if (control.announce) return announce(control, counters.controlPublished, now);
        if (data.announce) return announce(data, counters.dataPublished, now);
        return sendControl(now);
    }
};
}} // namespace Baseband::ModemDiag
