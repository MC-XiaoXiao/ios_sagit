// SPDX-License-Identifier: GPL-2.0-only
#include "BasebandVolatileRMTFS.h"
#include "BasebandVolatileRMTFSShadow.h"
#include <IOBufferAllocation.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/storage/IOMedia.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>

namespace Baseband {
namespace {
constexpr uint64_t MaxVolumeBytes = 16 * 1024 * 1024, MaxImageBytes = 32 * 1024 * 1024;
constexpr size_t SnapshotBytes = 256 * 1024;

bool identity(IOMedia *media, IOService *owner, unsigned part, const RMTFS::MediaPolicy &policy) {
    if (!media || media->isInactive() || media->isWhole() || !media->isFormatted() ||
        media->getBase() != policy.start || media->getSize() != policy.bytes) return false;
    const auto *label = media->getName(gIOServicePlane);
    if (!label || strcmp(label, RMTFS::Partitions[part].label)) return false;
    auto *text = OSDynamicCast(OSString, media->getProperty(kIOMediaUUIDKey));
    uint8_t actual[16];
    if (!text || !RMTFS::uuid(text->getCStringNoCopy(), text->getLength(), actual) || memcmp(actual, policy.uuid, 16))
        return false;

    auto *scheme = media->getProvider();
    auto *whole = scheme && !scheme->isInactive() && scheme->metaCast("IOGUIDPartitionScheme") ?
        OSDynamicCast(IOMedia, scheme->getProvider()) : nullptr;
    auto *driver = whole && whole->isWhole() && !whole->getBase() && !whole->isInactive() ? whole->getProvider() : nullptr;
    auto *block = driver && !driver->isInactive() && driver->metaCast("IOBlockStorageDriver") ? driver->getProvider() : nullptr;
    auto *ufs = block && !block->isInactive() && block->metaCast("QcomUFSBlockDevice") ? block->getProvider() : nullptr;
    auto *lun = block ? OSDynamicCast(OSNumber, block->getProperty("UFS LUN")) : nullptr;
    auto *onub = owner->getProvider(), *unub = ufs ? ufs->getProvider() : nullptr;
    const auto blockBytes = media->getPreferredBlockSize();
    return ufs && !ufs->isInactive() && ufs->metaCast("QcomUFS") && lun && lun->unsigned32BitValue() == policy.lun &&
        onub && unub && onub->getProvider() && onub->getProvider() == unub->getProvider() &&
        blockBytes >= RMTFS::SectorBytes && blockBytes <= RMTFS::TransferBytes && !(blockBytes & (blockBytes - 1)) &&
        !(policy.start % blockBytes) && !(policy.bytes % blockBytes) && range(policy.start, policy.bytes, whole->getSize());
}
}

Result readVolatileRMTFSPolicy(RMTFS::StoragePolicy &out, uint64_t epoch) {
    out = {};
    auto *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (!chosen) return Result::NotReady;
    auto *data = OSDynamicCast(OSData, chosen->getProperty("qcom,rmtfs-storage-policy"));
    auto r = data ? out.decode(data->getBytesNoCopy(), data->getLength()) : Result::NotReady;
    chosen->release();
    if (r == Result::OK && (!epoch || out.epoch != epoch)) { out = {}; r = Result::Invalid; }
    return r;
}

struct VolatileRMTFSStorage::Context {
    IOService *owner;
    NativeAssignment &secure;
    const uint32_t *abort;
    IOMedia *media[RMTFS::PartitionCount]{};
    RMTFS::ShadowVolume volumes[RMTFS::PartitionCount];
    bool opened[RMTFS::PartitionCount]{};
    IOBufferMemoryDescriptor *dma = nullptr;
    bool active = false, pinned = false;

    Context(IOService *o, NativeAssignment &s, const uint32_t *a) : owner(o), secure(s), abort(a) { owner->retain(); }
    ~Context() {
        closeSources();
        for (const auto &volume : volumes) if (volume.data()) {
            bzero(volume.data(), volume.capacity());
            IOFreeData(volume.data(), volume.capacity());
        }
        owner->release();
    }
    void closeSources() {
        for (unsigned i = 0; i < RMTFS::PartitionCount; ++i) {
            if (opened[i]) {
                media[i]->close(owner);
                opened[i] = false;
            }
            OSSafeReleaseNULL(media[i]);
        }
        if (dma) bzero(dma->getBytesNoCopy(), SnapshotBytes);
        OSSafeReleaseNULL(dma);
    }
    bool interrupted() const { return __atomic_load_n(abort, __ATOMIC_ACQUIRE) != 0; }
    Result pin() { pinned = true; return Result::Quarantined; }

    Result match(const RMTFS::StoragePolicy &policy) {
        auto *matching = IOService::serviceMatching(kIOMediaClass);
        if (!matching) return Result::NoMemory;
        auto *all = IOService::getMatchingServices(matching);
        matching->release();
        if (!all) return Result::NotReady;
        Result r = Result::OK;
        while (r == Result::OK) {
            auto *entry = all->getNextObject();
            if (!entry) break;
            auto *candidate = OSDynamicCast(IOMedia, entry);
            if (!candidate) continue;
            for (unsigned i = 0; i < RMTFS::PartitionCount; ++i) {
                if (!identity(candidate, owner, i, policy.media[i])) continue;
                if (media[i]) { r = Result::Busy; break; }
                media[i] = candidate;
                candidate->retain();
            }
        }
        all->release();
        if (r != Result::OK) return r;

        constexpr auto access = kIOStorageAccessReader | kIOStorageAccessExclusiveLock;
        for (unsigned i = 0; i < RMTFS::PartitionCount; ++i) {
            auto *source = media[i];
            if (!source) return Result::NotReady;
            if (!source->open(owner, 0, access)) return Result::Busy;
            opened[i] = true;
            if (!identity(source, owner, i, policy.media[i])) return Result::Stale;
        }
        return Result::OK;
    }
    Result snapshot(unsigned part, const RMTFS::MediaPolicy &policy) {
        auto *image = static_cast<uint8_t *>(IOMallocData(policy.bytes));
        if (!image) return Result::NoMemory;
        volumes[part].bind(image, policy.bytes);
        for (uint64_t offset = 0; offset < policy.bytes;) {
            if (interrupted()) return Result::NotReady;
            const auto remaining = policy.bytes - offset;
            const auto bytes = remaining < SnapshotBytes ? remaining : SnapshotBytes;
            dma->setLength(bytes);
            if (dma->getLength() != bytes) return Result::IO;
            if (dma->prepare(kIODirectionIn) != kIOReturnSuccess) return Result::NoMemory;
            uint64_t actual = 0;
            const auto r = media[part]->read(owner, offset, dma, nullptr, &actual);
            if (r == kIOReturnNotResponding || r == kIOReturnTimeout || r == kIOReturnOffline || actual > bytes)
                return pin();
            if (dma->complete(kIODirectionIn) != kIOReturnSuccess) return pin();
            if (r != kIOReturnSuccess || actual != bytes) return Result::IO;
            memcpy(image + offset, dma->getBytesNoCopy(), bytes);
            offset += bytes;
        }
        return identity(media[part], owner, part, policy) ? Result::OK : Result::Stale;
    }
};

VolatileRMTFSStorage::~VolatileRMTFSStorage() { close(); }

Result VolatileRMTFSStorage::bind(IOService *owner, const RMTFS::StoragePolicy &policy,
                                 NativeAssignment &secure, const uint32_t *abort) {
    if (context || !owner || !owner->metaCast("QcomBaseband") || !abort || !policy.valid()) return Result::Invalid;
    if (!owner->getProvider() || !owner->getProvider()->getProperty("qcom,wlan-only")) return Result::Unsupported;
    uint64_t total = 0;
    for (const auto &part : policy.media) {
        if (part.access != RMTFS::Readable || part.bytes > MaxVolumeBytes || part.bytes > MaxImageBytes - total)
            return Result::Invalid;
        total += part.bytes;
    }
    context = new Context(owner, secure, abort);
    if (!context) return Result::NoMemory;
    auto &c = *context;
    auto r = c.match(policy);
    if (r == Result::OK) {
        c.dma = IOKitMemory::allocateBuffer(IOKitMemory::bufferOptions(true), SnapshotBytes, RMTFS::TransferBytes);
        if (!c.dma) r = Result::NoMemory;
        else c.dma->setDirection(kIODirectionIn);
    }
    for (unsigned i = 0; r == Result::OK && i < RMTFS::PartitionCount; ++i) r = c.snapshot(i, policy.media[i]);
    if (r != Result::OK) { close(); return r; }
    c.closeSources();
    c.active = true;
    return Result::OK;
}

bool VolatileRMTFSStorage::close() {
    if (!context) return true;
    if (context->pinned) return false;
    for (const auto &volume : context->volumes) if (volume.opened()) return false;
    delete context;
    context = nullptr;
    return true;
}
bool VolatileRMTFSStorage::quarantined() const { return context && (context->pinned || context->secure.quarantined()); }
bool VolatileRMTFSStorage::ready() const {
    return context && context->active && !context->pinned && !context->interrupted() && context->secure.rfsaReady();
}
Result VolatileRMTFSStorage::available(unsigned part) const {
    if (part >= RMTFS::PartitionCount) return Result::Invalid;
    return ready() ? Result::OK : quarantined() ? Result::Quarantined : Result::NotReady;
}
Result VolatileRMTFSStorage::open(unsigned part) {
    const auto r = available(part);
    return r == Result::OK ? context->volumes[part].open() : r;
}
Result VolatileRMTFSStorage::close(unsigned part) {
    return context && part < RMTFS::PartitionCount ? context->volumes[part].close() : Result::Invalid;
}
Result VolatileRMTFSStorage::size(unsigned part, uint64_t &bytes) {
    bytes = 0;
    const auto r = available(part);
    if (r != Result::OK) return r;
    const auto &volume = context->volumes[part];
    if (!volume.opened()) return Result::NotReady;
    bytes = volume.capacity();
    return Result::OK;
}
Result VolatileRMTFSStorage::read(unsigned part, uint64_t offset, void *buffer, size_t bytes) {
    const auto r = available(part);
    return r == Result::OK ? context->volumes[part].read(offset, buffer, bytes) : r;
}
Result VolatileRMTFSStorage::write(unsigned part, uint64_t offset, const void *buffer, size_t bytes) {
    const auto r = available(part);
    return r == Result::OK ? context->volumes[part].write(offset, buffer, bytes) : r;
}
Result VolatileRMTFSStorage::sync(unsigned part) {
    const auto r = available(part);
    return r == Result::OK ? context->volumes[part].sync() : r;
}
Result VolatileRMTFSStorage::readShared(uint64_t physical, void *buffer, size_t bytes) {
    if (!ready()) return quarantined() ? Result::Quarantined : Result::NotReady;
    return context->secure.readRFSA(physical, buffer, bytes);
}
Result VolatileRMTFSStorage::writeShared(uint64_t physical, const void *buffer, size_t bytes) {
    if (!ready()) return quarantined() ? Result::Quarantined : Result::NotReady;
    return context->secure.writeRFSA(physical, buffer, bytes);
}

} // namespace Baseband
