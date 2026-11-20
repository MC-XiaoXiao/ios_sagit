// SPDX-License-Identifier: GPL-2.0-only
// SMEM v11 global heap / v12 private partitions and SMP2P v1, Linux v6.12.
#pragma once
#include <BasebandProtocol.h>
#include <SMEMProtocol.h>

namespace Baseband {
struct SMEMItem { size_t offset = 0, bytes = 0; bool cached = false; };

namespace SMEMWire {
constexpr uint32_t Page = 4096, Items = 512, LegacyTOC = 208, LegacyHeader = LegacyTOC + 16 * Items;
constexpr uint16_t Global = 0xfffe;
struct Layout { uint32_t count = 0, free = 0, available = 0; };

inline const uint8_t *entry(const uint8_t *toc, unsigned index) { return toc + 32 + 48 * index; }

inline Result layout(const uint8_t *header, const uint8_t *toc, uint32_t bytes, Layout &out) {
    out = {};
    const auto version = read32(header + 92) >> 16;
    if ((version != 11 && version != 12) || read32(header + 192) != 1 || read32(header + 204))
        return Result::Unsupported;
    const bool hasTable = read32(toc) == 0x434f5424;
    if (version == 11) {
        out.free = read32(header + 196);
        out.available = read32(header + 200);
        if (out.free < LegacyHeader || (out.free & 7) || !range(out.free, out.available, hasTable ? bytes - Page : bytes))
            return Result::Invalid;
    }
    if (!hasTable) return version == 11 ? Result::OK : Result::Unsupported;
    if (read32(toc + 4) != 1) return Result::Unsupported;
    out.count = read32(toc + 8);
    if (!out.count || out.count > (Page - 32) / 48) return Result::Invalid;
    const uint32_t legacyEnd = out.free + out.available;
    bool tableMarker = false, heapMarker = false;
    for (unsigned i = 0; i < out.count; ++i) {
        const auto *row = entry(toc, i);
        const uint32_t offset = read32(row), size = read32(row + 4), line = read32(row + 16);
        const auto a = read16(row + 12), b = read16(row + 14);
        if (a == 0xffff && b == 0xffff) {
            // Sagit's v11 table describes the legacy heap and its own final
            // page as reserved extents. Neither has a partition header.
            if (version != 11 || line) return Result::Invalid;
            for (unsigned word = 5; word < 12; ++word)
                if (read32(row + 4 * word)) return Result::Invalid;
            const auto flags = read32(row + 8);
            if (offset == bytes - Page && size == Page && flags == 1 && !tableMarker) tableMarker = true;
            else if (!offset && size == legacyEnd && !(size & (Page - 1)) && flags == 3 && !heapMarker)
                heapMarker = true;
            else return Result::Invalid;
            continue;
        }
        if (!size) continue;
        if (((a >= 20 || b >= 20) && !(a == Global && b == Global)) ||
            !offset || (offset & 7) || offset < legacyEnd || size < 32 ||
            !range(offset, size, bytes - Page) || line < 8 || line > Page || (line & (line - 1)))
            return Result::Invalid;
        for (unsigned j = 0; j < i; ++j) {
            const auto *old = entry(toc, j);
            if (overlaps(offset, size, read32(old), read32(old + 4))) return Result::Invalid;
        }
    }
    return Result::OK;
}

inline Result select(const uint8_t *toc, const Layout &layout, uint16_t local, uint16_t remote,
                     const uint8_t *&selected) {
    selected = nullptr;
    const uint8_t *global = nullptr;
    for (unsigned i = 0; i < layout.count; ++i) {
        const auto *row = entry(toc, i);
        if (!read32(row + 4)) continue;
        const auto a = read16(row + 12), b = read16(row + 14);
        if (a == Global && b == Global) {
            if (global) return Result::Invalid;
            global = row;
        } else if (a != 0xffff && ((a == local && b == remote) || (a == remote && b == local))) {
            if (selected) return Result::Invalid;
            selected = row;
        }
    }
    if (!selected && !layout.free) selected = global;
    return selected || layout.free ? Result::OK : Result::NotReady;
}
}

// Parses an immutable snapshot taken while holding the SMEM hardware lock.
// Offsets are relative to that snapshot. This does not allocate remotely
// shared items or claim their ownership from a device-tree property.
class SMEMSnapshot {
    const uint8_t *data = nullptr;
    size_t bytes = 0;
    uint32_t physical = 0;
    SMEMWire::Layout layout{};
    Result legacy(const uint8_t *snapshot, uint32_t free, uint32_t base, uint16_t item, SMEMItem &out) const {
        for (unsigned i = 0; i < SMEMWire::Items; ++i) {
            const auto *entry = snapshot + SMEMWire::LegacyTOC + 16 * i;
            if (!read32(entry)) continue;
            const auto offset = read32(entry + 4), size = read32(entry + 8), aux = read32(entry + 12);
            if (read32(entry) != 1 || !size || ((offset | size) & 7) ||
                (i >= 8 && offset < SMEMWire::LegacyHeader) || !range(offset, size, free) ||
                ((aux & ~3u) && (aux & ~3u) != base)) return Result::Invalid;
            for (unsigned j = 8; j < i; ++j) {
                const auto *old = snapshot + SMEMWire::LegacyTOC + 16 * j;
                if (read32(old) && overlaps(offset, size, read32(old + 4), read32(old + 8))) return Result::Invalid;
            }
            if (i == item) out = {offset, size, false};
        }
        return out.bytes ? Result::OK : Result::NotReady;
    }
    Result partition(size_t offset, size_t length, uint32_t cacheline,
                     uint16_t host0, uint16_t host1, uint16_t item, SMEMItem &out) const {
        if (length < 32 || !range(offset, length, bytes - 4096))
            return Result::Invalid;
        const auto *p = data + offset;
        if (read32(p) != 0x54525024 || read16(p + 4) != host0 ||
            read16(p + 6) != host1 || read32(p + 8) != length)
            return Result::Invalid;
        const uint32_t uncached = read32(p + 12), cached = read32(p + 16);
        if (uncached < 32 || uncached > cached || cached > length ||
            (uncached & 7) || (cached & (cacheline - 1)))
            return Result::Invalid;
        unsigned found = 0;
        SMEMItem selected{};
        size_t pos = 32;
        while (pos < uncached) {
            if (!range(pos, 16, uncached)) return Result::Invalid;
            const auto *e = p + pos;
            const uint32_t n = read32(e + 4);
            const uint16_t pad = read16(e + 8), gap = read16(e + 10);
            if (read16(e) != 0xa5a5 || !n || (n & 7) || (gap & 7) ||
                pad > n || !range(pos + 16, uint64_t(gap) + n, uncached))
                return Result::Invalid;
            if (read16(e + 2) == item) {
                ++found; selected = {offset + pos + 16 + gap, n - pad, false};
            }
            pos += 16 + gap + n;
        }
        if (pos != uncached) return Result::Invalid;
        // Cached entries grow downwards. Their data precedes the header.
        pos = length;
        const size_t header = (16 + cacheline - 1) & ~size_t(cacheline - 1);
        while (pos > cached) {
            if (pos - cached < header) return Result::Invalid;
            const size_t at = pos - header;
            const auto *e = p + at;
            const uint32_t n = read32(e + 4);
            const uint16_t pad = read16(e + 8);
            if (read16(e) != 0xa5a5 || !n || (n & (cacheline - 1)) ||
                pad > n || n > at - cached || read16(e + 10) != header - 16)
                return Result::Invalid;
            if (read16(e + 2) == item) {
                ++found; selected = {offset + at - n, n - pad, true};
            }
            pos = at - n;
        }
        if (pos != cached || found > 1) return Result::Invalid;
        if (!found) return Result::NotReady;
        out = selected; return Result::OK;
    }
public:
    Result bind(const void *snapshot, size_t length, uint32_t physical = 0x86000000) {
        data = nullptr; bytes = 0; layout = {};
        if (!snapshot || length < 8192 || (length & 4095) || length > 16 * 1024 * 1024)
            return Result::Invalid;
        const auto *p = static_cast<const uint8_t *>(snapshot);
        const auto *toc = p + length - 4096;
        const auto result = SMEMWire::layout(p, toc, uint32_t(length), layout);
        if (result != Result::OK) return result;
        if (layout.free && !layout.count) {
            SMEMItem unused{};
            const auto checked = legacy(p, layout.free, physical, SMEMWire::Items, unused);
            if (checked != Result::NotReady) return checked;
        }
        data = p; bytes = length; this->physical = physical; return Result::OK;
    }
    Result find(uint16_t local, uint16_t remote, uint16_t item, SMEMItem &out) const {
        out = {};
        if (!data) return Result::NotReady;
        if (item >= SMEMWire::Items) return Result::Invalid;
        const auto *toc = data + bytes - 4096;
        const uint8_t *selected = nullptr;
        const auto result = SMEMWire::select(toc, layout, local, remote, selected);
        if (result != Result::OK) return result;
        if (!selected) {
            SMEMItem found{};
            const auto checked = legacy(data, layout.free, physical, item, found);
            if (checked == Result::OK) out = found;
            return checked;
        }
        return partition(read32(selected), read32(selected + 4), read32(selected + 16),
                         read16(selected + 12), read16(selected + 14), item, out);
    }
};

namespace SMP2P {
constexpr size_t Bytes = 340, EntryBytes = 20, MaxEntries = 16;
constexpr uint32_t Magic = 0x504d5324, SSRFeature = 1;
constexpr uint16_t AP = 0, Modem = 1;
constexpr uint32_t OutboundItem = QcomSMEMProtocol::AppsToModem;
constexpr uint32_t InboundItem = QcomSMEMProtocol::ModemToApps;
constexpr uint32_t Fatal = 1, Ready = 2, Handover = 4, StopAck = 8, ShutdownAck = 128;
struct Observation {
    uint32_t state = 0, rising = 0, falling = 0, outboundFlags = 0;
    uint32_t ipaState = 0;
    bool restart = false, negotiatedSSR = false;
    bool ipaValid = false, ipaPresent = false;
};
class Monitor {
    uint32_t previous = 0;
    bool initialized = false, restartDone = false;
    static bool matches(const uint8_t *entry, const char (&name)[16]) {
        for (unsigned i = 0; i < 16; ++i)
            if (entry[i] != uint8_t(name[i])) return false;
        return true;
    }
public:
    void reset() { previous = 0; initialized = false; restartDone = false; }
    Result sample(const void *buffer, size_t bytes, Observation &out) {
        out = {};
        // v11 SMEM reports its 8-byte allocation size (344) rather than the
        // 340-byte SMP2P structure; v12 subtracts its padding_data field.
        if (!buffer || (bytes != Bytes && bytes != ((Bytes + 7) & ~size_t(7)))) return Result::Invalid;
        const auto *p = static_cast<const uint8_t *>(buffer);
        if (read32(p) != Magic || p[4] != 1 || read16(p + 8) != Modem ||
            read16(p + 10) != AP || read16(p + 12) != MaxEntries ||
            read16(p + 14) > MaxEntries) return Result::Invalid;
        const uint32_t features = read32(p + 4) >> 8;
        const unsigned count = read16(p + 14);
        bool found = false;
        uint32_t current = 0;
        const char expected[16] = "slave-kernel";
        const char ipa[16] = "ipa";
        unsigned ipaEntries = 0;
        for (unsigned i = 0; i < count; ++i) {
            const auto *e = p + 20 + EntryBytes * i;
            if (matches(e, expected)) {
                if (found) return Result::Invalid;
                found = true; current = read32(e + 16);
            } else if (matches(e, ipa)) {
                ++ipaEntries;
                out.ipaState = read32(e + 16);
            }
        }
        if (!found) return Result::NotReady;
        out.ipaValid = ipaEntries <= 1;
        out.ipaPresent = ipaEntries == 1;
        if (!out.ipaPresent) out.ipaState = 0;
        const bool done = (read32(p + 16) & 1) != 0, ssr = features & SSRFeature;
        out.restart = initialized && ssr && done != restartDone;
        out.negotiatedSSR = ssr;
        out.outboundFlags = ssr && done ? 2 : 0;
        // First observation also reports asserted lines. The lifecycle must
        // distinguish cold boot admission from a retained-running endpoint.
        const uint32_t old = out.restart ? 0 : previous;
        out.state = current; out.rising = current & ~old; out.falling = old & ~current;
        previous = current; restartDone = done; initialized = true;
        return Result::OK;
    }
};
inline Result initialize(void *buffer, size_t bytes) {
    if (!buffer || bytes != Bytes) return Result::Invalid;
    auto *p = static_cast<uint8_t *>(buffer);
    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
    write32(p, Magic); write32(p + 4, 1 | (SSRFeature << 8));
    write16(p + 8, AP); write16(p + 10, Modem);
    write16(p + 12, MaxEntries); write16(p + 14, 1);
    const char name[] = "master-kernel";
    for (size_t i = 0; i < sizeof(name); ++i) p[20 + i] = name[i];
    return Result::OK;
}
} // namespace SMP2P
} // namespace Baseband
