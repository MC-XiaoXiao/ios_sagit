// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "BasebandTFTPFiles.h"

namespace Baseband { namespace TFTP {

class WLANReadProgress {
public:
    enum class Path : uint8_t { None, FirmwareImage, VendorFirmware };
    enum class Completion : uint8_t { None, Stat, Read };

    struct Transfer {
        uint64_t ordinal = 0;
        Path path = Path::None;
        Completion completion = Completion::None;
        uint64_t fileBytes = 0, seek = 0, transferBytes = 0;
        uint32_t blockBytes = 0, window = 0, finalBlock = 0, lastAck = 0;
        bool hasReadSize = false, requestsSize = false;

        uint64_t acknowledgedBytes() const {
            const uint64_t bytes = uint64_t(lastAck) * blockBytes;
            return bytes < transferBytes ? bytes : transferBytes;
        }

        bool fullFile() const {
            return completion == Completion::Read && !seek && transferBytes == fileBytes;
        }
    };

private:
    Transfer last;
    uint64_t starts = 0, stats = 0, fullReads = 0;

public:
    // Call after a successful open and size query for a read session.
    void begin(Transfer &transfer, const char *name, uint64_t fileBytes, uint64_t seek,
               uint64_t transferBytes, uint32_t blockBytes, uint32_t window,
               bool hasReadSize, bool requestsSize) {
        transfer = {};
        if (!name || !fileBytes || seek > fileBytes || transferBytes > fileBytes - seek ||
            !blockBytes || !window || transferBytes / blockBytes >= UINT32_MAX) return;
        if (same(name, WLANImage)) transfer.path = Path::FirmwareImage;
        else if (same(name, WLANVendorImage)) transfer.path = Path::VendorFirmware;
        else return;

        transfer.ordinal = ++starts;
        transfer.fileBytes = fileBytes;
        transfer.seek = seek;
        transfer.transferBytes = transferBytes;
        transfer.blockBytes = blockBytes;
        transfer.window = window;
        // TFTP sends a short final block, empty for an exact block multiple.
        transfer.finalBlock = uint32_t(transferBytes / blockBytes + 1);
        transfer.hasReadSize = hasReadSize;
        transfer.requestsSize = requestsSize;
        last = transfer;
    }

    // The server supplies cumulative block numbers after wire ACK validation.
    void acknowledge(Transfer &transfer, uint32_t block, uint32_t sentBlock) {
        if (!transfer.ordinal || transfer.completion != Completion::None || block <= transfer.lastAck ||
            block > sentBlock || sentBlock > transfer.finalBlock) return;
        transfer.lastAck = block;
        if (block == transfer.finalBlock) {
            transfer.completion = Completion::Read;
            if (transfer.fullFile()) ++fullReads;
        }
        last = transfer;
    }

    // Qualcomm's size probe ends with ERROR 9 while awaiting ACK 0 on OACK.
    void endTransfer(Transfer &transfer, uint16_t code, bool awaitingOptionAck) {
        constexpr uint16_t endOfTransfer = 9;
        if (!transfer.ordinal || transfer.completion != Completion::None ||
            code != endOfTransfer || !awaitingOptionAck || !transfer.requestsSize || transfer.lastAck) return;
        transfer.completion = Completion::Stat;
        ++stats;
        last = transfer;
    }

    const Transfer &latest() const { return last; }
    uint64_t statCompletions() const { return stats; }
    uint64_t fullFileReads() const { return fullReads; }
};

}} // namespace Baseband::TFTP
