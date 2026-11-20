// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <IOKit/graphics/IOGPU.h>
#include <GPUNativeProtocol.h>
#include <GPUNativeTiming.h>
#include <GPUJobActivity.h>
#include <GPUSurfaceProtocol.h>
#include <GPUNativeMemory.h>
#include <GPUSurfaceAccess.h>
#include <GPUNativeDependencies.h>
#include <GPUIndirectDispatch.h>
#include "QcomGPUBuffer.h"
class QcomGPU;
class QcomGPUAddressSpace;
class IOFence;
class OSArray;
constexpr UInt32 QcomGPUEventChannels=GPU::MaxClients*GPU::MaxQueues;
static_assert(QcomGPUEventChannels<=64,"event channel allocation mask capacity");
struct QcomGPUSurfaceWaitLog {
    OSArray *records=nullptr;
    unsigned count=0;
    void append(const char *,...);
};
class QcomGPUMemoryMap : public IOGPUMemoryMap {
    OSDeclareDefaultStructors(QcomGPUMemoryMap);
    QcomGPUBuffer *fBuffer = nullptr;
protected:
    void nativeSlot15() APPLE_KEXT_OVERRIDE;
    UInt64 address() APPLE_KEXT_OVERRIDE;
    UInt64 gpuAddress() APPLE_KEXT_OVERRIDE;
    UInt64 length() APPLE_KEXT_OVERRIDE;
    UInt64 mappedLength() APPLE_KEXT_OVERRIDE;
    bool updateGPUPageTable() APPLE_KEXT_OVERRIDE;
    void nativeSlot27() APPLE_KEXT_OVERRIDE;
public:
    bool initWithBuffer(QcomGPUBuffer *);
    void free() APPLE_KEXT_OVERRIDE;
    QcomGPUBuffer *buffer() const { return fBuffer; }
};
class QcomGPUResource : public IOGPUResource {
    OSDeclareDefaultStructors(QcomGPUResource);
    QcomGPU *fGPU = nullptr;
    IOGPUDevice *fOwner = nullptr; // namespace identity; no ownership cycle
    UInt64 fCharge = 0;
    IOVirtualAddress fClientAddress = 0;
    bool fNativeInitialized = false;
    bool fDiagnosticCompositor = false; // attribution only, never resource authority
    UInt32 fType = 0;
    IOSurface *fSurface = nullptr;
    GPU::Surface::Info fSurfaceInfo{};
    QcomGPUBuffer *fSurfaceView = nullptr;
protected:
    UInt64 mappingOptions(const void *, UInt64) APPLE_KEXT_OVERRIDE;
    bool map(UInt64, UInt32) APPLE_KEXT_OVERRIDE;
    bool mapAtAddressLength(UInt64, UInt64, UInt64) APPLE_KEXT_OVERRIDE;
    void nativeSlot27() APPLE_KEXT_OVERRIDE;
    UInt64 nativeSlot28() APPLE_KEXT_OVERRIDE;
public:
    bool initWithGPU(IOGPU *, IOGPUDevice *, UInt32) APPLE_KEXT_OVERRIDE;
    bool initialize(IOGPUDevice *, const void *, UInt64) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;
    bool ownedBy(IOGPUDevice *owner) const { return fOwner == owner; }
    UInt64 chargedBytes() const { return fCharge; }
    QcomGPUBuffer *buffer() const;
    QcomGPUBuffer *purgeableStorage() const;
    const GPU::Surface::Info *surfaceInfo() const { return fSurface ? &fSurfaceInfo : nullptr; }
    IOSurface *surface() const { return fSurface; } // borrowed while resource retained
    void markSurfaceWritten();
    IOVirtualAddress cpuAddress() const { return fClientAddress ? fClientAddress : nativeClientMap ? nativeClientMap->getVirtualAddress() : 0; }
};
class QcomGPUScheduler : public IOGPUScheduler {
    OSDeclareDefaultStructors(QcomGPUScheduler);
};
class QcomGPUWorkQueue : public IOGPUWorkQueue {
    OSDeclareDefaultStructors(QcomGPUWorkQueue);
public:
    void submit(IOGPUCommandDescriptor *) APPLE_KEXT_OVERRIDE;
    void restart() APPLE_KEXT_OVERRIDE;
};
class QcomGPUNativeSubmission;
class QcomGPUCommandQueue : public IOGPUCommandQueue {
    OSDeclareDefaultStructors(QcomGPUCommandQueue);
    QcomGPU *fGPU = nullptr;
    IOGPUDevice *fOwner = nullptr;
    IOReturn fResult = kIOReturnNotReady;
    UInt64 fLastToken = 0;
    UInt64 fRetiredToken = 0;
    GPU::Native::Dependencies::Identity fIdentity;
    GPU::Native::Dependencies::Statistics fDependencyStatistics;
    GPU::Native::Timing::History fTimingHistory;
    GPU::IndirectDispatch::Results fIndirectResults;
    UInt32 fPending = 0;
    UInt32 fPriority = 0;
    bool fNativeInitialized = false,fFaulted=false;
    QcomGPUWorkQueue *fWorkQueue = nullptr;
    UInt32 fEventChannel = UINT32_MAX;
    QcomGPUNativeSubmission *fScheduledSubmission = nullptr;
    QcomGPUAddressSpace *fRetiredAddressSpace = nullptr;
protected:
    void nativeSlot22() APPLE_KEXT_OVERRIDE; // native effective-priority change, no arguments
    void submitCommandBuffer(const void *) APPLE_KEXT_OVERRIDE;
public:
    bool initWithGPU(IOGPU *, IOGPUDevice *, const void *) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;
    QcomGPUAddressSpace *takeRetiredAddressSpace() {auto *space=fRetiredAddressSpace;fRetiredAddressSpace=nullptr;return space;}
    void cacheRetiredAddressSpace(QcomGPUAddressSpace *);
    QcomGPUWorkQueue *workQueue() const {return fWorkQueue;}
    UInt32 eventChannel() const {return fEventChannel;}
    QcomGPUNativeSubmission *takeScheduledSubmission() {auto *result=fScheduledSubmission;fScheduledSubmission=nullptr;return result;}
    IOReturn result() const { return fResult; }
    bool reserveTokens(const GPU::Native::SubmitArgs &);
    bool bindIdentity(IOGPUDevice *owner,const GPU::Native::QueueData &identity) {
        return owner==fOwner && !fPending && !fLastToken && fIdentity.bind(identity);
    }
    bool matchesIdentity(IOGPUDevice *owner,const GPU::Native::Dependencies::Reference &r) const {
        return owner==fOwner && !fFaulted && fIdentity.matches(r);
    }
    __attribute__((noinline)) void recordTiming(const GPU::Native::Timing::Sample &s) {fTimingHistory.append(s);}
    bool copyTiming(UInt64 token,GPU::Native::Timing::Sample &out) const {return !fFaulted && fTimingHistory.copy(token,out);}
    void recordIndirectResult(UInt64 token,bool invalid) {fIndirectResults.append(token,invalid);}
    bool copyIndirectResult(UInt64 token,GPU::IndirectDispatch::RetiredResult &out) const {return fIndirectResults.copy(token,out);}
    UInt64 retiredToken() const {return fRetiredToken;}
    void retireToken(UInt64 token) {if(token>fRetiredToken)fRetiredToken=token;}
    const GPU::Native::Dependencies::Statistics &dependencyStatistics() const {return fDependencyStatistics;}
    void recordDependencyBarrier(bool gpuWait) {
        if(fDependencyStatistics.barriers!=UINT64_MAX)++fDependencyStatistics.barriers;
        if(gpuWait && fDependencyStatistics.gpuWaits!=UINT64_MAX)++fDependencyStatistics.gpuWaits;
    }
    void fail() {fFaulted=true;}
    UInt32 pending() const { return fPending; }
    UInt32 priority() const { return __atomic_load_n(&fPriority,__ATOMIC_ACQUIRE); }
    void beginSubmission() { ++fPending; }
    void endSubmission() { if (fPending) --fPending; }
    IOGPUEventFence *copyCurrentFence();
    bool eventStateValid() const;
    void addNativeEvent(IOGPUEventMachine *events) { events->nativeAddEvent(fEventChannel,&nativeCurrentEvents,false); }
    void clearNativeEvents() { nativeCurrentEvents.clear();nativePriorEvents.clear(); }
};
class QcomGPUNativeSubmission : public IOGPUCommandDescriptor {
    OSDeclareDefaultStructors(QcomGPUNativeSubmission);
public:
    bool initSubmission(QcomGPU *, QcomGPUCommandQueue *);
    IOReturn prepare(UInt32) APPLE_KEXT_OVERRIDE;
    void cancel() APPLE_KEXT_OVERRIDE;
    void setCompletionEvent();
    bool done = false;
    IOReturn result = kIOReturnNotReady;
    QcomGPUCommandQueue *queue = nullptr;
    IOGPUDevice *device = nullptr;
    IOGPUEventFence *fence = nullptr;
    UInt32 stamp = 0;
    bool armed = false;
    bool compositor = false;
    UInt32 commandKinds=0;
    UInt64 endToken=0;
    GPU::Native::Timing::Sample timing;
    // The retained ticket outlives synchronous Family completion callbacks.
    // Keep the optional retirement record off the shared kernel stack.
    GPU::JobActivity::Record jobActivity{};
    QcomGPUNativeSubmission *dependencies[GPU::Native::Dependencies::MaxSources]{};
    UInt32 dependencyCount=0;
    bool dependencyBarrier=false;
    void releaseDependencies();
    GPU::Native::ResponsibleTaskInfo responsibleTasks{};
    IOGPUResource *resources[GPU::Native::Memory::ResourcesPerJob] = {};
    UInt32 resourceCount = 0;
    GPU::Native::Memory::ResourceMask surfaceWrites{};
    IOFence *surfaceFences[GPU::Native::Memory::ResourcesPerJob] = {};
    UInt32 surfaceFenceCount=0;
    GPU::Native::Memory::ResourceMask surfaceInitiallyReady{};
    bool surfaceFencesFinished=false;
    IOReturn prepareSurfaceFences(UInt32 accelerator,UInt32 &deferred);
    GPU::Native::SurfaceAccessObservation surfaceAccess() const;
    bool finishSurfaceFences(IOReturn status);
    void logSurfaceFenceWait(unsigned jobOffset,QcomGPUSurfaceWaitLog &) const;
    void free() APPLE_KEXT_OVERRIDE;
};
