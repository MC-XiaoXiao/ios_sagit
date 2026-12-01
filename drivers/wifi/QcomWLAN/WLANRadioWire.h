// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <WLANProtocol.h>

namespace WLAN {
constexpr unsigned RadioMaximumChannels = 64;
constexpr unsigned RadioMaximumResults = 64;
struct RadioScanRequest {
    uint16_t frequencies[RadioMaximumChannels]{};
    uint8_t channelCount = 0;
    uint8_t ssidLength = 0;
    uint8_t ssid[32]{};
    bool passive = true;
};
struct RadioBSS {
    uint8_t bssid[6]{};
    uint8_t ssid[32]{};
    uint8_t ssidLength = 0;
    int8_t rssi = 0;
    uint16_t frequency = 0, capability = 0, beaconInterval = 0, ieLength = 0;
    uint64_t tsf = 0;
    uint8_t ies[768]{};
};
enum class RadioScanState : uint8_t { Idle, Starting, Running, Complete, Failed };
enum class RadioLinkState : uint8_t { Down, Associating, Associated, Authorized, Failed };
struct RadioAssociationRequest {
    uint8_t bssid[6]{}, ssid[32]{}, ssidLength = 0;
    uint16_t frequency = 0;
    bool wpa2 = false;
    bool hasPMK = false;
    uint8_t pmk[32]{};
};
struct RadioKey {
    uint8_t index = 0;
    bool pairwise = false;
    uint8_t bytes[16]{};
    uint64_t receiveSequence = 0;
};

namespace RadioWire {
// WCN3990 SNOC protocol fields from the repository's ath10k htc.h and
// wmi-tlv.h references. The wire is independent of the host C++ layout.
constexpr unsigned HTCHeader = 8, WMIHeader = 4, EndpointCount = 9;
constexpr unsigned HTTService = 0x300, WMIService = 0x100;
constexpr unsigned HTCTargetReady = 1, HTCConnect = 2, HTCConnected = 3, HTCSetup = 5;
constexpr unsigned WMIInit = 1, WMIServiceReady = 1, WMIReady = 2, WMIServiceAvailable = 3;
constexpr unsigned WMIStartScan = 0x3001, WMIStopScan = 0x3002, WMIChannelList = 0x3003;
constexpr unsigned WMIVdevCreate = 0x5001, WMIScanEvent = 0x3001, WMIMgmtRx = 0x7001;
constexpr unsigned WMIMgmtTXSend = 0x7008, WMIMgmtTXCompletion = 0x7006, WMIMgmtTXBundleCompletion = 0x7007;
constexpr unsigned ArrayWords = 16, ArrayBytes = 17, ArrayStructs = 18, ArrayFixed = 19;
constexpr unsigned ServiceReadyTag = 32, RegulatoryTag = 33, MemoryRequestTag = 34, ReadyTag = 35;
constexpr unsigned ScanEventTag = 36, MgmtRxTag = 44, InitTag = 74, ResourcesTag = 75, MemoryChunkTag = 76;
constexpr unsigned ScanTag = 77, StopScanTag = 78, ChannelListTag = 79, ChannelTag = 80, VdevCreateTag = 86;
constexpr unsigned ServiceAvailableTag = 0x22f;
constexpr unsigned MgmtTXSendTag = 0x1a6, MgmtTXCompletionTag = 0x1a7, MgmtTXBundleCompletionTag = 0x228;
constexpr unsigned WMIVdevStart = 0x5003, WMIVdevUp = 0x5005, WMIVdevStop = 0x5006, WMIVdevDown = 0x5007;
constexpr unsigned WMIInstallKey = 0x5009, WMIPeerCreate = 0x6001, WMIPeerDelete = 0x6002;
constexpr unsigned WMIPeerSet = 0x6004, WMIPeerAssociate = 0x6005, WMIEcho = 0x1d001;
constexpr unsigned WMIVdevStartResponse = 0x5001, WMIVdevStopped = 0x5002, WMIKeyInstalled = 0x5003;
constexpr unsigned WMIPeerKickout = 0x6001;
constexpr unsigned WMIPeerDeleteResponse = 0x6007, PeerDeleteResponseTag = 0x1c3;
constexpr uint8_t HTTPeerUnmap = 0x04;
constexpr unsigned VdevStartTag = 0x58, VdevUpTag = 0x5c, VdevStopTag = 0x5d, VdevDownTag = 0x5e;
constexpr unsigned InstallKeyTag = 0x60, PeerCreateTag = 0x61, PeerDeleteTag = 0x62, PeerSetTag = 0x64;
constexpr unsigned PeerAssociateTag = 0x65, VHTRatesTag = 0x66, EchoTag = 0x95;
constexpr unsigned VdevStartResponseTag = 0x28, VdevStoppedTag = 0x29, KeyInstalledTag = 0x2a;
constexpr unsigned PeerKickoutTag = 0x2b, EchoResponseTag = 0x36;
constexpr uint32_t ABI[] = {0x01000000, 53, 0x5f414351, 0x00004c4d, 0, 0};
constexpr uint32_t ScanRequestor = 0xa001;
constexpr uint32_t VdevRequestor = 0;
constexpr unsigned ScanStarted = 1, ScanComplete = 2, ScanDequeued = 16, ScanPreempted = 32, ScanStartFailed = 64;
constexpr unsigned ScanTerminalEvents = ScanComplete | ScanDequeued | ScanStartFailed;
constexpr uint8_t BeaconSubtype = 0x80, ProbeResponseSubtype = 0x50;
constexpr unsigned ScanTimeoutMS = 20000, MaxMemoryChunks = 32;
constexpr unsigned VdevCount = 4, PeerCount = 33, MSDUCount = 1056;
constexpr unsigned MgmtTXPrefixBytes = 64, MgmtTXBundleSupported = 1u << 9;

inline bool same(const uint8_t *a,const uint8_t *b,size_t count) {
    for (size_t i = 0; i < count; ++i) if (a[i] != b[i]) return false;
    return true;
}
inline void copy(uint8_t *out,const uint8_t *in,size_t count) {
    for (size_t i = 0; i < count; ++i) out[i] = in[i];
}
inline void write64(uint8_t *out,uint64_t value) {
    write32(out,uint32_t(value)); write32(out + 4,uint32_t(value >> 32));
}
inline uint64_t read64(const uint8_t *data) {
    return uint64_t(read32(data)) | uint64_t(read32(data + 4)) << 32;
}
inline bool unicast(const uint8_t *address) {
    if (address[0] & 1) return false;
    return address[0] || address[1] || address[2] || address[3] || address[4] || address[5];
}
enum class AddressSource { None, Factory, Firmware, Local };
struct StationAddresses {
    uint8_t factory[6]{}, local[6]{};
    const uint8_t *select(const uint8_t *firmware,AddressSource &source) const {
        if (unicast(factory)) { source = AddressSource::Factory; return factory; }
        if (unicast(firmware)) { source = AddressSource::Firmware; return firmware; }
        if ((local[0] & 3) == 2) { source = AddressSource::Local; return local; }
        source = AddressSource::None; return nullptr;
    }
};
struct Span { const uint8_t *data = nullptr; size_t size = 0; };
inline unsigned dataHeaderBytes(uint16_t frameControl) {
    unsigned header = (frameControl & 0x0300) == 0x0300 ? 30 : 24;
    if (frameControl & 0x0080) header += (frameControl & 0x8000) ? 6 : 2;
    return header;
}

struct CCMPIV {
    unsigned keyIndex = 0;
    bool extended = false, pnMatches = false, valid = false;
};
inline CCMPIV ccmpIV(Span original,uint64_t packetNumber) {
    if (!original.data || original.size < 2) return {};
    const auto fc = read16(original.data);
    if ((fc & 0x400c) != 0x4008) return {}; // Protected data frame.
    // WCN3990 stores the IV immediately after the original 802.11 header.
    const unsigned header = dataHeaderBytes(fc);
    if (original.size < header + 8) return {};
    const auto *iv = original.data + header;
    const auto ivPN = (uint64_t(read32(iv + 4)) << 16) | read16(iv);
    const bool pnMatches = ivPN == packetNumber;
    return {unsigned(iv[3] >> 6), bool(iv[3] & 0x20), pnMatches,
        (iv[3] & 0x3f) == 0x20 && !iv[2] && packetNumber && pnMatches};
}

constexpr uint8_t RFC1042SNAP[] = {0xaa, 0xaa, 3, 0, 0, 0};
struct NWIFIFrame {
    const uint8_t *destination, *source;
    unsigned headerBytes;
};
inline bool regularNWIFI(Span frame,Span original,const uint8_t *bssid,NWIFIFrame &out) {
    if (original.size < 24 || frame.size < 32 ||
        (read16(original.data) & 0x030c) != 0x0208 || !same(original.data + 10,bssid,6)) return false;
    const auto fc = read16(frame.data);
    if ((fc & 0x000c) != 8) return false;
    const bool toDS = fc & 0x0100, fromDS = fc & 0x0200;
    const bool fourAddress = toDS && fromDS;
    // WCN3990 supplies no L3 padding. The NWIFI header is rounded to a
    // dword independently of the original header saved in rx_hdr_status.
    const unsigned header = (dataHeaderBytes(fc) + 3) & ~3u;
    if (frame.size < header + 8 || !same(frame.data + header,RFC1042SNAP,sizeof(RFC1042SNAP))) return false;
    out = {frame.data + (toDS ? 16 : 4),
        frame.data + (fourAddress ? 24 : fromDS ? 16 : 10), header};
    return true;
}
struct HTCFrame { Span payload, trailer; uint8_t endpoint = 0; };
inline bool frame(const uint8_t *bytes,size_t count,HTCFrame &out) {
    if (count < HTCHeader || bytes[0] >= EndpointCount) return false;
    const auto length = read16(bytes + 2);
    const unsigned trail = bytes[1] & 2 ? bytes[4] : 0;
    if (length > count - HTCHeader || trail > length || ((bytes[1] & 2) && trail < 4)) return false;
    out.endpoint = bytes[0];
    out.payload = {bytes + HTCHeader, size_t(length) - trail};
    out.trailer = {bytes + HTCHeader + length - trail, trail};
    return true;
}
inline bool credits(Span reports,uint8_t endpoint,unsigned &returned) {
    returned = 0;
    while (reports.size) {
        if (reports.size < 4) return false;
        const auto length = reports.data[1];
        if (length > reports.size - 4) return false;
        if (reports.data[0] == 1) {
            if (!length || length % 4) return false;
            for (unsigned i = 4; i < 4u + length; i += 4)
                if (reports.data[i] == endpoint) returned += reports.data[i + 1];
        }
        reports.data += 4 + length;
        reports.size -= 4 + length;
    }
    return true;
}

class TLVReader {
    Span remaining;
    bool valid = true;
public:
    explicit TLVReader(Span span) : remaining(span) {}
    bool next(unsigned &tag,Span &value) {
        if (!valid || !remaining.size) return false;
        if (remaining.size < 4) { valid = false; return false; }
        const auto length = read16(remaining.data);
        if (length > remaining.size - 4) { valid = false; return false; }
        tag = read16(remaining.data + 2);
        value = {remaining.data + 4, length};
        remaining.data += 4 + length;
        remaining.size -= 4 + length;
        return true;
    }
    bool good() const { return valid; }
};
class TLVWriter {
    uint8_t *data;
    size_t capacity, written = 0;
    bool valid = true;
public:
    TLVWriter(uint8_t *buffer,size_t bytes) : data(buffer),capacity(bytes) {}
    uint8_t *append(unsigned tag,size_t length) {
        if (!valid || length > UINT16_MAX || capacity - written < 4 || length > capacity - written - 4) {
            valid = false;
            return nullptr;
        }
        auto *start = data + written;
        write16(start,uint16_t(length));
        write16(start + 2,uint16_t(tag));
        for (size_t i = 0; i < length; ++i) start[i + 4] = 0;
        written += 4 + length;
        return start + 4;
    }
    size_t size() const { return valid ? written : 0; }
};

struct MemoryRequest { uint32_t id = 0, unitSize = 0, units = 0; };
struct MemoryChunk { uint32_t id = 0, bytes = 0; uint64_t address = 0; };
struct RegulatoryCapabilities {
    uint32_t eepromDomain = 0, eepromDomainExt = 0;
    int32_t minTxPower = 0, maxTxPower = 0;
};
struct ServiceReady {
    unsigned channelLimit = 0, count = 0;
    uint32_t bands = 0, low2G = 0, high2G = 0, low5G = 0, high5G = 0;
    RegulatoryCapabilities capabilities{};
    bool reorder = false, wideAddress = false;
    bool managementTXHTT = false, managementTXWMI = false;
    bool syncDeleteCommands = false;
    MemoryRequest requests[MaxMemoryChunks]{};
};
inline bool serviceBit(Span map,unsigned bit) {
    if (bit >= map.size || map.size % 4) return false;
    return read32(map.data + 4 * (bit / 4)) & (1u << (bit % 4));
}
inline bool serviceReady(Span packet,ServiceReady &out) {
    Span fixed{}, regulatory{}, memory{}, map{}, item;
    TLVReader tlvs(packet);
    unsigned tag;
    while (tlvs.next(tag,item)) {
        if (tag == ServiceReadyTag && !fixed.data) fixed = item;
        if (tag == RegulatoryTag && !regulatory.data) regulatory = item;
        if (tag == ArrayStructs && !memory.data) memory = item;
        if (tag == ArrayWords && !map.data) map = item;
    }
    if (!tlvs.good() || fixed.size < 84 || regulatory.size < 36 || !memory.data || !map.data) return false;
    for (unsigned i = 0; i < sizeof(ABI) / sizeof(ABI[0]); ++i)
        if (i != 1 && read32(fixed.data + 4 + 4 * i) != ABI[i]) return false;
    out.bands = read32(fixed.data + 28);
    // hal_reg_capabilities EEPROM fields and wmi_tlv_svc_rdy_ev power fields.
    out.capabilities = {read32(regulatory.data),read32(regulatory.data + 4),
        int32_t(read32(fixed.data + 52)),int32_t(read32(fixed.data + 56))};
    out.low2G = read32(regulatory.data + 20); out.high2G = read32(regulatory.data + 24);
    out.low5G = read32(regulatory.data + 28); out.high5G = read32(regulatory.data + 32);
    out.channelLimit = read32(fixed.data + 76);
    out.reorder = serviceBit(map,65);
    out.managementTXHTT = serviceBit(map,75);
    out.managementTXWMI = serviceBit(map,76);
    out.syncDeleteCommands = serviceBit(map,92);
    const auto count = read32(fixed.data + 72);
    if (count > MaxMemoryChunks) return false;
    out.count = 0;
    TLVReader requests(memory);
    while (requests.next(tag,item)) {
        if (out.count >= count || tag != MemoryRequestTag || item.size < 16) return false;
        const auto id = read32(item.data), unitSize = read32(item.data + 4);
        const auto flags = read32(item.data + 8);
        const auto units = flags & 6 ? PeerCount + 1 : flags & 1 ? VdevCount + 1 : read32(item.data + 12);
        if (!unitSize || unitSize > 1024 * 1024 || !units || (flags & ~7u)) return false;
        out.requests[out.count++] = {id, (unitSize + 3) & ~3u, units};
    }
    return requests.good() && out.count == count;
}

inline size_t init(uint8_t *data,size_t capacity,const ServiceReady &service,const MemoryChunk *chunks,unsigned count) {
    if (count > MaxMemoryChunks) return 0;
    TLVWriter message(data,capacity);
    auto *fixed = message.append(InitTag,28);
    auto *resources = message.append(ResourcesTag,176);
    auto *memory = message.append(ArrayStructs,count * 20);
    if (!fixed || !resources || !memory) return 0;
    for (unsigned i = 0; i < sizeof(ABI) / sizeof(ABI[0]); ++i) write32(fixed + 4 * i,ABI[i]);
    write32(fixed + 24,count);
    const uint32_t offload = service.reorder ? VdevCount : 0;
    const uint32_t config[] = {
        VdevCount, PeerCount, offload, offload, 2, PeerCount * 2, 16, 7, 7,
        100, 100, 100, 40, 1, 4, VdevCount, VdevCount, 8, 0, 0, 0, 0x400, 2,
        0, 0, 0, 0, 2, MSDUCount, 2, 1, 32, 2, 5, 22, 6, 0, 1, 1, 0, 0, 0, 0,
        service.managementTXWMI ? MgmtTXBundleSupported : 0
    };
    static_assert(sizeof(config) == 176);
    for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); ++i) write32(resources + 4 * i,config[i]);
    TLVWriter chunkWriter(memory,count * 20);
    for (unsigned i = 0; i < count; ++i) {
        auto *item = chunkWriter.append(MemoryChunkTag,16);
        if (!item || (!service.wideAddress && chunks[i].address > UINT32_MAX)) return 0;
        write32(item,chunks[i].id);
        write32(item + 4,uint32_t(chunks[i].address));
        write32(item + 8,chunks[i].bytes);
        write32(item + 12,uint32_t(chunks[i].address >> 32));
    }
    return message.size();
}
inline size_t managementTXCommand(uint8_t *data,size_t capacity,uint32_t id,uint64_t address,Span frame) {
    if (!frame.data || !frame.size || frame.size > UINT32_MAX) return 0;
    const auto prefix = frame.size < MgmtTXPrefixBytes ? frame.size : MgmtTXPrefixBytes;
    const auto padded = (prefix + 3) & ~size_t(3);
    TLVWriter writer(data,capacity);
    auto *fixed = writer.append(MgmtTXSendTag,28);
    auto *bytes = writer.append(ArrayBytes,padded);
    if (!fixed || !bytes) return 0;
    // Vdev 0 transmits on its current channel.
    write32(fixed + 4,id);
    write64(fixed + 12,address);
    write32(fixed + 20,uint32_t(frame.size));
    write32(fixed + 24,uint32_t(padded));
    copy(bytes,frame.data,prefix);
    return writer.size();
}

inline void stationManagementHeader(uint8_t *frame,uint8_t subtype,const uint8_t *station,
    const uint8_t *bssid,uint16_t sequence) {
    write16(frame,subtype);
    write16(frame + 2,0);
    copy(frame + 4,bssid,6);
    copy(frame + 10,station,6);
    copy(frame + 16,bssid,6);
    write16(frame + 22,uint16_t(sequence << 4));
}
inline size_t stationLeaveFrame(uint8_t *frame,const uint8_t *station,const uint8_t *bssid,uint16_t sequence) {
    stationManagementHeader(frame,0xc0,station,bssid,sequence);
    write16(frame + 24,3); // Deauthentication: the sending station is leaving.
    return 26;
}

struct MgmtTXReports {
    unsigned count = 0;
    Span descriptors{}, statuses{};
};
inline bool managementTXReports(Span packet,bool bundle,MgmtTXReports &out) {
    TLVReader reader(packet);
    Span fixed{}, descriptors{}, statuses{}, item;
    unsigned tag;
    while (reader.next(tag,item)) {
        if (tag == (bundle ? MgmtTXBundleCompletionTag : MgmtTXCompletionTag)) {
            if (fixed.data) return false;
            fixed = item;
        } else if (bundle && tag == ArrayWords) {
            if (!descriptors.data) descriptors = item;
            else if (!statuses.data) statuses = item;
        }
    }
    if (!reader.good() || fixed.size < (bundle ? 4u : 16u)) return false;
    if (!bundle) {
        out = {1,{fixed.data,4},{fixed.data + 4,4}};
        return true;
    }
    const auto count = read32(fixed.data);
    if (!descriptors.data || !statuses.data || descriptors.size % 4 || statuses.size % 4 ||
        count > descriptors.size / 4 || count > statuses.size / 4) return false;
    out = {count,descriptors,statuses};
    return true;
}

inline size_t createStation(uint8_t *data,size_t capacity,const uint8_t *mac) {
    TLVWriter writer(data,capacity);
    auto *p = writer.append(VdevCreateTag,20);
    if (!p || !unicast(mac)) return 0;
    write32(p + 4,2); // Station vdev 0.
    copy(p + 12,mac,6);
    return writer.size();
}
inline uint16_t channelFrequency(uint32_t channel) {
    if (channel && channel < 14) return uint16_t(2407 + channel * 5);
    if (channel == 14) return 2484;
    if (channel >= 36 && channel <= 177) return uint16_t(5000 + channel * 5);
    return 0;
}
inline size_t channels(uint8_t *data,size_t capacity,const uint16_t *frequencies,unsigned count) {
    if (!count || count > RadioMaximumChannels) return 0;
    TLVWriter message(data,capacity);
    auto *fixed = message.append(ChannelListTag,4);
    auto *list = message.append(ArrayStructs,count * 28);
    if (!fixed || !list) return 0;
    write32(fixed,count);
    TLVWriter channelWriter(list,count * 28);
    for (unsigned i = 0; i < count; ++i) {
        const auto freq = frequencies[i];
        auto *channel = channelWriter.append(ChannelTag,24);
        write32(channel,freq); write32(channel + 4,freq);
        const uint32_t mode = freq == 2484 ? 2 : freq < 2500 ? 1 : 0;
        write32(channel + 12,mode | (1u << 7)); // Passive, no probe transmissions.
    }
    return message.size();
}
inline size_t startScan(uint8_t *data,size_t capacity,const RadioScanRequest &request,uint32_t scanID) {
    if (!request.channelCount || request.channelCount > RadioMaximumChannels || request.ssidLength > sizeof(request.ssid)) return 0;
    TLVWriter writer(data,capacity);
    auto *fixed = writer.append(ScanTag,100);
    auto *list = writer.append(ArrayWords,request.channelCount * 4);
    auto *ssid = writer.append(ArrayFixed,request.ssidLength ? 36 : 0);
    auto *bssid = writer.append(ArrayFixed,8);
    writer.append(ArrayBytes,0);
    if (!fixed || !list || !ssid || !bssid || !writer.size()) return 0;
    const uint32_t config[] = {
        scanID, ScanRequestor, 0, 0, 0x15f, 50, 150, 50, 500, 0, 0, 0,
        ScanTimeoutMS, 5, 0x31, 0, request.channelCount, 1, request.ssidLength ? 1u : 0u, 0, 0
    };
    for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); ++i) write32(fixed + 4 * i,config[i]);
    for (unsigned i = 0; i < request.channelCount; ++i) write32(list + i * 4,request.frequencies[i]);
    if (request.ssidLength) { write32(ssid,request.ssidLength); copy(ssid + 4,request.ssid,request.ssidLength); }
    for (unsigned i = 0; i < 6; ++i) bssid[i] = 0xff;
    return writer.size();
}
enum BeaconIEPriority { BeaconSSID, BeaconRSN, BeaconJoinParameters, BeaconOther, BeaconPriorityCount };
inline BeaconIEPriority beaconIEPriority(const uint8_t *element) {
    switch (element[0]) {
    case 0: return BeaconSSID;
    case 48: return BeaconRSN;
    case 1: case 50: // Supported Rates, Extended Supported Rates
    case 3: case 7: // DS Parameter Set, Country
    case 244: return BeaconJoinParameters; // RSN Extension
    case 221: {
        constexpr uint8_t wpa[] = {0x00,0x50,0xf2,0x01};
        if (element[1] >= sizeof(wpa) && same(element + 2,wpa,sizeof(wpa))) return BeaconJoinParameters;
        break;
    }
    }
    return BeaconOther;
}
inline bool parseBeacon(Span frame,uint16_t frequency,int8_t rssi,RadioBSS &out) {
    if (!frame.data || frame.size < 36) return false;
    const auto subtype = read16(frame.data) & 0x00ff;
    if ((subtype != BeaconSubtype && subtype != ProbeResponseSubtype) || !unicast(frame.data + 16) || !frequency) return false;
    const bool compact = frame.size - 36 > sizeof(out.ies);
    size_t budget[BeaconPriorityCount]{};
    const uint8_t *ssid = nullptr;
    for (size_t i = 36; i < frame.size;) {
        if (frame.size - i < 2) return false;
        const auto *element = frame.data + i;
        const unsigned bytes = 2u + element[1];
        if (bytes > frame.size - i) return false;
        if (element[0] == 0) {
            if (ssid || element[1] > sizeof(out.ssid)) return false;
            ssid = element;
        }
        if (compact) budget[beaconIEPriority(element)] += bytes;
        i += bytes;
    }
    if (!ssid) return false;
    uint8_t visible = 0;
    for (unsigned n = 0; n < ssid[1]; ++n) visible |= ssid[2 + n];
    out.ssidLength = visible ? ssid[1] : 0;
    copy(out.ssid,ssid + 2,ssid[1]);
    copy(out.bssid,frame.data + 16,6);
    out.frequency = frequency;
    out.rssi = rssi;
    out.tsf = uint64_t(read32(frame.data + 24)) | uint64_t(read32(frame.data + 28)) << 32;
    out.beaconInterval = read16(frame.data + 32);
    out.capability = read16(frame.data + 34);
    if (!compact) {
        out.ieLength = uint16_t(frame.size - 36);
        copy(out.ies,frame.data + 36,out.ieLength);
        return true;
    }
    // The result ABI has 768 IE bytes. Reserve space for identity, security
    // and station parameters first. Export complete elements in wire order.
    size_t available = sizeof(out.ies);
    for (auto &bytes : budget) {
        if (bytes > available) bytes = available;
        available -= bytes;
    }
    out.ieLength = 0;
    for (size_t i = 36; i < frame.size;) {
        const auto *element = frame.data + i;
        const unsigned bytes = 2u + element[1];
        auto &remaining = budget[beaconIEPriority(element)];
        if (bytes <= remaining) {
            copy(out.ies + out.ieLength,element,bytes);
            out.ieLength += uint16_t(bytes);
            remaining -= bytes;
        }
        i += bytes;
    }
    return true;
}
}
}
