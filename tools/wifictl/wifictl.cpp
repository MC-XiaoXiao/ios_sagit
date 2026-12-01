// SPDX-License-Identifier: BSD-2-Clause
#include <IOKitUser.h>
#include <IOKit/IOReturn.h>
#include <WLANProtocol.h>
#include <errno.h>
#include <net/if.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <termios.h>
#include <unistd.h>
#include <uuid/uuid.h>

namespace {
constexpr uint16_t PrivacyCapability = 1U << 4;
constexpr unsigned MaxScanPolls = 250;
constexpr unsigned MaxJoinPolls = 150;
constexpr useconds_t PollInterval = 100000;

kern_return_t services(const char *name, mach_port_t &iterator) {
    auto matching = IOServiceMatching(name);
    if (!matching) return KERN_RESOURCE_SHORTAGE;
    return IOServiceGetMatchingServices(MACH_PORT_NULL, matching, &iterator);
}

void writeProperty(mach_port_t service, const char *name) {
    auto key = CFStringCreateWithCString(kCFAllocatorDefault, name, kCFStringEncodingUTF8);
    if (!key) return;
    auto value = IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    CFRelease(key);
    if (!value) return;
    const auto type = CFGetTypeID(value);
    if (type == CFStringGetTypeID()) {
        char text[4097]; // Up to 1024 modem crash-reason characters in UTF-8.
        if (CFStringGetCString(static_cast<CFStringRef>(value), text, sizeof(text), kCFStringEncodingUTF8))
            printf("  %s=%s\n", name, text);
    } else if (type == CFBooleanGetTypeID()) {
        printf("  %s=%s\n", name, CFBooleanGetValue(static_cast<CFBooleanRef>(value)) ? "true" : "false");
    } else if (type == CFNumberGetTypeID()) {
        int64_t scalar = 0;
        if (CFNumberGetValue(static_cast<CFNumberRef>(value), kCFNumberSInt64Type, &scalar)) {
            if (!strcmp(name, "WLANWMIHwMinTxPower") || !strcmp(name, "WLANWMIHwMaxTxPower"))
                printf("  %s=%d\n", name, int(int32_t(uint32_t(scalar))));
            else
                printf("  %s=%lld (0x%llx)\n", name, (long long)scalar, (unsigned long long)scalar);
        }
    }
    CFRelease(value);
}

template <size_t Count>
bool diagnostics(const char *name, const char *const (&properties)[Count]) {
    mach_port_t iterator = MACH_PORT_NULL;
    if (const auto result = services(name, iterator)) {
        fprintf(stderr, "%s registry lookup failed: 0x%x\n", name, result);
        return false;
    }
    unsigned found = 0;
    for (mach_port_t service; (service = IOIteratorNext(iterator));) {
        printf("%s[%u]\n", name, found++);
        for (const auto *property : properties) writeProperty(service, property);
        IOObjectRelease(service);
    }
    IOObjectRelease(iterator);
    if (!found) printf("%s not found\n", name);
    return found != 0;
}

bool diagnostics() {
    const char *const wlan[] = {"WLANState", "WLANTransportReady", "WLANNativeInterfaceReady",
        "WLANMissingRequirements", "WLANResourceMask", "WLANGeneration", "WLANQuarantined", "WLANLastResult",
        "WLANStartStage", "WLANStartResult", "WLANReleaseStage", "WLANReleaseResult", "WLANReleaseStep",
        "WLANFirmwareStep", "WLANModemOpenStatus", "WLANQMIServicePort", "WLANLastQMIRequest", "WLANLastQMIError",
        "WLANChipID", "WLANBoardID", "WLANMSAReadyIndication", "WLANFirmwareReadyIndication", "WLANNativeAttachStage",
        "WLANFactoryMACRequestHasAddress", "WLANFactoryMACRequestResult", "WLANFactoryMACQMIError",
        "WLANBDFTotalBytes", "WLANBDFSegment", "WLANBDFSegmentBytes", "WLANBDFFinalSegment",
        "WLANBDFAcceptedSegments", "WLANBDFResponseError", "WLANMSAReadyBeforeBDF",
        "WLANMapperStatus", "WLANMapperFailureStage", "WLANMapperFailureStatus",
        "WLANMapperFailureRegister", "WLANMapperFailureExpected", "WLANMapperFailureObserved",
        "WLANRadioBootStage", "WLANRadioFailureStage", "WLANRadioError", "WLANWMIServiceReady",
        "WLANWMIReady", "WLANWMIReadyStatus", "WLANWMIReadyAddressValid", "WLANStationAddressSource",
        "WLANHTCAdvertisedCredits", "WLANHTCCreditLimit", "WLANHTCCreditSize", "WLANHTCControlCreditsReturned",
        "WLANRadioReadyTimeMS", "WLANRadioFailureTimeMS", "WLANHTTMajor", "WLANHTTMinor", "WLANHTTFullRXReorder", "WLANHTTDataReady",
        "WLANWMITxCommand", "WLANWMITxBytes", "WLANWMITxCreditsNeeded", "WLANWMITxCreditsAvailable", "WLANWMITxInFlight",
        "WLANWMIRegDomain", "WLANWMIRegDomainExt",
        "WLANWMIHwMinTxPower", "WLANWMIHwMaxTxPower", "WLANWMIScanState", "WLANWMIScanID",
        "WLANWMIScanEvents", "WLANWMIScanReason", "WLANWMIScanBeaconCount",
        "WLANWMIScanProbeResponseCount", "WLANWMIScanBSSCount"};
    const char *const baseband[] = {"BasebandState", "BasebandHardwareReady", "BasebandBootStep",
        "BasebandBootResult", "BasebandBootFailure", "BasebandBootCleanupResult",
        "BasebandRuntimeResult", "BasebandRuntimeFailure", "BasebandRuntimeFailureTimeMS",
        "BasebandCrashReason", "BasebandCrashReasonResult",
        "BasebandCrashReasonBytes", "BasebandCrashReasonSource", "BasebandCrashReasonGlobalIOReturn",
        "BasebandCrashReasonIOReturn", "BasebandCrashReasonStage",
        "BasebandCrashReasonLookupStage", "BasebandSupplementalCrashResult", "BasebandSupplementalCrashItem",
        "BasebandSupplementalCrashText", "BasebandMissingRequirements",
        "BasebandFailedClockOperation", "BasebandFailedClockID", "BasebandFailedClockStatus",
        "BasebandFailedAXIStep", "BasebandFailedAXIPort", "BasebandFailedAXIResult",
        "BasebandSignalStep", "BasebandFailedSMEMItem", "BasebandFailedSMEMStatus",
        "BasebandReadyReason", "BasebandReadyElapsedMS", "BasebandSMP2PStage", "BasebandSMP2PResult",
        "BasebandSMP2PState", "BasebandGLINKStage", "BasebandGLINKResult", "BasebandWatchdogSeen",
        "BasebandMSSReadyTimeMS", "BasebandIPAService", "BasebandIPASMP2P",
        "BasebandGLINKPumpStep", "BasebandGLINKRxHead", "BasebandGLINKRxTail", "BasebandGLINKRxAvailable",
        "BasebandGLINKRxFrames", "BasebandGLINKRxBytes", "BasebandGLINKNegotiation", "BasebandGLINKFeatures",
        "BasebandGLINKRxCommand", "BasebandGLINKRxChannel", "BasebandGLINKRxArgument",
        "BasebandGLINKRxWireBytes", "BasebandGLINKTxHead", "BasebandGLINKTxTail",
        "BasebandGLINKRxIntentBytes", "BasebandGLINKRxIntentId", "BasebandGLINKIntentValidation",
        "BasebandGLINKRx0", "BasebandGLINKRx1", "BasebandGLINKRx2", "BasebandGLINKRx3",
        "BasebandGLINKRx4", "BasebandGLINKRx5",
        "BasebandQ6Step", "BasebandQ6XOStatus", "BasebandPBLStatus", "BasebandMBAStatus",
        "BasebandNativeQuarantined", "BasebandResourcesQuarantined",
        "BasebandQRTRRxControl", "BasebandQRTRRxData", "BasebandQRTRRxHello", "BasebandQRTRRxNewServer",
        "BasebandQRTRFirst", "BasebandQRTRFirstHello", "BasebandQRTRRx0", "BasebandQRTRRx1",
        "BasebandQRTRRx2", "BasebandQRTRRx3", "BasebandQRTRLastServer", "BasebandQRTRLastResume",
        "BasebandPDMapperReady", "BasebandPDMapperReadRequests", "BasebandPDMapperAnswers",
        "BasebandPDMapperService", "BasebandPDMapperDomains", "BasebandPDMapperError", "BasebandTFTPReady",
        "BasebandTFTPRequests", "BasebandTFTPCompleted", "BasebandTFTPRejected", "BasebandTFTPTimeouts",
        "BasebandWLANImageRequested", "BasebandWLANImageTransfer", "BasebandWLANImageStatCompletions",
        "BasebandWLANImageFullReads", "BasebandRFSABufferResult",
        "BasebandRFSAReady", "BasebandRFSAAnswered", "BasebandRMTFSSnapshotResult",
        "BasebandRMTFSReady", "BasebandRMTFSAnswers", "BasebandRMTFSReadWrites", "BasebandRMTFSRelative",
        "BasebandRMTFSCommand", "BasebandRMTFSError",
        "BasebandDiagControlPublished", "BasebandDiagDataPublished", "BasebandDiagControlPackets",
        "BasebandDiagDataPackets", "BasebandDiagMalformedControl", "BasebandDiagFeatureReplies",
        "BasebandDiagHandshakes", "BasebandDiagResumes", "BasebandDiagDataBytes",
        "BasebandDiagFirstControl", "BasebandDiagPeerFeatures", "BasebandDiagHostFeatures",
        "BasebandDiagDCIPublished", "BasebandDiagDCIPackets", "BasebandDiagDCIBytes"};
    const char *const interface[] = {"IOInterfaceName", "BSD Name", "IO80211InterfaceRole", "IOInterfaceFlags"};
    const bool haveWLAN = diagnostics("QcomWLAN", wlan);
    const bool haveBaseband = diagnostics("QcomBaseband", baseband);
    const bool haveInterface = diagnostics("WLANEthernetInterface", interface);
    return haveWLAN || haveBaseband || haveInterface;
}

kern_return_t radioCall(mach_port_t connection, WLAN::Selector selector, const void *input = nullptr,
                       size_t inputSize = 0, void *output = nullptr, size_t outputSize = 0) {
    size_t actual = outputSize;
    auto result = IOConnectCallMethod(connection, selector, nullptr, 0, input, inputSize,
                                     nullptr, nullptr, output, outputSize ? &actual : nullptr);
    if (!result && actual != outputSize) return KERN_INVALID_ARGUMENT;
    return result;
}

void writeSSID(const uint8_t *ssid, unsigned length) {
    if (!length) {
        fputs("<hidden>", stdout);
        return;
    }
    putchar('"');
    for (unsigned i = 0; i < length; ++i) {
        const auto ch = ssid[i];
        if (ch < 0x20 || ch > 0x7e) printf("\\x%02x", unsigned(ch));
        else {
            if (ch == '\\' || ch == '"') putchar('\\');
            putchar(ch);
        }
    }
    putchar('"');
}

void writeBSSID(const uint8_t *bssid) {
    for (unsigned i = 0; i < 6; ++i) printf("%s%02x", i ? ":" : "", unsigned(bssid[i]));
}

// 22H374 IO80211.framework's BSD ioctl envelope and scan request/result.
struct AppleRequest {
    char name[IFNAMSIZ];
    uint32_t selector;
    int32_t value;
    uint32_t length;
    uint32_t padding;
    uint64_t data;
};
constexpr unsigned long AppleGet = _IOWR('i', 201, AppleRequest);
constexpr unsigned long AppleSet = _IOW('i', 200, AppleRequest);
static_assert(sizeof(AppleRequest) == 40 && offsetof(AppleRequest, data) == 32);
static_assert(AppleGet == 0xc02869c9 && AppleSet == 0x802869c8);

struct InterfaceType {
    char name[IFNAMSIZ];
    uint32_t type, family, subfamily, reserved;
};
constexpr unsigned long GetInterfaceType = _IOWR('i', 159, InterfaceType);
static_assert(GetInterfaceType == 0xc020699f);
constexpr uint32_t EthernetType = 6, WiFiSubfamily = 3;
constexpr unsigned DriverVersion = 43, SupportedChannels = 27, NativeScan = 10, NativeScanResult = 11;
constexpr unsigned NativeAssociate = 20, NativeAssociateResult = 21;
constexpr size_t NativeAssociateBytes = 0x384;
constexpr size_t ScanRequestBytes = 0x1598, ScanRequestUUIDOffset = 0x154c;
constexpr size_t ScanResultBytes = 0x8d8, ScanResultUUIDOffset = 0x88c, ScanUUIDBytes = 64;

bool nativeInterfaceName(char (&name)[IFNAMSIZ]) {
    mach_port_t iterator = MACH_PORT_NULL;
    if (const auto status = services("WLANEthernetInterface", iterator)) {
        fprintf(stderr, "native interface lookup failed: 0x%x\n", status);
        return false;
    }
    const auto interface = IOIteratorNext(iterator);
    const auto extra = IOIteratorNext(iterator);
    IOObjectRelease(iterator);
    if (!interface || extra) {
        if (interface) IOObjectRelease(interface);
        if (extra) IOObjectRelease(extra);
        fputs("expected one published WLANEthernetInterface\n", stderr);
        return false;
    }
    const auto property = IORegistryEntryCreateCFProperty(interface, CFSTR("IOInterfaceName"), kCFAllocatorDefault, 0);
    IOObjectRelease(interface);
    const bool named = property && CFGetTypeID(property) == CFStringGetTypeID() &&
        CFStringGetCString(static_cast<CFStringRef>(property), name, sizeof(name), kCFStringEncodingASCII) && name[0];
    if (property) CFRelease(property);
    if (!named) fputs("native interface has no BSD name\n", stderr);
    return named;
}

int apple80211(int socket, const char (&name)[IFNAMSIZ], unsigned long command, unsigned selector,
               void *data, uint32_t &length, int32_t *value = nullptr) {
    AppleRequest request{};
    memcpy(request.name, name, IFNAMSIZ);
    request.selector = selector;
    request.length = length;
    request.data = reinterpret_cast<uintptr_t>(data);
    if (ioctl(socket, command, &request) < 0) return errno;
    length = request.length;
    if (value) *value = request.value;
    return 0;
}

int readNativeScan(int socket, const char (&name)[IFNAMSIZ], const char (&uuid)[ScanUUIDBytes],
                   const char *ssid = nullptr, WLAN::ScanResult *selected = nullptr) {
    unsigned count = 0, polls = 0;
    bool found = false;
    constexpr uint8_t zeroBSSID[6]{};
    for (;;) {
        uint8_t result[ScanResultBytes]{};
        memcpy(result + ScanResultUUIDOffset, uuid, sizeof(uuid));
        uint32_t length = sizeof(result);
        const int status = apple80211(socket, name, AppleGet, NativeScanResult, result, length);
        if (status == EIO) {
            printf("native passive scan returned %u BSS\n", count);
            return selected && !found ? ENOENT : 0;
        }
        if (status == ENOENT && !count) {
            if (++polls == MaxScanPolls) return ETIMEDOUT;
            usleep(PollInterval);
            continue;
        }
        if (status) return status;
        if (count == WLAN::ScanResultLimit || length != sizeof(result) || WLAN::read32(result) != 1 ||
            WLAN::read32(result + 4) != 1 || !WLAN::read32(result + 8) ||
            memcmp(result + ScanResultUUIDOffset, uuid, sizeof(uuid)) ||
            (result[0x1c] & 1) || !memcmp(result + 0x1c, zeroBSSID, sizeof(zeroBSSID)) ||
            result[0x60] > WLAN::SSIDLimit || WLAN::read16(result + 0x8a) > WLAN::ScanIELimit)
            return EPROTO;
        ++count;
        if (selected && ssid && strlen(ssid) == result[0x60] &&
            !memcmp(ssid, result + 0x61, result[0x60]) &&
            (!found || int16_t(WLAN::read16(result + 0x16)) > selected->rssi)) {
            *selected = {};
            selected->ssidLength = result[0x60];
            memcpy(selected->ssid, result + 0x61, selected->ssidLength);
            memcpy(selected->bssid, result + 0x1c, sizeof(selected->bssid));
            const auto channel = WLAN::read32(result + 8);
            selected->frequency = channel == 14 ? 2484 : channel < 14 ? uint16_t(2407 + channel * 5) :
                uint16_t(5000 + channel * 5);
            selected->rssi = int16_t(WLAN::read16(result + 0x16));
            selected->capability = WLAN::read16(result + 0x1a);
            found = true;
        }
        writeBSSID(result + 0x1c);
        printf(" channel=%u %d dBm %s ", WLAN::read32(result + 8), int(int16_t(WLAN::read16(result + 0x16))),
               (WLAN::read16(result + 0x1a) & PrivacyCapability) ? "protected" : "open");
        writeSSID(result + 0x61, result[0x60]);
        putchar('\n');
    }
}

int requestNativeScan(int socket, const char (&name)[IFNAMSIZ], const char *ssid = nullptr,
                      WLAN::ScanResult *selected = nullptr) {
    InterfaceType interface{};
    memcpy(interface.name, name, IFNAMSIZ);
    if (ioctl(socket, GetInterfaceType, &interface) < 0) return errno;
    if (interface.type != EthernetType || interface.subfamily != WiFiSubfamily) return ENODEV;

    char version[256]{};
    uint32_t length = sizeof(version);
    if (const auto status = apple80211(socket, name, AppleGet, DriverVersion, version, length)) return status;
    if (!length || length > sizeof(version)) return EPROTO;
    const unsigned versionLength = length;
    uint8_t channels[8 + WLAN::ScanChannelLimit * 12]{};
    length = sizeof(channels);
    if (const auto status = apple80211(socket, name, AppleGet, SupportedChannels, channels, length)) return status;
    const uint32_t channelCount = WLAN::read32(channels + 4);
    if (WLAN::read32(channels) != 1 || !channelCount || channelCount > WLAN::ScanChannelLimit ||
        length != 8 + channelCount * 12) return EPROTO;

    char uuid[ScanUUIDBytes]{};
    uuid_t identifier;
    uuid_generate_random(identifier);
    uuid_unparse_lower(identifier, uuid);
    uint8_t request[ScanRequestBytes]{};
    WLAN::write32(request, 1);
    memcpy(request + ScanRequestUUIDOffset, uuid, sizeof(uuid));
    length = sizeof(request);
    printf("native interface=%s driver=%.*s channels=%u\n", name, int(versionLength), version, channelCount);
    // WLANEthernetInterface implements SET 10 as a passive scan on its allowed channels.
    if (const auto status = apple80211(socket, name, AppleSet, NativeScan, request, length)) return status;
    return readNativeScan(socket, name, uuid, ssid, selected);
}

int nativeScan() {
    char name[IFNAMSIZ]{};
    if (!nativeInterfaceName(name)) return 1;
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        perror("native-scan socket");
        return 1;
    }
    const int status = requestNativeScan(fd, name);
    close(fd);
    if (!status) return 0;
    fprintf(stderr, "native-scan %s failed: %s\n", name, strerror(status));
    return 1;
}

int nibble(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

bool parseBSSID(const char *text, uint8_t (&bssid)[6]) {
    if (strlen(text) != 17) return false;
    for (unsigned i = 0; i < sizeof(bssid); ++i) {
        const int high = nibble(text[3 * i]);
        const int low = nibble(text[3 * i + 1]);
        if (high < 0 || low < 0 || (i < 5 && text[3 * i + 2] != ':')) return false;
        bssid[i] = uint8_t(high * 16 + low);
    }
    return true;
}

kern_return_t scanNetworks(mach_port_t connection, WLAN::ScanToken &token, uint32_t &count) {
    WLAN::ScanRequest request{};
    request.passive = 1;
    auto result = radioCall(connection, WLAN::StartScan, &request, sizeof(request), &token, sizeof(token));
    if (result) return result;
    if (!token.generation) return KERN_INVALID_ARGUMENT;
    for (unsigned i = 0; i < MaxScanPolls; ++i) {
        WLAN::ScanStatus status{};
        result = radioCall(connection, WLAN::GetScanStatus, &token, sizeof(token), &status, sizeof(status));
        if (result) return result;
        switch (status.state) {
        case WLAN::ScanState::Complete:
            if (status.count > WLAN::ScanResultLimit) return KERN_INVALID_ARGUMENT;
            count = status.count;
            return KERN_SUCCESS;
        case WLAN::ScanState::Failed: return kIOReturnIOError;
        case WLAN::ScanState::Starting:
        case WLAN::ScanState::Running: break;
        default: return KERN_INVALID_ARGUMENT;
        }
        usleep(PollInterval);
    }
    return kIOReturnTimeout;
}

kern_return_t readBSS(mach_port_t connection, const WLAN::ScanIndex &index, WLAN::ScanResult &entry) {
    auto result = radioCall(connection, WLAN::GetScanResult, &index, sizeof(index), &entry, sizeof(entry));
    if (!result && (entry.ssidLength > sizeof(entry.ssid) || entry.ieLength > sizeof(entry.ies)))
        return KERN_INVALID_ARGUMENT;
    return result;
}

bool matchesSSID(const WLAN::ScanResult &entry, const WLAN::ScanRequest &filter) {
    return !filter.ssidLength || (entry.ssidLength == filter.ssidLength &&
           !memcmp(entry.ssid, filter.ssid, filter.ssidLength));
}

kern_return_t listNetworks(mach_port_t connection, const WLAN::ScanRequest &filter) {
    WLAN::ScanToken token{};
    uint32_t count = 0, shown = 0;
    auto result = scanNetworks(connection, token, count);
    if (result) return result;
    for (uint32_t i = 0; i < count; ++i) {
        WLAN::ScanResult entry{};
        result = readBSS(connection, {token.generation, i, 0}, entry);
        if (result) return result;
        if (!matchesSSID(entry, filter)) continue;
        ++shown;
        writeBSSID(entry.bssid);
        printf(" %u MHz %d dBm %s ", unsigned(entry.frequency), int(entry.rssi),
               (entry.capability & PrivacyCapability) ? "protected" : "open");
        writeSSID(entry.ssid, entry.ssidLength);
        putchar('\n');
    }
    if (!shown) puts("no networks found");
    return KERN_SUCCESS;
}

kern_return_t readLink(mach_port_t connection, WLAN::LinkStatus &status) {
    auto result = radioCall(connection, WLAN::GetLinkStatus, nullptr, 0, &status, sizeof(status));
    if (!result && (status.ssidLength > sizeof(status.ssid) || status.state > WLAN::LinkState::Securing))
        return KERN_INVALID_ARGUMENT;
    return result;
}

void writeLink(const WLAN::LinkStatus &status) {
    switch (status.state) {
    case WLAN::LinkState::Disconnected: puts("disconnected"); return;
    case WLAN::LinkState::Joining: fputs("joining ", stdout); break;
    case WLAN::LinkState::Securing: fputs("securing ", stdout); break;
    case WLAN::LinkState::Associated: fputs("associated ", stdout); break;
    case WLAN::LinkState::Failed: puts("association failed"); return;
    }
    writeBSSID(status.bssid);
    printf(" %u MHz ", unsigned(status.frequency));
    writeSSID(status.ssid, status.ssidLength);
    putchar('\n');
}

void clearSecret(void *data, size_t bytes) {
    auto *destination = static_cast<volatile uint8_t *>(data);
    while (bytes--) *destination++ = 0;
}

int readPMK(uint8_t (&pmk)[32]) {
    struct termios original{};
    const bool terminal = isatty(STDIN_FILENO);
    if (terminal) {
        if (tcgetattr(STDIN_FILENO, &original) < 0) return errno;
        auto input = original;
        input.c_lflag &= ~(ECHO | ICANON);
        input.c_cc[VMIN] = 1;
        input.c_cc[VTIME] = 0;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &input) < 0) return errno;
    }
    // The host waits for this marker before writing exactly 64 hex bytes.
    puts("NATIVE_JOIN_PMK_READY");
    fflush(stdout);
    char text[64]{};
    size_t count = 0;
    int status = 0;
    while (count < sizeof(text)) {
        const auto bytes = read(STDIN_FILENO, text + count, sizeof(text) - count);
        if (bytes < 0) {
            if (errno == EINTR) continue;
            status = errno;
            break;
        }
        if (!bytes) { status = EINVAL; break; }
        count += size_t(bytes);
    }
    if (terminal && tcsetattr(STDIN_FILENO, TCSANOW, &original) < 0 && !status) status = errno;
    for (unsigned i = 0; !status && i < sizeof(pmk); ++i) {
        const int high = nibble(text[2 * i]), low = nibble(text[2 * i + 1]);
        if (high < 0 || low < 0) status = EINVAL;
        else pmk[i] = uint8_t(high * 16 + low);
    }
    clearSecret(text, sizeof(text));
    if (status) clearSecret(pmk, sizeof(pmk));
    return status;
}

int nativeJoin(mach_port_t connection, const char *ssid) {
    setbuf(stdout, nullptr);
    struct Secrets {
        uint8_t pmk[32]{}, request[NativeAssociateBytes]{};
        ~Secrets() { clearSecret(pmk, sizeof(pmk)); clearSecret(request, sizeof(request)); }
    } secret;
    if (const auto status = readPMK(secret.pmk)) {
        fprintf(stderr, "native-join stdin requires exactly 64 hex PMK bytes; errno=%d\n", status);
        return status;
    }
    char name[IFNAMSIZ]{};
    if (!nativeInterfaceName(name)) return ENODEV;
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return errno;
    struct Socket { int fd; ~Socket() { close(fd); } } socket{fd};
    WLAN::ScanResult selected{};
    const int scanStatus = requestNativeScan(fd, name, ssid, &selected);
    printf("native-join scan errno=%d\n", scanStatus);
    if (scanStatus) return scanStatus;
    if (!(selected.capability & PrivacyCapability)) return EOPNOTSUPP;
    fputs("native-join selected ", stdout);
    writeBSSID(selected.bssid);
    printf(" frequency=%u ", unsigned(selected.frequency));
    writeSSID(selected.ssid, selected.ssidLength);
    putchar('\n');
    // Mirror the audited 22H374 SET 20 inline-PMK (cipher 6) representation.
    WLAN::write32(secret.request, 1);
    WLAN::write16(secret.request + 4, 2);
    WLAN::write32(secret.request + 12, 8);
    WLAN::write32(secret.request + 16, selected.ssidLength);
    memcpy(secret.request + 20, selected.ssid, selected.ssidLength);
    memcpy(secret.request + 52, selected.bssid, sizeof(selected.bssid));
    WLAN::write32(secret.request + 0x40, sizeof(secret.pmk));
    WLAN::write32(secret.request + 0x44, 6);
    memcpy(secret.request + 0x4c, secret.pmk, sizeof(secret.pmk));
    uint32_t length = sizeof(secret.request);
    const int setStatus = apple80211(fd, name, AppleSet, NativeAssociate, secret.request, length);
    clearSecret(secret.pmk, sizeof(secret.pmk));
    clearSecret(secret.request, sizeof(secret.request));
    printf("native-join SET20 errno=%d\n", setStatus);
    if (setStatus) return setStatus;
    int32_t previousAssociation = -1;
    uint32_t previousLink = UINT32_MAX;
    for (unsigned i = 0; i < MaxJoinPolls; ++i) {
        uint32_t result[2]{};
        length = sizeof(result);
        int32_t value = 0;
        const int getStatus = apple80211(fd, name, AppleGet, NativeAssociateResult, result, length, &value);
        WLAN::LinkStatus link{};
        const auto linkResult = readLink(connection, link);
        if (getStatus || linkResult || value != previousAssociation || uint32_t(link.state) != previousLink || i % 10 == 0) {
            printf("native-join poll=%u GET21 errno=%d value=%d link-result=0x%x link-state=%u\n",
                i, getStatus, value, linkResult, unsigned(link.state));
            if (!linkResult) writeLink(link);
        }
        if (getStatus && getStatus != EBUSY) return getStatus;
        if (!getStatus && (length != sizeof(result) || result[0] != 1 || value < 0 || value > 2 ||
            result[1] != uint32_t(value)))
            return EPROTO;
        if (linkResult && linkResult != kIOReturnBusy) return EIO;
        if (!getStatus && !linkResult && value == 1 && link.state == WLAN::LinkState::Associated &&
            !memcmp(link.bssid, selected.bssid, sizeof(selected.bssid))) return 0;
        if ((!getStatus && value == 2) || (!linkResult && link.state == WLAN::LinkState::Failed)) return EIO;
        if (!getStatus) previousAssociation = value;
        if (!linkResult) previousLink = uint32_t(link.state);
        usleep(PollInterval);
    }
    return ETIMEDOUT;
}

kern_return_t joinNetwork(mach_port_t connection, const WLAN::ScanRequest &filter, const uint8_t *bssid) {
    WLAN::ScanToken token{};
    uint32_t count = 0;
    auto result = scanNetworks(connection, token, count);
    if (result) return result;

    uint32_t selected = count;
    WLAN::ScanResult best{};
    for (uint32_t i = 0; i < count; ++i) {
        WLAN::ScanResult entry{};
        result = readBSS(connection, {token.generation, i, 0}, entry);
        if (result) return result;
        if (!matchesSSID(entry, filter) || (bssid && memcmp(entry.bssid, bssid, sizeof(entry.bssid)))) continue;
        if (selected == count || entry.rssi > best.rssi) {
            selected = i;
            best = entry;
        }
    }
    if (selected == count) {
        fputs("requested network did not answer the scan\n", stderr);
        return kIOReturnNotFound;
    }
    if (best.capability & PrivacyCapability) {
        fputs("joining protected networks is unsupported\n", stderr);
        return kIOReturnUnsupported;
    }

    WLAN::ScanIndex index{token.generation, selected, 0};
    result = radioCall(connection, WLAN::JoinNetwork, &index, sizeof(index));
    if (result) return result;
    for (unsigned i = 0; i < MaxJoinPolls; ++i) {
        WLAN::LinkStatus status{};
        result = readLink(connection, status);
        if (result != kIOReturnBusy) {
            if (result) return result;
            if (status.state == WLAN::LinkState::Associated && !memcmp(status.bssid, best.bssid, sizeof(best.bssid))) {
                writeLink(status);
                return KERN_SUCCESS;
            }
            if (status.state == WLAN::LinkState::Failed || status.state == WLAN::LinkState::Disconnected)
                return kIOReturnIOError;
        }
        usleep(PollInterval);
    }
    return kIOReturnTimeout;
}
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1],"--schema")) {
        puts("protocol=1; info: version,CE-count,DMA-bits,MMIO-base,MMIO-size,missing-mask; status: state,resources,generation,last-result,missing-mask,native-interface; power <0|1>: privileged transport request");
        puts("scan [SSID], native-scan (passive Apple80211 scan), join SSID [BSSID] (open networks), link, leave");
        puts("native-join SSID: passive native scan, WPA2/CCMP SET20, GET21/link polling; wait for NATIVE_JOIN_PMK_READY then send 64 hex PMK bytes on stdin (terminal echo disabled)");
        puts("diagnostics: read Wi-Fi and modem bring-up properties from IORegistry");
        puts("boot-args: read the running kernel's boot arguments");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "boot-args")) {
        char arguments[1024];
        size_t bytes = sizeof(arguments);
        if (sysctlbyname("kern.bootargs", arguments, &bytes, nullptr, 0) < 0) {
            perror("kern.bootargs");
            return 1;
        }
        if (!bytes || bytes > sizeof(arguments) || arguments[bytes - 1] != '\0') {
            fputs("invalid kern.bootargs string\n", stderr);
            return 1;
        }
        return puts(arguments) < 0 ? 1 : 0;
    }
    if (argc == 2 && !strcmp(argv[1], "diagnostics")) return diagnostics() ? 0 : 1;
    if (argc == 2 && !strcmp(argv[1], "native-scan")) return nativeScan();
    const bool info = argc == 2 && !strcmp(argv[1],"info");
    const bool status = argc == 2 && !strcmp(argv[1],"status");
    const bool power = argc == 3 && !strcmp(argv[1],"power") && (!strcmp(argv[2],"0") || !strcmp(argv[2],"1"));
    const bool scan = (argc == 2 || argc == 3) && !strcmp(argv[1], "scan");
    const bool join = (argc == 3 || argc == 4) && !strcmp(argv[1], "join");
    const bool native = argc == 3 && !strcmp(argv[1], "native-join");
    const bool link = argc == 2 && !strcmp(argv[1], "link");
    const bool leave = argc == 2 && !strcmp(argv[1], "leave");
    if (!info && !status && !power && !scan && !join && !native && !link && !leave) {
        fputs("usage: wifictl info | status | diagnostics | boot-args | power <0|1> | scan [SSID] | native-scan | native-join SSID (64-hex PMK on stdin) | join SSID [BSSID] | link | leave | --schema\n", stderr);
        return 2;
    }
    WLAN::ScanRequest filter{};
    if ((scan || join || native) && argc >= 3) {
        const size_t length = strlen(argv[2]);
        if (!length || length > sizeof(filter.ssid)) {
            fputs("SSID must contain 1–32 bytes\n", stderr);
            return 2;
        }
        filter.ssidLength = uint8_t(length);
        memcpy(filter.ssid, argv[2], length);
    }
    uint8_t bssid[6]{};
    if (join && argc == 4 && !parseBSSID(argv[3], bssid)) {
        fputs("BSSID must be six colon-separated hexadecimal octets\n", stderr);
        return 2;
    }
    if (status) diagnostics();
    mach_port_t iterator = MACH_PORT_NULL;
    kern_return_t result = services("QcomWLAN", iterator);
    if (result) { fprintf(stderr,"matching failed: 0x%x\n",result); return 1; }
    // Choose before opening; zero or multiple services must never mutate a
    // device selected merely by IORegistry enumeration order.
    mach_port_t selected = MACH_PORT_NULL; unsigned found = 0;
    for (mach_port_t service; (service = IOIteratorNext(iterator));) {
        ++found;
        if (!selected) selected = service; else IOObjectRelease(service);
    }
    IOObjectRelease(iterator);
    if (found != 1) {
        if (selected) IOObjectRelease(selected);
        fprintf(stderr,"expected one QcomWLAN transport, found %u\n",found); return 1;
    }
    mach_port_t connection = MACH_PORT_NULL;
    result = IOServiceOpen(selected,mach_task_self(),WLAN::DiagnosticClient,&connection);
    IOObjectRelease(selected);
    if (result) { fprintf(stderr,"open failed (administrator required): 0x%x\n",result); return 1; }
    uint64_t values[WLAN::InfoScalars] = {}; uint32_t count = WLAN::InfoScalars;
    result = IOConnectCallScalarMethod(connection,WLAN::GetInfo,nullptr,0,values,&count);
    if (!result && (count != WLAN::InfoScalars || values[0] != WLAN::ProtocolVersion)) result = KERN_INVALID_ARGUMENT;
    if (!result && info) printf("protocol=%llu chipset=WCN3990 bus=SNOC CE=%llu DMA=%llu MMIO=0x%llx/0x%llx missing=0x%llx\n",
        values[0],values[1],values[2],values[3],values[4],values[5]);
    if (!result && status) {
        count = WLAN::StatusScalars;
        result = IOConnectCallScalarMethod(connection,WLAN::GetStatus,nullptr,0,values,&count);
        if (!result && (count != WLAN::StatusScalars || values[0] > uint32_t(WLAN::State::Fault))) result = KERN_INVALID_ARGUMENT;
        if (!result) printf("state=%s resources=0x%llx generation=%llu result=%llu missing=0x%llx native-interface=%llu\n",
            WLAN::stateName(WLAN::State(values[0])),values[1],values[2],values[3],values[4],values[5]);
    }
    if (!result && power) {
        uint64_t input = uint64_t(argv[2][0] - '0'); count = 0;
        result = IOConnectCallScalarMethod(connection,WLAN::SetPower,&input,1,nullptr,&count);
        if (!result && count) result = KERN_INVALID_ARGUMENT;
        if (!result) puts("transport power request completed");
    }
    if (!result && scan) result = listNetworks(connection, filter);
    if (!result && join) result = joinNetwork(connection, filter, argc == 4 ? bssid : nullptr);
    if (!result && native) {
        const int error = nativeJoin(connection, argv[2]);
        if (error) fprintf(stderr, "native-join failed errno=%d (%s)\n", error, strerror(error));
        IOServiceClose(connection);
        return error ? 1 : 0;
    }
    if (!result && link) {
        WLAN::LinkStatus linkStatus{};
        result = readLink(connection, linkStatus);
        if (!result) writeLink(linkStatus);
    }
    if (!result && leave) {
        result = radioCall(connection, WLAN::LeaveNetwork);
        if (!result) puts("disconnect requested");
    }
    IOServiceClose(connection);
    if (result) { fprintf(stderr,"%s failed: 0x%x\n",argv[1],result); return 1; }
    return 0;
}
