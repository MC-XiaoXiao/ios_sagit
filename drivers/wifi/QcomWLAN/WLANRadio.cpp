// SPDX-License-Identifier: BSD-2-Clause
#include "WLANRadio.h"
#include "WLANAssociation.h"
#include <sys/systm.h>

namespace WLAN {
using namespace RadioWire;
namespace {
constexpr unsigned ControlTX = 0, ControlRX = 1, WMITX = 3, WMIRX = 2, HTTTX = 4;
constexpr unsigned RadioPipes[] = {ControlTX, ControlRX, WMIRX, WMITX, HTTTX, 9, 10};
constexpr uint32_t ReadIndexLow = 0x24c004, ReadIndexHigh = 0x24c008, ReadIndexUpdate = 0x244018;
constexpr uint32_t UpdateReadIndex = 1u << 19;
constexpr unsigned HTTDescriptorBytes = 72, HTTRXPayload = 360;
constexpr uint32_t ChannelEchoToken = 0x5143ffff;
constexpr unsigned PollBudget = 96;
constexpr uint64_t BootTimeoutMS = 10000;
constexpr uint16_t Frequencies[] = {
    2412, 2417, 2422, 2427, 2432, 2437, 2442, 2447, 2452, 2457, 2462, 2467, 2472, 2484,
    5180, 5200, 5220, 5240, 5260, 5280, 5300, 5320, 5500, 5520, 5540, 5560, 5580, 5600,
    5620, 5640, 5660, 5680, 5700, 5720, 5745, 5765, 5785, 5805, 5825
};

bool validBand(uint16_t frequency,uint32_t low,uint32_t high) {
    // Some firmware omits the HAL range. All channels are passive.
    if (low && low < 200) low = channelFrequency(low);
    if (high && high < 200) high = channelFrequency(high);
    return (!low || frequency >= low) && (!high || frequency <= high);
}
}

Radio::Radio(RegisterIO &io,DeviceDMA &deviceDMA,const StationAddresses &addresses)
    : registers(io),dma(deviceDMA),stationAddresses(addresses) {}
Radio *Radio::create(RegisterIO &io,DeviceDMA &deviceDMA,const StationAddresses &addresses) {
    return io.valid() ? new Radio(io,deviceDMA,addresses) : nullptr;
}
Result Radio::configurePipe(unsigned index) {
    auto &pipe = pipes[index];
    const auto &config = Pipes[index];
    const bool receive = config.destinationEntries != 0;
    const auto capacity = receive ? config.destinationEntries : config.sourceEntries;
    pipe.ring = DeviceCopyEngine::create(registers,dma,index,receive);
    if (!pipe.ring) return Result::NotReady;
    auto result = dma.allocatePacketBuffer(pipe.packets,capacity * config.maximumBytes);
    if (result != Result::Success) return result;
    result = pipe.ring->configure(generation);
    if (result != Result::Success) return result;
    result = pipe.packets->publish(generation);
    if (result != Result::Success || !receive) return result;
    for (unsigned slot = 0; slot < capacity - 1u; ++slot) {
        result = refill(index,slot);
        if (result != Result::Success) return result;
    }
    return Result::Success;
}
Result Radio::refill(unsigned index,unsigned slot) {
    auto &pipe = pipes[index];
    const auto maximum = Pipes[index].maximumBytes;
    return pipe.ring->post(generation,slot + 1,pipe.packets->busAddress() + uint64_t(slot) * maximum,maximum,0);
}
Result Radio::start(uint64_t epoch) {
    if (!epoch || !registers.valid()) return Result::Invalid;
    if (generation) return Result::Busy;
    generation = epoch;
    const auto configured = configureReadIndices();
    if (configured != Result::Success) return fail(configured);
    for (auto index : RadioPipes) {
        const auto result = configurePipe(index);
        if (result != Result::Success) return fail(result);
    }
    boot = Boot::TargetReady;
    return Result::Success;
}
Result Radio::configureReadIndices() {
    if (registers.read(ReadIndexLow) || registers.read(ReadIndexHigh)) return Result::Busy;
    auto result = dma.allocatePacketBuffer(readIndices,CopyEngineCount * sizeof(uint32_t));
    if (result != Result::Success) return result;
    const auto read = registers.read(0x244044), write = registers.read(0x24403c);
    if (read == UINT32_MAX || write != read) return Result::Busy;
    write32(static_cast<uint8_t *>(readIndices->bytes()) + 4 * HTTTX,read);
    result = readIndices->publish(generation);
    if (result != Result::Success) return result;
    const auto address = readIndices->busAddress();
    registers.write(ReadIndexLow,uint32_t(address));
    registers.write(ReadIndexHigh,uint32_t(address >> 32));
    const auto control = registers.read(ReadIndexUpdate);
    if (control == UINT32_MAX || registers.read(ReadIndexLow) != uint32_t(address) ||
        registers.read(ReadIndexHigh) != uint32_t(address >> 32)) return Result::Fault;
    registers.write(ReadIndexUpdate,control | UpdateReadIndex);
    if (!(registers.read(ReadIndexUpdate) & UpdateReadIndex)) return Result::Fault;
    registers.bindReadIndices(static_cast<const volatile uint32_t *>(readIndices->bytes()));
    return Result::Success;
}
Result Radio::fail(Result result) {
    failureStage = boot;
    boot = Boot::Fault;
    failure = result;
    diagnostics.failureTimeMS = lastPoll;
    supplicant.reset();
    if (scanning == RadioScanState::Starting || scanning == RadioScanState::Running)
        scanning = RadioScanState::Failed;
    return result;
}
const char *Radio::bootStageName(Boot stage) {
    static constexpr const char *names[] = {
        "off", "target-ready", "connect-htt", "wait-htt", "connect-wmi", "wait-wmi", "finish-htc",
        "wmi-service-ready", "wmi-init", "wmi-ready", "query-htt", "wait-htt-version",
        "allocate-htt", "configure-htt-bank", "configure-htt-rx", "configure-htt-aggregation",
        "create-station", "load-channels", "verify-channels", "wait-channel-echo", "ready", "fault"
    };
    static_assert(sizeof(names) / sizeof(names[0]) == unsigned(Boot::Fault) + 1);
    return names[unsigned(stage)];
}
Result Radio::send(unsigned index,Endpoint &ep,uint32_t id,Span payload) {
    auto &pipe = pipes[index];
    const auto count = Pipes[index].sourceEntries;
    const auto maximum = Pipes[index].maximumBytes;
    const bool useCredits = index == WMITX;
    const unsigned header = useCredits ? HTCHeader + WMIHeader : HTCHeader;
    if (payload.size > maximum - header || payload.size + header - HTCHeader > ep.maximum)
        return Result::Unsupported;
    const auto length = unsigned(payload.size) + header;
    const unsigned needed = useCredits ? (length + creditSize - 1) / creditSize : 0;
    if (useCredits) {
        diagnostics.txCommand = id;
        diagnostics.txBytes = length;
        diagnostics.txCreditsNeeded = needed;
        diagnostics.txCreditsAvailable = credits;
        diagnostics.txInFlight = pipe.inFlight;
    }
    if (pipe.inFlight >= count - 1u || needed > credits) return Result::Busy;
    const auto slot = pipe.next;
    auto *bytes = static_cast<uint8_t *>(pipe.packets->bytes()) + size_t(slot) * maximum;
    for (unsigned i = 0; i < HTCHeader; ++i) bytes[i] = 0;
    bytes[0] = ep.id;
    bytes[1] = useCredits ? 1 : 0;
    write16(bytes + 2,uint16_t(length - HTCHeader));
    bytes[5] = ep.sequence;
    if (useCredits) write32(bytes + HTCHeader,id);
    copy(bytes + header,payload.data,payload.size);
    const auto result = pipe.ring->post(generation,slot + 1,pipe.packets->busAddress() + uint64_t(slot) * maximum,length,ep.id);
    if (result != Result::Success) return result;
    pipe.next = (slot + 1) & (count - 1u);
    ++pipe.inFlight;
    ++ep.sequence;
    credits -= needed;
    return Result::Success;
}
Result Radio::sendWMI(uint32_t id,size_t bytes) {
    return bytes ? send(WMITX,wmi,id,{command,bytes}) : Result::Invalid;
}
Result Radio::servicePipe(unsigned index) {
    auto &pipe = pipes[index];
    const bool receivePipe = Pipes[index].destinationEntries != 0;
    const auto slots = receivePipe ? Pipes[index].destinationEntries : Pipes[index].sourceEntries;
    for (unsigned i = 0; i < PollBudget; ++i) {
        uint64_t cookie = 0;
        uint32_t bytes = 0;
        uint16_t metadata = 0;
        const auto result = pipe.ring->completion(generation,cookie,bytes,metadata);
        if (result == Result::NotReady) return Result::Success;
        if (result != Result::Success) return result;
        if (!cookie || cookie > slots || (!receivePipe && !pipe.inFlight)) return Result::Fault;
        if (receivePipe) {
            const auto slot = unsigned(cookie - 1);
            auto *data = static_cast<const uint8_t *>(pipe.packets->bytes()) + size_t(slot) * Pipes[index].maximumBytes;
            const auto input = receive(index,{data,bytes});
            if (input != Result::Success) return input;
            const auto posted = refill(index,slot);
            if (posted != Result::Success) return posted;
        } else {
            if (index == WMITX) {
                auto *content = static_cast<volatile uint8_t *>(pipe.packets->bytes()) +
                    (cookie - 1) * Pipes[index].maximumBytes;
                if (bytes >= HTCHeader + WMIHeader &&
                    content[HTCHeader] == uint8_t(WMIInstallKey) && content[HTCHeader + 1] == uint8_t(WMIInstallKey >> 8))
                    for (unsigned byte = 0; byte < bytes; ++byte) content[byte] = 0;
            }
            --pipe.inFlight;
        }
    }
    return Result::Success;
}
Result Radio::receive(unsigned index,Span data) {
    HTCFrame packet;
    if (!frame(data.data,data.size,packet)) return Result::Success;
    if (wmi.id) {
        unsigned returned = 0;
        if (!RadioWire::credits(packet.trailer,wmi.id,returned) || returned > creditLimit - credits)
            return Result::Fault;
        credits += returned;
        if (!packet.endpoint) diagnostics.controlCreditsReturned += returned;
    }
    // A trailer-only frame on endpoint zero can replenish the WMI endpoint.
    if (!packet.endpoint && index == WMIRX)
        return packet.payload.size ? receiveControl(packet.payload) : Result::Success;
    if (packet.endpoint == htt.id && htt.id && (index == ControlRX || index == 9 || index == 10))
        return receiveHTT(packet.payload);
    if (packet.endpoint != wmi.id || !wmi.id || index != WMIRX || !packet.payload.size) return Result::Success;
    if (packet.payload.size < WMIHeader) return Result::Fault;
    return receiveWMI(read32(packet.payload.data) & 0xffffff,
        {packet.payload.data + WMIHeader,packet.payload.size - WMIHeader});
}
Result Radio::receiveControl(Span payload) {
    if (payload.size < 2) return Result::Fault;
    const auto id = read16(payload.data);
    if (id == HTCTargetReady && boot == Boot::TargetReady) {
        if (payload.size < 8) return Result::Fault;
        diagnostics.advertisedCredits = read16(payload.data + 2);
        creditSize = read16(payload.data + 4);
        diagnostics.creditSize = creditSize;
        if (!diagnostics.advertisedCredits || !creditSize) return Result::Unsupported;
        // WCN3990 can advance its CE source read index before the first DMA
        // has finished. Wait for the peer's credit before a second WMI command.
        creditLimit = 1;
        diagnostics.creditLimit = creditLimit;
        boot = Boot::ConnectHTT;
    } else if (id == HTCConnected && (boot == Boot::WaitHTT || boot == Boot::WaitWMI)) {
        if (payload.size < 8 || payload.data[4] || !payload.data[5] || payload.data[5] >= EndpointCount) return Result::Fault;
        const auto serviceID = read16(payload.data + 2);
        const bool isWMI = boot == Boot::WaitWMI;
        if (serviceID != (isWMI ? WMIService : HTTService)) return Result::Fault;
        auto &endpoint = isWMI ? wmi : htt;
        endpoint.id = payload.data[5];
        endpoint.maximum = read16(payload.data + 6);
        if (!endpoint.maximum || (isWMI && endpoint.id == htt.id)) return Result::Fault;
        if (isWMI) credits = creditLimit;
        boot = isWMI ? Boot::FinishHTC : Boot::ConnectWMI;
    }
    return Result::Success;
}
Result Radio::allocateHostMemory() {
    for (unsigned i = 0; i < service.count; ++i) {
        const auto &request = service.requests[i];
        const unsigned unitsPerChunk = 1024 * 1024 / request.unitSize;
        for (unsigned remaining = request.units; remaining;) {
            if (chunkCount == MaxMemoryChunks) return Result::Unsupported;
            const auto units = remaining < unitsPerChunk ? remaining : unitsPerChunk;
            const auto bytes = units * request.unitSize;
            auto *&memory = hostMemory[chunkCount];
            auto result = dma.allocatePacketBuffer(memory,bytes);
            if (result != Result::Success) return result;
            const auto address = memory->busAddress();
            if (!service.wideAddress && address + bytes - 1 > UINT32_MAX) return Result::Unsupported;
            result = memory->publish(generation);
            if (result != Result::Success) return result;
            chunks[chunkCount++] = {request.id,bytes,address};
            remaining -= units;
        }
    }
    return Result::Success;
}
Result Radio::allocateHTTBuffers() {
    auto result = dma.allocatePacketBuffer(httBank,HTTDescriptorBytes * MSDUCount);
    if (result != Result::Success) return result;
    result = dma.allocatePacketBuffer(httTX,HTTTXSlots * HTTRXBufferBytes);
    if (result != Result::Success) return result;
    result = dma.allocatePacketBuffer(httRXRing,HTTRingCount * 8 + 64);
    if (result != Result::Success) return result;
    for (auto *&slab : httRXSlabs) {
        result = dma.allocatePacketBuffer(slab,HTTRXSlotsPerSlab * HTTRXBufferBytes);
        if (result != Result::Success) return result;
        result = slab->publish(generation);
        if (result != Result::Success) return result;
    }
    result = httBank->publish(generation);
    if (result != Result::Success) return result;
    result = httTX->publish(generation);
    if (result != Result::Success) return result;
    result = httRXRing->publish(generation);
    if (result != Result::Success) return result;
    const auto fill = service.reorder ? HTTRingCount - 1 : HTTRingCount / 2 - 1;
    for (unsigned slot = 0; slot < fill; ++slot) {
        result = refillHTT(slot);
        if (result != Result::Success) return result;
    }
    return Result::Success;
}
Result Radio::refillHTT(unsigned slot) {
    if (slot >= HTTRingCount || httRXOwned[slot]) return Result::Fault;
    const auto slab = httRXSlabs[slot / HTTRXSlotsPerSlab];
    const auto offset = (slot % HTTRXSlotsPerSlab) * HTTRXBufferBytes;
    auto *data = static_cast<uint8_t *>(slab->bytes()) + offset;
    auto *ring = static_cast<uint8_t *>(httRXRing->bytes());
    write32(data + 4,0); // Clear the hardware-owned MSDU_DONE field.
    write64(ring + httRXProducer * 8,slab->busAddress() + offset);
    httRXOwned[slot] = true;
    httRXSlots[httRXProducer] = uint16_t(slot);
    registers.publishBarrier();
    httRXProducer = (httRXProducer + 1) & (HTTRingCount - 1);
    *reinterpret_cast<volatile uint32_t *>(ring + HTTRingCount * 8) = httRXProducer;
    return Result::Success;
}
Result Radio::receiveHTT(Span packet) {
    if (!packet.size) return Result::Success;
    const auto kind = packet.data[0];
    if (kind == 0 && boot == Boot::WaitHTTVersion) {
        if (packet.size < 4 || (packet.data[2] != 2 && packet.data[2] != 3)) return Result::Unsupported;
        httVersion = packet.data[2];
        diagnostics.httMajor = httVersion;
        diagnostics.httMinor = packet.data[1];
        boot = Boot::AllocateHTT;
        return Result::Success;
    }
    if (kind == 3 && peerCreated && (join == Join::WaitPeer || join == Join::Down ||
        join == Join::DeletePeer || join == Join::WaitPeerDelete)) {
        if (packet.size >= 10 && !packet.data[1] && same(packet.data + 4,joining.bssid,6) &&
            peerID == UINT16_MAX && !peerUnmapped) {
            peerID = read16(packet.data + 2);
            if (peerID == UINT16_MAX) return Result::Fault;
            if (join == Join::WaitPeer) join = Join::Authenticate;
        }
        return Result::Success;
    }
    if (kind == HTTPeerUnmap) {
        if (packet.size < 4) return Result::Fault;
        const auto unmappedID = read16(packet.data + 2);
        if (peerCreated && peerID != UINT16_MAX && peerID == unmappedID) {
            peerUnmapped = true;
            peerID = UINT16_MAX;
            printf("[QcomWLAN] peer unmap id=%u join=%u\n", unsigned(unmappedID), unsigned(join));
            if (leaveTXPending()) return disassociate(lastPoll);
        }
        return Result::Success;
    }
    if (kind == 7 || kind == 0x0e) { // HTT data and management TX completion.
        if (packet.size < 4) return Result::Fault;
        unsigned count = kind == 7 ? packet.data[2] : 1;
        if (kind == 7 && count > (packet.size - 4) / 2) return Result::Fault;
        if (kind == 0x0e && packet.size < 12) return Result::Fault;
        for (unsigned i = 0; i < count; ++i) {
            const auto id = kind == 7 ? read16(packet.data + 4 + 2 * i) : read32(packet.data + 4);
            if (id >= HTTTXSlots || !httTXOwned[id]) return Result::Fault;
            httTXOwned[id] = false;
            if (!service.managementTXWMI && join == Join::WaitLeaveTX)
                completeLeaveTX(id,kind == 7 ? unsigned(packet.data[1] & 7) : read32(packet.data + 8));
        }
        return Result::Success;
    }
    if (!httRXRing || (kind != 1 && kind != 0x12)) return Result::Success;
    if (kind == 1) {
        if (service.reorder) return Result::Success;
        // The legacy HTC indication carries an MPDU count per range. Each
        // MPDU can consume multiple MSDU buffers plus continuation buffers.
        if (packet.size < 48) return Result::Fault;
        const unsigned ranges = packet.data[7];
        const unsigned first = 48 + ((read16(packet.data + 44) + 3) & ~3u);
        if (first > packet.size || ranges > (packet.size - first) / 4) return Result::Fault;
        unsigned budget = HTTRingCount / 2 - 1;
        for (unsigned i = 0; i < ranges; ++i) {
            const auto *range = packet.data + first + 4 * i;
            for (unsigned n = 0; n < range[0]; ++n) {
                bool last = false;
                do {
                    if (!budget--) return Result::Fault;
                    const auto slot = httRXSlots[httRXConsumer];
                    httRXConsumer = (httRXConsumer + 1) & (HTTRingCount - 1);
                    auto *slab = httRXSlabs[slot / HTTRXSlotsPerSlab];
                    auto *data = static_cast<const uint8_t *>(slab->bytes()) + (slot % HTTRXSlotsPerSlab) * HTTRXBufferBytes;
                    registers.consumeBarrier();
                    if (!httRXOwned[slot] || !(read32(data + 4) & (1u << 31))) return Result::Fault;
                    httRXOwned[slot] = false;
                    const unsigned continuation = data[10];
                    last = (read32(data + 64) & (1u << 15)) != 0;
                    if (!continuation && (range[1] == 1 || range[1] == 6))
                        deliverHTT({data,HTTRXBufferBytes},false,read32(data + 28) & 0x3fff);
                    if (refillHTT(slot) != Result::Success) return Result::Fault;
                    for (unsigned skipped = 0; skipped < continuation; ++skipped) {
                        if (!budget--) return Result::Fault;
                        const auto extra = httRXSlots[httRXConsumer];
                        httRXConsumer = (httRXConsumer + 1) & (HTTRingCount - 1);
                        if (!httRXOwned[extra]) return Result::Fault;
                        httRXOwned[extra] = false;
                        if (refillHTT(extra) != Result::Success) return Result::Fault;
                    }
                } while (!last);
            }
        }
        return Result::Success;
    }
    if (packet.size < 8) return Result::Fault;
    const unsigned count = read16(packet.data + 6);
    if (count > (packet.size - 8) / 12 || count > (2048 - 8) / 12) return Result::Fault;
    unsigned completed[(2048 - 8) / 12];
    for (unsigned i = 0; i < count; ++i) {
        const auto *item = packet.data + 8 + i * 12;
        const auto address = read64(item);
        unsigned slot = HTTRingCount;
        for (unsigned n = 0; n < HTTRXSlabCount; ++n) {
            const auto base = httRXSlabs[n]->busAddress();
            if (address >= base && address - base < HTTRXSlotsPerSlab * HTTRXBufferBytes &&
                !((address - base) % HTTRXBufferBytes)) {
                slot = n * HTTRXSlotsPerSlab + unsigned((address - base) / HTTRXBufferBytes);
                break;
            }
        }
        if (slot == HTTRingCount || !httRXOwned[slot]) return Result::Fault;
        httRXOwned[slot] = false;
        completed[i] = slot;
        auto *slab = httRXSlabs[slot / HTTRXSlotsPerSlab];
        auto *data = static_cast<const uint8_t *>(slab->bytes()) + (slot % HTTRXSlotsPerSlab) * HTTRXBufferBytes;
        registers.consumeBarrier();
        if (packet.data[4] == 0 && read16(packet.data + 2) == peerID && !(packet.data[1] & 0x40))
            deliverHTT({data,HTTRXBufferBytes},(packet.data[1] & 0x20) != 0,read16(item + 8));
    }
    for (unsigned i = 0; i < count; ++i)
        if (refillHTT(completed[i]) != Result::Success) return Result::Fault;
    return Result::Success;
}
void Radio::deliverHTT(Span bytes,bool offload,unsigned length) {
    if (linkState() != RadioLinkState::Associated && linkState() != RadioLinkState::Authorized) return;
    const uint8_t *ethernet = nullptr;
    const uint8_t *native = nullptr;
    bool encrypted = false;
    if (offload) {
        length = read16(bytes.data);
        if (bytes.data[4] != 0 || length > bytes.size - 7 || read16(bytes.data + 2) != peerID) return;
        native = bytes.data + 7;
        encrypted = length >= 2 && (read16(native) & 0x4000);
    } else {
        const auto attention = read32(bytes.data + 4);
        constexpr uint32_t errors = 0x78000000 | (3u << 16) | (1u << 3);
        if (!(attention & (1u << 31)) || (attention & errors) || length > bytes.size - HTTRXPayload) return;
        const auto *frame = bytes.data + HTTRXPayload;
        const auto decap = (read32(bytes.data + 36) >> 8) & 3;
        if (decap == 2) ethernet = frame;
        else if (decap == 1) native = frame;
        const auto mpdu = read32(bytes.data + 16);
        encrypted = (mpdu & (1u << 13)) && (mpdu >> 28) == 6;
    }
    if (native && length >= 32) {
        const auto fc = read16(native);
        const auto &snap = RFC1042SNAP;
        NWIFIFrame decoded{};
        if (offload) {
            unsigned header = (fc & 0x80) ? ((fc & 0x8000) ? 30 : 26) : 24;
            if ((fc & 0x000c) != 8 || (fc & 0x0300) != 0x0200 ||
                !same(native + 10,joining.bssid,6) || length < header + 8) return;
            if (!same(native + header,snap,6)) {
                header = (header + 3) & ~3u;
                if (length < header + 8 || !same(native + header,snap,6)) return;
            }
            decoded = {native + 4,native + 16,header};
        } else {
            // Only the first MSDU carries the original MPDU header.
            constexpr uint32_t FirstMSDU = 1u << 14;
            if (!(read32(bytes.data + 64) & FirstMSDU) ||
                !regularNWIFI({native,length},{bytes.data + 296,64},joining.bssid,decoded)) return;
        }
        const unsigned header = decoded.headerBytes;
        copy(ethernetRX,decoded.destination,6);
        copy(ethernetRX + 6,decoded.source,6);
        copy(ethernetRX + 12,native + header + 6,length - header - 6);
        length = length - header + 6;
        ethernet = ethernetRX;
    }
    if (!ethernet || length < 14 || (!(ethernet[0] & 1) && !same(ethernet,mac,6))) return;
    const bool eapol = ethernet[12] == 0x88 && ethernet[13] == 0x8e;
    if (!eapol && (join != Join::Authorized || (joining.wpa2 && !encrypted))) return;
    if (joining.wpa2 && encrypted && !offload) {
        // On the regular RX path only hardware decryption is offloaded.
        // Compare the original CCMP packet number before opening the port.
        const auto *original = bytes.data + 296;
        const auto fc = read16(original);
        const bool group = (original[4] & 1) != 0;
        const unsigned tid = (fc & 0x80) ? read32(bytes.data + 24) >> 28 : 16;
        const auto pn = uint64_t(read16(bytes.data + 24)) << 32 | read32(bytes.data + 20);
        const auto iv = ccmpIV({original,64},pn);
        if (group ? (!iv.valid || !(groupKeyMask & (1u << iv.keyIndex))) : !pairwiseKey) return;
        auto &previous = receivePNs[group ? iv.keyIndex + 1 : 0][tid];
        if (pn <= previous) return;
        previous = pn;
    }
    if (!supplicant.consume(ethernet,length) && rxHandler) rxHandler(rxContext,ethernet,length);
}
Result Radio::transmitHTT(Span frame,bool management,bool unencrypted,unsigned *descriptorID) {
    unsigned id = 0;
    while (id < HTTTXSlots && httTXOwned[id]) ++id;
    if (id == HTTTXSlots) return Result::Busy;
    const auto address = httTX->busAddress() + id * HTTRXBufferBytes;
    auto *payload = static_cast<uint8_t *>(httTX->bytes()) + id * HTTRXBufferBytes;
    copy(payload,frame.data,frame.size);
    const auto descriptor = httBank->busAddress() + id * HTTDescriptorBytes;
    if (!management) {
        auto *fragment = static_cast<uint8_t *>(httBank->bytes()) + id * HTTDescriptorBytes;
        for (unsigned i = 0; i < HTTDescriptorBytes; ++i) fragment[i] = 0;
        write32(fragment + 24,uint32_t(address));
        write16(fragment + 28,uint16_t(address >> 32));
        write16(fragment + 30,uint16_t(frame.size));
    }
    uint8_t message[72]{};
    message[0] = 1;
    message[1] = (management ? 3u << 5 | 1u : 2u << 5) | (unencrypted ? 4u : 0u);
    write16(message + 2,uint16_t((management ? 17u : 16u) << 6 | (1u << 11)));
    write16(message + 4,uint16_t(frame.size));
    write16(message + 6,uint16_t(id));
    write64(message + 8,management ? address : descriptor);
    write32(message + 16,0xffff);
    const auto prefix = frame.size < 50 ? frame.size : 50;
    copy(message + 20,frame.data,prefix);
    const auto sent = send(HTTTX,htt,0,{message,20 + ((prefix + 3) & ~size_t(3))});
    if (sent == Result::Success) {
        httTXOwned[id] = true;
        if (descriptorID) *descriptorID = id;
    }
    return sent;
}
Result Radio::sendEthernet(const void *data,size_t bytes) {
    if (!dataReady() || (linkState() != RadioLinkState::Associated && linkState() != RadioLinkState::Authorized))
        return Result::NotReady;
    if (!data || bytes < 14 || bytes > 1518) return Result::Invalid;
    const auto *frame = static_cast<const uint8_t *>(data);
    if (!same(frame + 6,mac,6)) return Result::Invalid;
    const bool eapol = frame[12] == 0x88 && frame[13] == 0x8e;
    if (join != Join::Authorized && !eapol) return Result::NotReady;
    return transmitHTT({frame,bytes},false,eapol && join != Join::Authorized);
}
namespace {
constexpr uint8_t WPA2PSK[] = {
    48, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2, 0, 0
};
constexpr uint64_t JoinTimeoutMS = 7500;
constexpr uint64_t LeaveTXTimeoutMS = 250;
}
RadioLinkState Radio::linkState() const {
    if (!ready() || join == Join::Idle) return RadioLinkState::Down;
    if (join == Join::Failed || joinFailed) return RadioLinkState::Failed;
    if (join == Join::Authorized) return RadioLinkState::Authorized;
    if (join >= Join::Associated && join < Join::Authorized) return RadioLinkState::Associated;
    if (join < Join::Associated) return RadioLinkState::Associating;
    return RadioLinkState::Down;
}
Result Radio::associate(const RadioAssociationRequest &request,uint64_t nowMS) {
    if (!dataReady()) return Result::NotReady;
    if (join != Join::Idle && join != Join::Failed) return Result::Busy;
    if (scanning == RadioScanState::Starting || scanning == RadioScanState::Running || scanAbort) return Result::Busy;
    if (!unicast(request.bssid) || !request.ssidLength || request.ssidLength > sizeof(request.ssid) ||
        (request.hasPMK && !request.wpa2)) return Result::Invalid;
    const auto channel = Association::channelStatus(request.frequency,hasChannel(request.frequency));
    if (channel != Result::Success) return channel;
    const RadioBSS *bss = nullptr;
    for (unsigned i = 0; i < bssCount; ++i) {
        const auto &candidate = results[i];
        if (candidate.frequency == request.frequency && same(candidate.bssid,request.bssid,6) &&
            Association::matchesSSID(candidate,request,true)) {
            bss = &candidate;
            break;
        }
    }
    if (!bss) return Result::NotReady;
    Association::LegacyRates rates;
    const auto parameters = Association::stationParameters(*bss,request.wpa2,rates);
    if (parameters != Result::Success) return parameters;
    supplicant.reset();
    if (request.hasPMK) {
        const auto result = supplicant.begin(mac,request.bssid,request.pmk);
        if (result != Result::Success) return result;
    }
    static_assert(sizeof(assocRates) == sizeof(rates.bytes));
    copy(assocRates,rates.bytes,rates.count);
    assocRatesCount = rates.count;
    for (auto &key : receivePNs) for (auto &pn : key) pn = 0;
    groupKeyMask = 0;
    joining = {};
    copy(joining.bssid,request.bssid,sizeof(joining.bssid));
    copy(joining.ssid,request.ssid,request.ssidLength);
    joining.ssidLength = request.ssidLength;
    joining.frequency = request.frequency;
    joining.wpa2 = request.wpa2;
    assocBeaconInterval = bss->beaconInterval;
    assocCapability = uint16_t(1 | (bss->capability & (16u | 32u | 1024u)));
    joinDeadline = nowMS + JoinTimeoutMS;
    managementRetry = {};
    if (!++joinToken) ++joinToken;
    join = Join::Start;
    joinFailed = false;
    return Result::Success;
}
Result Radio::disassociate(uint64_t nowMS,bool notifyAP) {
    if (!ready()) return Result::NotReady;
    if (join == Join::Idle || join == Join::Failed) return Result::Success;
    if (!notifyAP && leaveTXPending()) {
        leaveTXDescriptor = UINT32_MAX;
        join = Join::Down;
        return Result::Success;
    }
    if (join >= Join::Down) return Result::Busy;
    if (join == Join::WaitStart) return Result::Busy;
    const bool sendLeave = notifyAP && join == Join::Authorized && vdevUp && peerCreated && peerID != UINT16_MAX;
    join = sendLeave ? Join::SendLeave : Join::Down;
    if (sendLeave) {
        leaveTXDeadline = nowMS + LeaveTXTimeoutMS;
        managementRetry = {};
    }
    joinFailed = false;
    joinDeadline = nowMS + JoinTimeoutMS;
    keyPending = authorizePending = pairwiseKey = groupKey = false;
    supplicant.reset();
    return Result::Success;
}
Result Radio::managementTX(ManagementFrame type,unsigned *descriptorID) {
    uint8_t frame[MgmtTXFrameBytes]{};
    if (type != ManagementFrame::Leave)
        stationManagementHeader(frame,type == ManagementFrame::Authenticate ? 0xb0 : 0,mac,joining.bssid,managementSequence);
    size_t length;
    if (type == ManagementFrame::Leave) {
        length = stationLeaveFrame(frame,mac,joining.bssid,managementSequence);
    } else if (type == ManagementFrame::Authenticate) {
        write16(frame + 26,1); // Open-system authentication transaction 1.
        length = 30;
    } else {
        write16(frame + 24,assocCapability);
        write16(frame + 26,10);
        frame[28] = 0; frame[29] = joining.ssidLength;
        copy(frame + 30,joining.ssid,joining.ssidLength);
        length = 30 + joining.ssidLength;
        const auto basic = assocRatesCount > 8 ? 8 : assocRatesCount;
        frame[length++] = 1; frame[length++] = uint8_t(basic);
        copy(frame + length,assocRates,basic); length += basic;
        if (assocRatesCount > basic) {
            frame[length++] = 50; frame[length++] = uint8_t(assocRatesCount - basic);
            copy(frame + length,assocRates + basic,assocRatesCount - basic); length += assocRatesCount - basic;
        }
        if (joining.wpa2) { copy(frame + length,WPA2PSK,sizeof(WPA2PSK)); length += sizeof(WPA2PSK); }
    }
    const auto result = service.managementTXWMI ? transmitWMIMgmt({frame,length},descriptorID) :
        transmitHTT({frame,length},true,true,descriptorID);
    if (result == Result::Success) ++managementSequence;
    return result;
}
Result Radio::transmitWMIMgmt(Span frame,unsigned *descriptorID) {
    if (!wmiMgmtTX) return Result::NotReady;
    if (frame.size > MgmtTXFrameBytes) return Result::Invalid;
    auto slot = nextMgmtTXSlot;
    while (wmiMgmtTXOwned[slot]) {
        slot = (slot + 1) % MgmtTXSlots;
        if (slot == nextMgmtTXSlot) return Result::Busy;
    }
    const auto offset = slot * MgmtTXSlotBytes;
    const auto bytes = managementTXCommand(command,sizeof(command),slot,wmiMgmtTX->busAddress() + offset,frame);
    if (!bytes) return Result::Invalid;
    auto *data = static_cast<uint8_t *>(wmiMgmtTX->bytes()) + offset;
    copy(data,frame.data,frame.size);
    const auto padded = (frame.size + 3) & ~size_t(3);
    for (auto i = frame.size; i < padded; ++i) data[i] = 0;
    // The CE doorbell publishes the payload together with its WMI command.
    const auto result = sendWMI(WMIMgmtTXSend,bytes);
    if (result == Result::Success) {
        wmiMgmtTXOwned[slot] = true;
        nextMgmtTXSlot = (slot + 1) % MgmtTXSlots;
        if (descriptorID) *descriptorID = slot;
    }
    return result;
}
void Radio::completeWMIMgmt(Span packet,bool bundle) {
    MgmtTXReports reports;
    if (!managementTXReports(packet,bundle,reports)) return;
    for (unsigned i = 0; i < reports.count; ++i) {
        const auto id = read32(reports.descriptors.data + 4 * i);
        if (id >= MgmtTXSlots || !wmiMgmtTXOwned[id]) continue;
        wmiMgmtTXOwned[id] = false;
        printf("[QcomWLAN] WMI management TX completion id=%u status=%u\n",
            id, read32(reports.statuses.data + 4 * i));
        if (service.managementTXWMI && join == Join::WaitLeaveTX)
            completeLeaveTX(id,read32(reports.statuses.data + 4 * i));
    }
}
void Radio::completeLeaveTX(unsigned id,uint32_t status) {
    if (join != Join::WaitLeaveTX || id != leaveTXDescriptor) return;
    printf("[QcomWLAN] station leave TX completion id=%u status=%u\n", id, status);
    leaveTXDescriptor = UINT32_MAX;
    join = Join::Down;
}
Result Radio::installKey(const RadioKey &key) {
    if (!dataReady() || (linkState() != RadioLinkState::Associated && linkState() != RadioLinkState::Authorized) || !joining.wpa2)
        return Result::NotReady;
    if (keyPending) return Result::Busy;
    if (key.pairwise && pairwiseKey) return Result::Unsupported;
    if (key.index > 3 || (key.pairwise && key.index != 0) || key.receiveSequence > 0xffffffffffffULL)
        return Result::Invalid;
    TLVWriter writer(command,sizeof(command));
    auto *fixed = writer.append(InstallKeyTag,92);
    auto *bytes = writer.append(ArrayBytes,16);
    copy(fixed + 4,joining.bssid,6);
    write32(fixed + 12,key.index);
    write32(fixed + 16,key.pairwise ? 0 : 1);
    write32(fixed + 20,4); // WMI TLV AES-CCMP.
    write64(fixed + 24,key.receiveSequence);
    write32(fixed + 80,16);
    copy(bytes,key.bytes,sizeof(key.bytes));
    const auto result = sendWMI(WMIInstallKey,writer.size());
    // The staged CE3 frame remains owned until its DMA completion.
    for (unsigned i = 0; i < sizeof(key.bytes); ++i) static_cast<volatile uint8_t *>(bytes)[i] = 0;
    if (result == Result::Success) {
        keyPending = true;
        keyPendingPairwise = key.pairwise;
        keyIndex = key.index;
        keyPendingPN = key.receiveSequence;
        keyDeadline = lastPoll + JoinTimeoutMS;
    }
    return result;
}
Result Radio::authorize() {
    if (join == Join::Authorized || authorizePending) return Result::Success;
    if (join != Join::Associated) return Result::NotReady;
    authorizePending = true;
    joinDeadline = lastPoll + JoinTimeoutMS;
    return Result::Success;
}
Result Radio::advanceJoin(uint64_t nowMS) {
    if (keyPending && nowMS >= keyDeadline) return Result::Timeout;
    if (join == Join::Idle || join == Join::Failed || join == Join::Authorized) return Result::Success;
    if (join == Join::Associated) {
        if (authorizePending && (!joining.wpa2 || keysReady())) join = Join::AuthorizePeer;
        else if (nowMS < joinDeadline) return Result::Success;
    }
    if (leaveTXPending() && nowMS >= leaveTXDeadline) {
        printf("[QcomWLAN] station leave TX timed out\n");
        leaveTXDescriptor = UINT32_MAX;
        join = Join::Down;
    }
    if (nowMS >= joinDeadline) {
        if (join == Join::WaitStart || join >= Join::Down) return Result::Timeout;
        joinFailed = true;
        join = Join::Down;
        joinDeadline = nowMS + JoinTimeoutMS;
        keyPending = authorizePending = pairwiseKey = groupKey = false;
        supplicant.reset();
    }
    TLVWriter writer(command,sizeof(command));
    uint8_t *fixed = nullptr;
    uint32_t id = 0;
    Join next = join;
    switch (join) {
    case Join::Start: {
        fixed = writer.append(VdevStartTag,72);
        auto *channel = writer.append(ChannelTag,24);
        writer.append(ArrayStructs,0);
        write32(fixed + 4,VdevRequestor);
        write32(fixed + 8,assocBeaconInterval ? assocBeaconInterval : 100);
        write32(fixed + 12,1);
        write32(channel,joining.frequency); write32(channel + 4,joining.frequency);
        write32(channel + 12,joining.frequency < 2500 ? 1 : 0);
        channel[17] = channel[18] = channel[21] = 28; // Limited to 14 dBm.
        id = WMIVdevStart; next = Join::WaitStart;
        break;
    }
    case Join::CreatePeer:
        fixed = writer.append(PeerCreateTag,16);
        copy(fixed + 4,joining.bssid,6); // Normal station peer (WMI_PEER_TYPE_DEFAULT = 0).
        id = WMIPeerCreate; next = Join::WaitPeer;
        break;
    case Join::Authenticate:
    case Join::WaitAuthentication:
    case Join::Associate:
    case Join::WaitAssociation: {
        if (!managementRetry.ready(nowMS)) return Result::Success;
        const bool auth = join == Join::Authenticate || join == Join::WaitAuthentication;
        // While retrying, a response to any earlier submission in this phase is still valid.
        const auto result = managementTX(auth ? ManagementFrame::Authenticate : ManagementFrame::Associate);
        managementRetry.record(nowMS,result);
        if (result == Result::Success) {
            join = auth ? Join::WaitAuthentication : Join::WaitAssociation;
            printf("[QcomWLAN] management TX submitted join=%u attempt=%u\n", unsigned(join), managementRetry.submitted());
        }
        return result == Result::Busy ? Result::Success : result;
    }
    case Join::ConfigurePeer: {
        fixed = writer.append(PeerAssociateTag,76);
        auto *rates = writer.append(ArrayBytes,(assocRatesCount + 3) & ~3u);
        writer.append(ArrayBytes,0); writer.append(VHTRatesTag,16);
        copy(fixed,joining.bssid,6);
        write32(fixed + 12,1); write32(fixed + 16,assocID);
        // The AP has accepted 802.11 authentication; WPA2 still needs its four-way handshake.
        write32(fixed + 20,1u | (joining.wpa2 ? 4u : 0u));
        write32(fixed + 24,assocCapability); write32(fixed + 28,10);
        write32(fixed + 36,3839); write32(fixed + 48,1);
        write32(fixed + 56,joining.frequency < 2500 ? 1 : 0);
        write32(fixed + 68,assocRatesCount); copy(rates,assocRates,assocRatesCount);
        id = WMIPeerAssociate; next = Join::Up;
        break;
    }
    case Join::Up:
        fixed = writer.append(VdevUpTag,16);
        write32(fixed + 4,assocID); copy(fixed + 8,joining.bssid,6);
        id = WMIVdevUp; next = Join::VerifyUp;
        break;
    case Join::AuthorizePeer:
        fixed = writer.append(PeerSetTag,20);
        copy(fixed + 4,joining.bssid,6);
        write32(fixed + 12,3); write32(fixed + 16,1);
        id = WMIPeerSet; next = Join::VerifyAuthorize;
        break;
    case Join::VerifyUp:
    case Join::VerifyAuthorize:
        fixed = writer.append(EchoTag,4);
        echoToken = 0x51430000 | ((joinToken & 0x7fff) << 1) | (join == Join::VerifyAuthorize ? 1 : 0);
        write32(fixed,echoToken);
        id = WMIEcho; next = join == Join::VerifyUp ? Join::WaitUp : Join::WaitAuthorize;
        break;
    case Join::Down:
        supplicant.reset();
        if (!vdevUp) { join = Join::DeletePeer; return Result::Success; }
        writer.append(VdevDownTag,4);
        id = WMIVdevDown; next = Join::DeletePeer;
        break;
    case Join::SendLeave: {
        if (!managementRetry.ready(nowMS)) return Result::Success;
        const auto result = managementTX(ManagementFrame::Leave,&leaveTXDescriptor);
        managementRetry.record(nowMS,result);
        if (result == Result::Success) {
            join = Join::WaitLeaveTX;
            printf("[QcomWLAN] station leave TX submitted id=%u\n", leaveTXDescriptor);
        } else if (result != Result::Busy) {
            printf("[QcomWLAN] station leave TX failed result=%u\n", unsigned(result));
            join = Join::Down;
        }
        return Result::Success;
    }
    case Join::DeletePeer:
        if (!peerCreated) { join = Join::Stop; return Result::Success; }
        fixed = writer.append(PeerDeleteTag,12); copy(fixed + 4,joining.bssid,6);
        id = WMIPeerDelete; next = Join::WaitPeerDelete;
        break;
    case Join::WaitPeerDelete:
        if (peerUnmapped && (!service.syncDeleteCommands || peerDeleteResponse)) {
            peerCreated = false;
            join = Join::Stop;
        }
        return Result::Success;
    case Join::Stop:
        if (!vdevStarted) { join = joinFailed ? Join::Failed : Join::Idle; return Result::Success; }
        writer.append(VdevStopTag,4);
        id = WMIVdevStop; next = Join::WaitStop;
        break;
    default:
        return Result::Success;
    }
    const auto result = sendWMI(id,writer.size());
    if (result == Result::Success) {
        join = next;
        if (id == WMIVdevUp) vdevUp = true;
        if (id == WMIVdevDown) vdevUp = false;
        if (id == WMIPeerCreate) {
            peerCreated = true;
            peerUnmapped = peerDeleteResponse = false;
            peerID = UINT16_MAX;
        }
    }
    return result == Result::Busy ? Result::Success : result;
}
Result Radio::receiveJoin(uint32_t id,Span fixed,Span frameBytes) {
    if (id == WMIVdevStartResponse && join == Join::WaitStart) {
        if (fixed.size < 16 || read32(fixed.data) || read32(fixed.data + 4) != VdevRequestor) return Result::Fault;
        if (read32(fixed.data + 12)) { supplicant.reset(); join = Join::Failed; return Result::Success; }
        vdevStarted = true;
        join = Join::CreatePeer;
    } else if (id == WMIPeerDeleteResponse && join == Join::WaitPeerDelete) {
        if (fixed.size >= 12 && !read32(fixed.data) && same(fixed.data + 4,joining.bssid,6)) {
            peerDeleteResponse = true;
            printf("[QcomWLAN] peer delete response vdev=0\n");
        }
    } else if (id == WMIVdevStopped && join == Join::WaitStop) {
        if (fixed.size < 4 || read32(fixed.data)) return Result::Fault;
        vdevStarted = false;
        join = joinFailed ? Join::Failed : Join::Idle;
    } else if (id == WMIKeyInstalled && keyPending) {
        if (fixed.size < 24 || read32(fixed.data) || !same(fixed.data + 4,joining.bssid,6) ||
            read32(fixed.data + 12) != keyIndex || ((read32(fixed.data + 16) & 1) == 0) != keyPendingPairwise)
            return Result::Fault;
        keyPending = false;
        if (read32(fixed.data + 20)) {
            joinFailed = true; join = Join::Down; joinDeadline = lastPoll + JoinTimeoutMS;
            authorizePending = pairwiseKey = groupKey = false;
        } else {
            auto &sequences = receivePNs[keyPendingPairwise ? 0 : keyIndex + 1];
            for (auto &sequence : sequences) sequence = keyPendingPN;
            if (keyPendingPairwise) pairwiseKey = true;
            else { groupKey = true; groupKeyMask |= uint8_t(1u << keyIndex); }
        }
    } else if (id == WMIEcho && fixed.size >= 4 && read32(fixed.data) == echoToken) {
        if (join == Join::WaitUp) {
            join = Join::Associated;
            joinDeadline = lastPoll + JoinTimeoutMS;
            if (!joining.wpa2) authorize();
        } else if (join == Join::WaitAuthorize) {
            join = Join::Authorized;
            authorizePending = false;
        }
    } else if (id == WMIPeerKickout && fixed.size >= 8 && same(fixed.data,joining.bssid,6)) {
        if ((join >= Join::Associated && join <= Join::Authorized) || leaveTXPending()) return disassociate(lastPoll);
    } else if (id == WMIMgmtRx && join != Join::Idle && (join < Join::Down || leaveTXPending()) && fixed.size >= 40) {
        const auto bytes = read32(fixed.data + 16);
        const auto *frame = frameBytes.data;
        if (bytes < 26 || bytes > frameBytes.size || (read32(fixed.data + 20) & 0x39) ||
            channelFrequency(read32(fixed.data)) != joining.frequency || !same(frame + 4,mac,6) ||
            !same(frame + 10,joining.bssid,6) || !same(frame + 16,joining.bssid,6)) return Result::Success;
        const auto subtype = read16(frame) & 0xff;
        if (join == Join::WaitAuthentication || join == Join::WaitAssociation)
            printf("[QcomWLAN] management RX subtype=0x%x join=%u\n", unsigned(subtype), unsigned(join));
        if (subtype == 0xb0 && join == Join::WaitAuthentication && lastPoll < joinDeadline && bytes >= 30 &&
            read16(frame + 24) == 0 && read16(frame + 26) == 2) {
            if (read16(frame + 28)) { joinFailed = true; join = Join::Down; }
            else { managementRetry = {}; join = Join::Associate; }
        } else if (subtype == 0x10 && join == Join::WaitAssociation && lastPoll < joinDeadline && bytes >= 30) {
            assocID = read16(frame + 28) & 0x3fff;
            if (read16(frame + 26) || !assocID || assocID > 2007) { joinFailed = true; join = Join::Down; }
            else join = Join::ConfigurePeer;
        } else if ((subtype == 0xa0 || subtype == 0xc0) && (!joining.wpa2 || join < Join::Authorized || leaveTXPending())) {
            return disassociate(lastPoll);
        }
    }
    return Result::Success;
}
Result Radio::receiveWMI(uint32_t id,Span packet) {
    if (id == WMIServiceReady) {
        if (!diagnostics.serviceReadyReceived) {
            diagnostics.serviceReadyReceived = true;
            ++diagnostics.revision;
        }
        if (boot != Boot::ServiceReady) return Result::Success;
        if (!serviceReady(packet,service)) return Result::Unsupported;
        printf("[QcomWLAN] management TX services HTT=%u WMI=%u\n", service.managementTXHTT, service.managementTXWMI);
        diagnostics.fullRXReorder = service.reorder;
        serviceReadyValid = true;
        const auto result = allocateHostMemory();
        if (result != Result::Success) return result;
        if (service.managementTXWMI) {
            auto allocated = dma.allocatePacketBuffer(wmiMgmtTX,MgmtTXSlots * MgmtTXSlotBytes);
            if (allocated != Result::Success) return allocated;
            allocated = wmiMgmtTX->publish(generation);
            if (allocated != Result::Success) return allocated;
        }
        boot = Boot::InitWMI;
        return Result::Success;
    }
    if (id == WMIMgmtTXCompletion || id == WMIMgmtTXBundleCompletion) {
        completeWMIMgmt(packet,id == WMIMgmtTXBundleCompletion);
        return Result::Success;
    }
    unsigned fixedTag;
    switch (id) {
    case WMIReady: fixedTag = ReadyTag; break;
    case WMIScanEvent: fixedTag = ScanEventTag; break;
    case WMIMgmtRx: fixedTag = MgmtRxTag; break;
    case WMIServiceAvailable: fixedTag = ServiceAvailableTag; break;
    case WMIVdevStartResponse: fixedTag = VdevStartResponseTag; break;
    case WMIVdevStopped: fixedTag = VdevStoppedTag; break;
    case WMIKeyInstalled: fixedTag = KeyInstalledTag; break;
    case WMIPeerKickout: fixedTag = PeerKickoutTag; break;
    case WMIPeerDeleteResponse: fixedTag = PeerDeleteResponseTag; break;
    case WMIEcho: fixedTag = EchoResponseTag; break;
    default: return Result::Success;
    }
    TLVReader tlvs(packet);
    Span item, fixed{}, frameBytes{};
    unsigned tag;
    const bool receivingReady = id == WMIReady && boot == Boot::UnifiedReady;
    if (id == WMIReady && !diagnostics.readyReceived) {
        diagnostics.readyReceived = true;
        ++diagnostics.revision;
    }
    while (tlvs.next(tag,item)) {
        if (tag == ArrayBytes) frameBytes = item;
        if (tag == fixedTag) fixed = item;
    }
    if (!tlvs.good()) return Result::Success;
    if (id == WMIReady && fixed.size >= 36 && (receivingReady || !diagnostics.readyStatusValid)) {
        diagnostics.readyStatus = read32(fixed.data + 32);
        diagnostics.readyAddressValid = unicast(fixed.data + 24);
        diagnostics.readyStatusValid = true;
        ++diagnostics.revision;
    }
    if (id == WMIEcho && fixed.size >= 4 && read32(fixed.data) == ChannelEchoToken && boot == Boot::WaitChannels) {
        boot = Boot::Ready;
        diagnostics.readyTimeMS = lastPoll;
    } else if (id == WMIServiceAvailable && fixed.size >= 12 && read32(fixed.data) == 128) {
        service.wideAddress = (read32(fixed.data + 8) & (1u << 19)) != 0;
    } else if (receivingReady) {
        if (fixed.size < 36 || diagnostics.readyStatus) return Result::Fault;
        const auto *address = stationAddresses.select(fixed.data + 24,diagnostics.stationAddressSource);
        if (!address) return Result::Fault;
        copy(mac,address,sizeof(mac));
        loadChannelFrequencies();
        if (!channelCount) return Result::Unsupported;
        boot = Boot::QueryHTT;
    } else if (scanning == RadioScanState::Starting || scanning == RadioScanState::Running || scanAbort) {
        if (id == WMIScanEvent && fixed.size >= 24 && read32(fixed.data + 12) == ScanRequestor &&
            read32(fixed.data + 16) == scanID && !read32(fixed.data + 20)) {
            const auto type = read32(fixed.data), reason = read32(fixed.data + 4);
            const auto events = diagnostics.scanEvents | (type & (ScanStarted | ScanTerminalEvents));
            if (events != diagnostics.scanEvents) {
                diagnostics.scanEvents = events;
                ++diagnostics.revision;
            }
            if (!scanAbort && (type & ScanStarted)) scanning = RadioScanState::Running;
            if (type & ScanTerminalEvents) {
                diagnostics.scanReason = reason;
                scanning = !scanAbort && (type & ScanComplete) && !reason ? RadioScanState::Complete : RadioScanState::Failed;
                scanAbort = false;
            }
        } else if (!scanAbort && id == WMIMgmtRx) {
            recordBSS(fixed,frameBytes);
        }
    }
    return receiveJoin(id,fixed,frameBytes);
}
Result Radio::advanceBoot() {
    Result result = Result::Success;
    switch (boot) {
    case Boot::ConnectHTT:
    case Boot::ConnectWMI: {
        const bool isWMI = boot == Boot::ConnectWMI;
        uint8_t request[8]{};
        write16(request,HTCConnect);
        write16(request + 2,isWMI ? WMIService : HTTService);
        write16(request + 4,isWMI ? uint16_t(creditLimit << 8) : 8);
        result = send(ControlTX,control,0,{request,sizeof(request)});
        if (result == Result::Success) boot = isWMI ? Boot::WaitWMI : Boot::WaitHTT;
        break;
    }
    case Boot::FinishHTC: {
        uint8_t setup[12]{};
        write16(setup,HTCSetup);
        result = send(ControlTX,control,0,{setup,sizeof(setup)});
        if (result == Result::Success) boot = Boot::ServiceReady;
        break;
    }
    case Boot::InitWMI:
        result = sendWMI(WMIInit,init(command,sizeof(command),service,chunks,chunkCount));
        if (result == Result::Success) boot = Boot::UnifiedReady;
        break;
    case Boot::QueryHTT: {
        uint8_t request[4]{}; // HTT version request.
        result = send(HTTTX,htt,0,{request,sizeof(request)});
        if (result == Result::Success) boot = Boot::WaitHTTVersion;
        break;
    }
    case Boot::AllocateHTT:
        result = allocateHTTBuffers();
        if (result == Result::Success) boot = Boot::ConfigureHTTBank;
        break;
    case Boot::ConfigureHTTBank: {
        uint8_t bank[64]{};
        bank[0] = 6; bank[2] = 1; bank[3] = HTTDescriptorBytes;
        write64(bank + 4,httBank->busAddress());
        write16(bank + 38,MSDUCount - 1);
        bank[60] = 1; // Queue state record size. Queue-state feature remains disabled.
        result = send(HTTTX,htt,0,{bank,sizeof(bank)});
        if (result == Result::Success) boot = Boot::ConfigureHTTRX;
        break;
    }
    case Boot::ConfigureHTTRX: {
        uint8_t ring[48]{};
        ring[0] = 2; ring[1] = 1;
        write64(ring + 4,httRXRing->busAddress() + HTTRingCount * 8);
        write64(ring + 12,httRXRing->busAddress());
        write16(ring + 20,HTTRingCount); write16(ring + 22,HTTRXBufferBytes);
        write16(ring + 24,0xffff); write16(ring + 26,uint16_t(httRXProducer));
        const uint16_t offsets[] = {74, 90, 27, 37, 4, 26, 7, 12, 1, 2};
        for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) write16(ring + 28 + 2 * i,offsets[i]);
        result = send(HTTTX,htt,0,{ring,sizeof(ring)});
        if (result == Result::Success) boot = Boot::ConfigureHTTAggregation;
        break;
    }
    case Boot::ConfigureHTTAggregation: {
        uint8_t limits[4] = {5, 1, 1, 0};
        // WCN3990 uses the 64-bit target's four-byte AGGR_CFG v2 command.
        result = send(HTTTX,htt,0,{limits,sizeof(limits)});
        if (result == Result::Success) boot = Boot::CreateStation;
        break;
    }
    case Boot::CreateStation:
        result = sendWMI(WMIVdevCreate,createStation(command,sizeof(command),mac));
        if (result == Result::Success) boot = Boot::LoadChannels;
        break;
    case Boot::LoadChannels:
        result = sendWMI(WMIChannelList,RadioWire::channels(command,sizeof(command),channels,channelCount));
        if (result == Result::Success) boot = Boot::VerifyChannels;
        break;
    case Boot::VerifyChannels: {
        TLVWriter writer(command,sizeof(command));
        write32(writer.append(EchoTag,4),ChannelEchoToken);
        result = sendWMI(WMIEcho,writer.size());
        if (result == Result::Success) boot = Boot::WaitChannels;
        break;
    }
    default:
        break;
    }
    return result == Result::Busy ? Result::Success : result;
}
void Radio::loadChannelFrequencies() {
    for (auto frequency : Frequencies) {
        const bool band2G = frequency < 2500;
        if (!(service.bands & (band2G ? 2u : 1u))) continue;
        if (!validBand(frequency,band2G ? service.low2G : service.low5G,band2G ? service.high2G : service.high5G)) continue;
        if (service.channelLimit && channelCount >= service.channelLimit) break;
        channels[channelCount++] = frequency;
    }
}
bool Radio::hasChannel(uint16_t frequency) const {
    return Association::hasChannel(channels,channelCount,frequency);
}
void Radio::recordBSS(Span header,Span payload) {
    if (header.size < 40 || (read32(header.data + 20) & 0x39)) return;
    const auto bytes = read32(header.data + 16);
    const auto snr = read32(header.data + 4);
    const auto frequency = channelFrequency(read32(header.data));
    if (bytes > payload.size || snr > 95 || !hasChannel(frequency)) return;
    bool selectedFrequency = false;
    for (unsigned i = 0; i < scanRequest.channelCount; ++i) selectedFrequency |= scanRequest.frequencies[i] == frequency;
    if (!selectedFrequency) return;
    RadioBSS bss{};
    if (!parseBeacon({payload.data,bytes},frequency,int8_t(int(snr) - 95),bss)) return;
    if (payload.data[0] == BeaconSubtype) ++diagnostics.beaconCount;
    else ++diagnostics.probeResponseCount;
    if (scanRequest.ssidLength && (scanRequest.ssidLength != bss.ssidLength ||
        !same(scanRequest.ssid,bss.ssid,bss.ssidLength))) return;
    for (unsigned i = 0; i < bssCount; ++i) {
        if (!same(results[i].bssid,bss.bssid,sizeof(bss.bssid))) continue;
        if (bss.ssidLength || !results[i].ssidLength) results[i] = bss;
        else results[i].rssi = bss.rssi;
        return;
    }
    if (bssCount < RadioMaximumResults) results[bssCount++] = bss;
}
Result Radio::scan(const RadioScanRequest &request,uint64_t nowMS) {
    if (!ready()) return Result::NotReady;
    if (scanning == RadioScanState::Starting || scanning == RadioScanState::Running || scanAbort) return Result::Busy;
    if (join != Join::Idle && join != Join::Failed && join != Join::Authorized) return Result::Busy;
    if (request.channelCount > RadioMaximumChannels || request.ssidLength > sizeof(request.ssid)) return Result::Invalid;
    if (!request.passive) return Result::Unsupported;
    scanRequest = request;
    if (!scanRequest.channelCount) {
        scanRequest.channelCount = uint8_t(channelCount);
        for (unsigned i = 0; i < channelCount; ++i) scanRequest.frequencies[i] = channels[i];
    }
    for (unsigned i = 0; i < scanRequest.channelCount; ++i) {
        if (!hasChannel(scanRequest.frequencies[i])) return Result::Invalid;
        for (unsigned j = 0; j < i; ++j)
            if (scanRequest.frequencies[j] == scanRequest.frequencies[i]) return Result::Invalid;
    }
    scanID = 0xa000 | ((scanID + 1) & 0xfff);
    const auto result = sendWMI(WMIStartScan,startScan(command,sizeof(command),scanRequest,scanID));
    if (result != Result::Success) return result;
    diagnostics.scanID = scanID;
    diagnostics.scanEvents = diagnostics.scanReason = diagnostics.beaconCount = diagnostics.probeResponseCount = 0;
    bssCount = 0;
    scanning = RadioScanState::Starting;
    scanDeadline = nowMS + ScanTimeoutMS + 1000;
    return Result::Success;
}
Result Radio::poll(uint64_t epoch,uint64_t nowMS) {
    if (!generation || epoch != generation) return Result::NotReady;
    if (boot == Boot::Fault) return failure;
    lastPoll = nowMS;
    const auto previous = boot;
    if (!bootDeadline) bootDeadline = nowMS + BootTimeoutMS;
    for (auto index : RadioPipes) {
        const auto result = servicePipe(index);
        if (result != Result::Success) return fail(result);
    }
    auto result = advanceBoot();
    if (result != Result::Success) return fail(result);
    if (boot != previous) bootDeadline = nowMS + BootTimeoutMS;
    else if (!ready() && nowMS >= bootDeadline) return fail(Result::Timeout);
    if (ready()) {
        if (linkState() == RadioLinkState::Associated || linkState() == RadioLinkState::Authorized) {
            result = supplicant.advance(*this);
            if (result != Result::Success) {
                disassociate(nowMS);
                joinFailed = true;
            }
        }
        result = advanceJoin(nowMS);
        if (result != Result::Success) return fail(result);
    }
    if ((scanning == RadioScanState::Starting || scanning == RadioScanState::Running) && nowMS >= scanDeadline) {
        TLVWriter writer(command,sizeof(command));
        auto *request = writer.append(StopScanTag,16);
        write32(request,ScanRequestor); write32(request + 4,scanID);
        result = sendWMI(WMIStopScan,writer.size());
        if (result == Result::Busy && nowMS - scanDeadline < 1000) return Result::Success;
        if (result != Result::Success) return fail(result == Result::Busy ? Result::Timeout : result);
        scanning = RadioScanState::Failed;
        scanAbort = true;
        scanDeadline = nowMS + 1000;
    }
    if (scanAbort && nowMS >= scanDeadline) return fail(Result::Timeout);
    return Result::Success;
}
Result Radio::release(Buffer *&buffer) {
    if (!buffer) return Result::Success;
    if (buffer->currentState() == DMAState::DeviceOwned || buffer->currentState() == DMAState::Quarantined) {
        const auto result = buffer->isolate(generation);
        if (result != Result::Success) return result;
    }
    const auto result = buffer->release();
    if (result == Result::Success) { delete buffer; buffer = nullptr; }
    return result;
}
Result Radio::stop(uint64_t epoch) {
    if (!generation) return Result::Success;
    if (epoch != generation) return Result::Invalid;
    boot = Boot::Fault;
    failure = Result::NotReady;
    for (auto index : RadioPipes) {
        auto &pipe = pipes[index];
        if (!pipe.ring) continue;
        auto result = pipe.ring->shutdown(epoch);
        if (result != Result::Success) return result;
        result = pipe.ring->destroy();
        if (result != Result::Success) return result;
        pipe.ring = nullptr;
    }
    for (auto index : RadioPipes) {
        auto result = release(pipes[index].packets);
        if (result != Result::Success) return result;
        pipes[index] = {};
    }
    for (auto *&buffer : hostMemory) {
        const auto result = release(buffer);
        if (result != Result::Success) return result;
    }
    if (readIndices && (readIndices->currentState() == DMAState::DeviceOwned || readIndices->currentState() == DMAState::Quarantined)) {
        const auto isolated = registers.isolated(epoch);
        if (isolated != Result::Success) return isolated;
        const auto mode = registers.read(ReadIndexUpdate);
        if (mode == UINT32_MAX) return Result::Fault;
        registers.write(ReadIndexUpdate,mode & ~UpdateReadIndex);
        registers.write(ReadIndexLow,0);
        registers.write(ReadIndexHigh,0);
        if ((registers.read(ReadIndexUpdate) & UpdateReadIndex) || registers.read(ReadIndexLow) || registers.read(ReadIndexHigh))
            return Result::Fault;
        registers.bindReadIndices(nullptr);
    }
    Buffer **resources[] = {&readIndices,&httBank,&httRXRing,&httTX,&wmiMgmtTX};
    for (auto **buffer : resources) {
        const auto result = release(*buffer);
        if (result != Result::Success) return result;
    }
    for (auto *&buffer : httRXSlabs) {
        const auto result = release(buffer);
        if (result != Result::Success) return result;
    }
    generation = bootDeadline = scanDeadline = 0;
    boot = Boot::Off;
    failureStage = Boot::Off;
    failure = Result::Success;
    control = {256}; htt = {}; wmi = {};
    creditLimit = credits = creditSize = scanID = chunkCount = channelCount = bssCount = 0;
    service = {};
    serviceReadyValid = false;
    diagnostics = {};
    scanning = RadioScanState::Idle;
    scanAbort = false;
    join = Join::Idle;
    leaveTXDeadline = 0;
    leaveTXDescriptor = UINT32_MAX;
    supplicant.reset();
    keyPending = authorizePending = pairwiseKey = groupKey = false;
    vdevStarted = peerCreated = vdevUp = joinFailed = false;
    peerUnmapped = peerDeleteResponse = false;
    peerID = UINT16_MAX;
    httRXProducer = httRXConsumer = httVersion = 0;
    for (auto &owned : httRXOwned) owned = false;
    for (auto &owned : httTXOwned) owned = false;
    for (auto &owned : wmiMgmtTXOwned) owned = false;
    nextMgmtTXSlot = 0;
    return Result::Success;
}
Result Radio::destroy() {
    if (generation) return Result::Busy;
    delete this;
    return Result::Success;
}
}
