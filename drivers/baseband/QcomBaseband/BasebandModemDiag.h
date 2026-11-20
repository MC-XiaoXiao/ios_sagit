// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "BasebandQRTR.h"

namespace Baseband { namespace ModemDiag {
// MiCode sagit (5853fcdb), drivers/char/diag/diagfwd_socket.c and
// diag_masks.c. DIAG's nameservice instances are literal, not QMI versions.
constexpr uint32_t Service = 0x1001, ModemNode = 0;
constexpr uint32_t ControlInstance = 0, DataInstance = 2, DCIInstance = 4;

struct Stats {
    bool controlPublished = false, dataPublished = false, dciPublished = false;
    bool firstControlCommandValid = false, peerFeatureValid = false;
    uint32_t controlPackets = 0, dataPackets = 0, dciPackets = 0, malformedControlPackets = 0;
    uint32_t featureReplies = 0, completedHandshakes = 0, resumeReplies = 0;
    uint32_t firstControlCommand = 0, peerFeatureMask = 0, sentFeatureMask = 0;
    uint64_t discardedBytes = 0, discardedDCIBytes = 0;
};

template<class Endpoint> class Sink {
    static constexpr uint32_t Register = 1, Features = 8, RealtimeMode = 3, BufferMode = 17;
    static constexpr uint32_t ReceiveFeatures = (1u << 0) | (1u << 13);
    static constexpr uint32_t PeerBuffering = 1u << 10;
    struct Handshake {
        uint32_t offeredFeatures = 0;
        bool featureSent = false, negotiated = false, realtimeSent = false, streamingSent = false;
        bool needsStreaming() const { return (offeredFeatures & PeerBuffering) && !streamingSent; }
        bool complete() const { return negotiated && realtimeSent && !needsStreaming(); }
    };
    struct Channel {
        uint32_t instance = 0, localPort = 0, peerPort = 0, resumePort = 0;
        bool announce = true;
    };
    struct ControlRecords {
        uint32_t firstCommand = 0, features = 0;
        bool featureSeen = false, hasBody = false;
    };

    Endpoint &link;
    const QRTR::ControlPeer *controlPeer;
    Channel control{}, data{}, dci{};
    Handshake handshake{};
    Stats counters{};
    uint64_t epoch = 0, lastTime = 0;
    uint32_t local = 0, retiredControlPort = 0;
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
    static bool parseControl(const QRTR::Packet &packet, ControlRecords &out) {
        for (size_t offset = 0; offset < packet.bytes;) {
            if (packet.bytes - offset < 8) return false;
            const auto *record = packet.payload + offset;
            const uint32_t command = read32(record), length = read32(record + 4);
            if (!command || length > packet.bytes - offset - 8) return false;
            if (!offset) out.firstCommand = command;
            if (command == Features) {
                if (length < 5 || out.featureSeen) return false;
                const uint32_t maskBytes = read32(record + 8);
                if (!maskBytes || maskBytes > length - 4) return false;
                const uint32_t padding = length - 4 - maskBytes;
                if (padding && padding != 2) return false;
                for (unsigned i = 0; i < maskBytes && i < sizeof(out.features); ++i)
                    out.features |= uint32_t(record[12 + i]) << (8 * i);
                out.featureSeen = true;
            } else if (command == Register) {
                // The 12-byte registration body is followed by 8 bytes per range.
                if (length < 12) return false;
                const uint32_t entries = read16(record + 16);
                if (!entries || length != 12 + 8 * entries) return false;
            }
            out.hasBody |= length != 0;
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
                                              ModemNode, channel.resumePort, &flow), now);
        if (r == Result::OK) { channel.resumePort = 0; ++counters.resumeReplies; }
        return r;
    }
    Result sendControl(uint64_t now) {
        if (!control.peerPort) return Result::NotReady;
        // Stock opens the control channel on the first record. A peer offer
        // arriving before transmission replaces the initial AP capability mask.
        uint8_t payload[44]{};
        uint32_t command, length;
        if (!handshake.featureSent || (counters.peerFeatureValid && !handshake.negotiated)) {
            command = Features; length = 8;
            const uint32_t mask = counters.peerFeatureValid ? handshake.offeredFeatures : ReceiveFeatures;
            write32(payload + 8, 4); write32(payload + 12, mask & ReceiveFeatures);
        } else if (!handshake.realtimeSent) {
            command = RealtimeMode; length = 36;
            write32(payload + 8, 1); write32(payload + 12, 1); write32(payload + 16, 1);
        } else if (handshake.needsStreaming()) {
            command = BufferMode; length = 6;
            write32(payload + 8, 1); // Stream 0 in streaming mode.
        } else {
            return Result::NotReady;
        }
        write32(payload, command);
        write32(payload + 4, length);
        const auto r = send({QRTR::Data, local, control.localPort, ModemNode, control.peerPort,
                             false, payload, 8 + length}, now);
        if (r != Result::OK) return r;
        const bool wasComplete = handshake.complete();
        if (command == Features) {
            handshake.featureSent = true;
            handshake.negotiated = counters.peerFeatureValid;
            ++counters.featureReplies;
            counters.sentFeatureMask = read32(payload + 12);
        } else if (command == RealtimeMode) {
            handshake.realtimeSent = true;
        } else {
            handshake.streamingSent = true;
        }
        if (!wasComplete && handshake.complete()) ++counters.completedHandshakes;
        return Result::OK;
    }
    void detach(Channel &channel) {
        if (&channel == &control) {
            retiredControlPort = channel.peerPort;
            handshake = {};
            counters.peerFeatureValid = false;
            counters.peerFeatureMask = 0;
        }
        channel.peerPort = channel.resumePort = 0;
    }
public:
    explicit Sink(Endpoint &endpoint, const QRTR::ControlPeer *peer = nullptr)
        : link(endpoint), controlPeer(peer) {}

    Result start(uint64_t generation, uint32_t node, uint32_t controlPort, uint32_t dataPort,
                 uint32_t dciPort, uint64_t now) {
        if (active || !generation || generation <= epoch || node == ModemNode || node == QRTR::Broadcast ||
            !validPort(controlPort) || !validPort(dataPort) || !validPort(dciPort) ||
            controlPort == dataPort || controlPort == dciPort || dataPort == dciPort) return Result::Invalid;
        epoch = generation; local = node; lastTime = now; active = true;
        control = {ControlInstance, controlPort}; data = {DataInstance, dataPort}; dci = {DCIInstance, dciPort};
        counters = {}; handshake = {}; retiredControlPort = 0;
        return Result::OK;
    }
    void disconnect() { active = false; }
    const Stats &stats() const { return counters; }
    bool published() const { return active && counters.controlPublished && counters.dataPublished && counters.dciPublished; }
    // The bounded handshake sends at most four records. It does not request
    // a confirmation from the modem and cannot own a shared legacy RESUME.
    bool awaitsLegacyResume(const QRTR::Packet &) const { return false; }
    bool owns(const QRTR::Packet &packet) const {
        return active && packet.type == QRTR::Data && packet.destinationNode == local &&
            (packet.destinationPort == control.localPort || packet.destinationPort == data.localPort ||
             packet.destinationPort == dci.localPort);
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
            const bool isDCI = packet.destinationPort == dci.localPort;
            auto &channel = isControl ? control : isDCI ? dci : data;
            const bool published = isControl ? counters.controlPublished : isDCI ? counters.dciPublished : counters.dataPublished;
            if (!published ||
                !validPort(packet.sourcePort) || (channel.peerPort && channel.peerPort != packet.sourcePort) ||
                (isControl && packet.sourcePort == retiredControlPort))
                return Result::NotReady;
            if (packet.confirm && channel.resumePort) return Result::Busy;
            if (packet.confirm) channel.resumePort = packet.sourcePort;
            if (isControl) {
                ++counters.controlPackets;
                ControlRecords parsed;
                if (!parseControl(packet, parsed)) {
                    ++counters.malformedControlPackets;
                    return Result::OK;
                }
                if (parsed.hasBody) {
                    channel.peerPort = packet.sourcePort;
                    if (!counters.firstControlCommandValid) {
                        counters.firstControlCommand = parsed.firstCommand;
                        counters.firstControlCommandValid = true;
                    }
                }
                if (parsed.featureSeen) {
                    if (!counters.peerFeatureValid) handshake.offeredFeatures = parsed.features;
                    counters.peerFeatureMask = parsed.features;
                    counters.peerFeatureValid = true;
                }
            } else {
                channel.peerPort = packet.sourcePort;
                if (isDCI) {
                    // Like the 2019 diag-router DCI service, this is a
                    // passive endpoint. Drain only QRTR's receive window.
                    ++counters.dciPackets;
                    counters.discardedDCIBytes += packet.bytes;
                } else {
                    ++counters.dataPackets;
                    counters.discardedBytes += packet.bytes;
                }
            }
            return Result::OK;
        }
        if ((packet.destinationNode != local && packet.destinationNode != QRTR::Broadcast) || packet.confirm ||
            packet.sourcePort != QRTR::Control || packet.destinationPort != QRTR::Control ||
            packet.bytes != 20 || read32(packet.payload) != packet.type) return Result::NotReady;
        if (packet.type == QRTR::Hello) {
            control.announce = data.announce = dci.announce = true;
        } else if (packet.type == QRTR::NewLookup) {
            const uint32_t service = read32(packet.payload + 4), instance = read32(packet.payload + 8);
            if (service && service != Service) return Result::NotReady;
            if (instance == ControlInstance) control.announce = true;
            if (!instance || instance == DataInstance) data.announce = true;
            if (!instance || instance == DCIInstance) dci.announce = true;
        } else if (packet.type == QRTR::Bye || packet.type == QRTR::Exit) {
            detach(control); detach(data); detach(dci);
            retiredControlPort = 0;
            control.announce = data.announce = dci.announce = true;
            counters.controlPublished = counters.dataPublished = counters.dciPublished = false;
        } else if (packet.type == QRTR::DeleteClient && read32(packet.payload + 4) == ModemNode) {
            const uint32_t port = read32(packet.payload + 8);
            if (!validPort(port)) return Result::NotReady;
            if (control.peerPort == port) detach(control);
            else if (control.resumePort == port) control.resumePort = 0;
            if (data.peerPort == port) detach(data);
            if (dci.peerPort == port) detach(dci);
        } else return Result::NotReady;
        return Result::OK;
    }
    Result progress(uint64_t generation, uint64_t now) {
        const auto r = check(generation, now);
        if (r != Result::OK) return r;
        if (control.resumePort) return resume(control, now);
        if (data.resumePort) return resume(data, now);
        if (dci.resumePort) return resume(dci, now);
        if (control.announce) return announce(control, counters.controlPublished, now);
        if (data.announce) return announce(data, counters.dataPublished, now);
        if (dci.announce) return announce(dci, counters.dciPublished, now);
        return sendControl(now);
    }
};
}} // namespace Baseband::ModemDiag
