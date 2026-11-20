// SPDX-License-Identifier: BSD-2-Clause
#include "QcomWLANUserClient.h"
#include "QcomWLAN.h"
#include <WLANProtocol.h>
#include <libkern/libkern.h>
#define super IOUserClient
OSDefineMetaClassAndStructors(QcomWLANUserClient, super);

namespace {
struct NoPayload {};
template <typename T> constexpr size_t payloadSize = sizeof(T);
template <> constexpr size_t payloadSize<NoPayload> = 0;

bool validInput(const NoPayload &) { return true; }
bool validInput(const WLAN::ScanRequest &request) {
    return request.channelCount <= WLAN::ScanChannelLimit && request.ssidLength <= WLAN::SSIDLimit &&
        request.passive <= 1 && !request.reserved;
}
bool validInput(const WLAN::ScanToken &token) { return token.generation != 0; }
bool validInput(const WLAN::ScanIndex &index) {
    return index.generation && index.index < WLAN::ScanResultLimit && !index.reserved;
}

template <typename Input, typename Output>
IOReturn radioMethod(QcomWLAN &controller, UInt32 selector, IOExternalMethodArguments &arguments) {
    constexpr auto inputSize = payloadSize<Input>;
    constexpr auto outputSize = payloadSize<Output>;
    if (arguments.scalarInputCount || arguments.scalarOutputCount ||
        arguments.structureInputSize != inputSize || arguments.structureOutputSize != outputSize ||
        (inputSize && !arguments.structureInput) || (outputSize && !arguments.structureOutput))
        return kIOReturnBadArgument;

    Input input{};
    Output output{};
    if constexpr (inputSize) memcpy(&input, arguments.structureInput, inputSize);
    if (!validInput(input)) return kIOReturnBadArgument;
    auto result = controller.radioRequest(selector, inputSize ? &input : nullptr, outputSize ? &output : nullptr);
    if constexpr (outputSize) {
        if (result == kIOReturnSuccess) memcpy(arguments.structureOutput, &output, outputSize);
    }
    return result;
}
}

bool QcomWLANUserClient::initWithTask(task_t task, void *token, UInt32 type, OSDictionary *properties) {
    if (type != WLAN::DiagnosticClient || clientHasPrivilege(task,kIOClientPrivilegeAdministrator) != kIOReturnSuccess)
        return false;
    return super::initWithTask(task,token,type,properties);
}
bool QcomWLANUserClient::start(IOService *provider) {
    auto *controller = OSDynamicCast(QcomWLAN,provider);
    if (!controller || !super::start(provider)) return false;
    // A retained owner survives concurrent service termination; request()
    // serializes admission against stop() and rejects subsequent operations.
    fController = controller; fController->retain(); return true;
}
void QcomWLANUserClient::free() { OSSafeReleaseNULL(fController); super::free(); }
IOReturn QcomWLANUserClient::clientClose() { terminate(); return kIOReturnSuccess; }
IOReturn QcomWLANUserClient::externalMethod(UInt32 selector, IOExternalMethodArguments *a,
    IOExternalMethodDispatch *, OSObject *, void *) {
    if (!a || !fController || isInactive()) return kIOReturnNotAttached;
    if (selector >= WLAN::SelectorCount) return kIOReturnUnsupported;
    if (a->structureInputDescriptor || a->structureOutputDescriptor || a->asyncReferenceCount)
        return kIOReturnBadArgument;
    switch (selector) {
    case WLAN::StartScan: return radioMethod<WLAN::ScanRequest, WLAN::ScanToken>(*fController, selector, *a);
    case WLAN::GetScanStatus: return radioMethod<WLAN::ScanToken, WLAN::ScanStatus>(*fController, selector, *a);
    case WLAN::GetScanResult: return radioMethod<WLAN::ScanIndex, WLAN::ScanResult>(*fController, selector, *a);
    case WLAN::JoinNetwork: return radioMethod<WLAN::ScanIndex, NoPayload>(*fController, selector, *a);
    case WLAN::GetLinkStatus: return radioMethod<NoPayload, WLAN::LinkStatus>(*fController, selector, *a);
    case WLAN::LeaveNetwork: return radioMethod<NoPayload, NoPayload>(*fController, selector, *a);
    default: break;
    }
    if (a->structureInputSize || a->structureOutputSize ||
        (a->scalarInputCount && !a->scalarInput) || (a->scalarOutputCount && !a->scalarOutput) ||
        !WLAN::validCall(selector,a->scalarInputCount,a->scalarOutputCount,
            a->scalarInputCount == 1 ? a->scalarInput[0] : 0)) return kIOReturnBadArgument;
    return fController->request(selector,a->scalarOutput,a->scalarInputCount ? a->scalarInput[0] : 0);
}
