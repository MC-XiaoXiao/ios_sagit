// SPDX-License-Identifier: BSD-2-Clause
#include <IOKitUser.h>
#include <IOKit/IOReturn.h>
#include <WLANProtocol.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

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
        "WLANChipID", "WLANBoardID", "WLANMSAReadyIndication", "WLANFirmwareReadyIndication",
        "WLANBDFTotalBytes", "WLANBDFSegment", "WLANBDFSegmentBytes", "WLANBDFFinalSegment",
        "WLANBDFAcceptedSegments", "WLANBDFResponseError", "WLANMSAReadyBeforeBDF",
        "WLANMapperStatus", "WLANMapperFailureStage", "WLANMapperFailureStatus",
        "WLANMapperFailureRegister", "WLANMapperFailureExpected", "WLANMapperFailureObserved",
        "WLANRadioBootStage", "WLANRadioFailureStage", "WLANRadioError", "WLANWMIServiceReady",
        "WLANWMIReady", "WLANWMIReadyStatus", "WLANWMIReadyAddressValid", "WLANStationAddressSource",
        "WLANHTCCreditLimit", "WLANHTCCreditSize", "WLANHTCControlCreditsReturned", "WLANRadioFailureTimeMS",
        "WLANWMITxCommand", "WLANWMITxBytes", "WLANWMITxCreditsNeeded", "WLANWMITxCreditsAvailable", "WLANWMITxInFlight",
        "WLANWMIRegDomain", "WLANWMIRegDomainExt",
        "WLANWMIHwMinTxPower", "WLANWMIHwMaxTxPower", "WLANWMIScanState", "WLANWMIScanID",
        "WLANWMIScanEvents", "WLANWMIScanReason", "WLANWMIScanBeaconCount",
        "WLANWMIScanProbeResponseCount", "WLANWMIScanBSSCount"};
    const char *const baseband[] = {"BasebandState", "BasebandHardwareReady", "BasebandBootStep",
        "BasebandBootResult", "BasebandBootFailure", "BasebandBootCleanupResult",
        "BasebandRuntimeResult", "BasebandRuntimeFailure", "BasebandCrashReason", "BasebandCrashReasonResult",
        "BasebandCrashReasonBytes", "BasebandCrashReasonSource", "BasebandCrashReasonGlobalIOReturn",
        "BasebandCrashReasonIOReturn", "BasebandCrashReasonStage",
        "BasebandCrashReasonLookupStage", "BasebandSupplementalCrashResult", "BasebandSupplementalCrashItem",
        "BasebandSupplementalCrashText", "BasebandMissingRequirements",
        "BasebandFailedClockOperation", "BasebandFailedClockID", "BasebandFailedClockStatus",
        "BasebandFailedAXIStep", "BasebandFailedAXIPort", "BasebandFailedAXIResult",
        "BasebandSignalStep", "BasebandFailedSMEMItem", "BasebandFailedSMEMStatus",
        "BasebandReadyReason", "BasebandReadyElapsedMS", "BasebandSMP2PStage", "BasebandSMP2PResult",
        "BasebandSMP2PState", "BasebandGLINKStage", "BasebandGLINKResult", "BasebandWatchdogSeen",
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
        "BasebandRMTFSCommand", "BasebandRMTFSError"};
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
        if (result) return result;
        if (status.state == WLAN::LinkState::Associated && !memcmp(status.bssid, best.bssid, sizeof(best.bssid))) {
            writeLink(status);
            return KERN_SUCCESS;
        }
        if (status.state == WLAN::LinkState::Failed || status.state == WLAN::LinkState::Disconnected)
            return kIOReturnIOError;
        usleep(PollInterval);
    }
    return kIOReturnTimeout;
}
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1],"--schema")) {
        puts("protocol=1; info: version,CE-count,DMA-bits,MMIO-base,MMIO-size,missing-mask; status: state,resources,generation,last-result,missing-mask,native-interface; power <0|1>: privileged transport request");
        puts("scan [SSID], join SSID [BSSID] (open networks), link, leave");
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
    const bool info = argc == 2 && !strcmp(argv[1],"info");
    const bool status = argc == 2 && !strcmp(argv[1],"status");
    const bool power = argc == 3 && !strcmp(argv[1],"power") && (!strcmp(argv[2],"0") || !strcmp(argv[2],"1"));
    const bool scan = (argc == 2 || argc == 3) && !strcmp(argv[1], "scan");
    const bool join = (argc == 3 || argc == 4) && !strcmp(argv[1], "join");
    const bool link = argc == 2 && !strcmp(argv[1], "link");
    const bool leave = argc == 2 && !strcmp(argv[1], "leave");
    if (!info && !status && !power && !scan && !join && !link && !leave) {
        fputs("usage: wifictl info | status | diagnostics | boot-args | power <0|1> | scan [SSID] | join SSID [BSSID] | link | leave | --schema\n", stderr);
        return 2;
    }
    WLAN::ScanRequest filter{};
    if ((scan || join) && argc >= 3) {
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
