// SPDX-License-Identifier: BSD-2-Clause
#include "WLANWPA2.h"
#if defined(WLAN_WPA2_HOST_TEST) && !defined(KERNEL)
#include "tests/wpa2_test_platform.h"
#else
#include "WLANRadio.h"
#include <libkern/libkern.h>
extern "C" {
#include <libkern/crypto/aes.h>
#include <libkern/crypto/sha1.h>
#include <sys/random.h>
int memset_s(void *, size_t, int, size_t);
}
#endif

namespace WLAN {
namespace {
constexpr uint8_t RSNElement[] = {48,20,1,0,0,0x0f,0xac,4,1,0,0,0x0f,0xac,4,1,0,0,0x0f,0xac,2,0,0};
constexpr uint8_t GroupKeyKDE[] = {0,0x0f,0xac,1};
constexpr size_t Ethernet = 14, EAPOLHeader = 4, FixedKey = 99;
constexpr size_t Replay = 9, Nonce = 17, KeyRSC = 65, MIC = 81, KeyDataLength = 97;
constexpr uint16_t Version = 2, Pairwise = 8, Install = 0x40, ACK = 0x80,
    HasMIC = 0x100, Secure = 0x200, EncryptedData = 0x1000;
constexpr size_t SHA1Bytes = 20;

void clear(size_t size, void *bytes) { memset_s(bytes, size, 0, size); }

bool equalSecret(const uint8_t *a, const uint8_t *b, size_t length) {
    volatile uint8_t difference = 0;
    for (size_t i = 0; i < length; ++i) difference = difference | (a[i] ^ b[i]);
    return difference == 0;
}

// PMK and KCK are fixed-size keys shorter than the SHA-1 input block. Use
// the exported libkern SHA-1 provider for the two HMAC passes (RFC 2104).
void hmac(const uint8_t *key, size_t keySize, const void *data, size_t size, uint8_t *digest) {
    uint8_t pad[64];
    SHA1_CTX hash{};
    memset(pad, 0x36, sizeof(pad));
    for (size_t i = 0; i < keySize; ++i) pad[i] ^= key[i];
    SHA1Init(&hash);
    SHA1Update(&hash, pad, sizeof(pad));
    SHA1Update(&hash, data, size);
    SHA1Final(digest, &hash);
    memset(pad, 0x5c, sizeof(pad));
    for (size_t i = 0; i < keySize; ++i) pad[i] ^= key[i];
    SHA1Init(&hash);
    SHA1Update(&hash, pad, sizeof(pad));
    SHA1Update(&hash, digest, SHA1Bytes);
    SHA1Final(digest, &hash);
    clear(sizeof(pad), pad);
    clear(sizeof(hash), &hash);
}

uint16_t readBE16(const uint8_t *bytes) { return uint16_t(bytes[0]) << 8 | bytes[1]; }
void writeBE16(uint8_t *bytes, uint16_t value) { bytes[0] = uint8_t(value >> 8); bytes[1] = uint8_t(value); }

void ordered(uint8_t *out, const uint8_t *a, const uint8_t *b, size_t bytes) {
    const bool swap = memcmp(a, b, bytes) > 0;
    memcpy(out, swap ? b : a, bytes);
    memcpy(out + bytes, swap ? a : b, bytes);
}

bool unwrap(const uint8_t *key, const uint8_t *in, size_t size, uint8_t *out) {
    if (size < 24 || size % 8) return false;
    aes_decrypt_ctx cipher{};
    if (aes_decrypt_key128(key, &cipher) != aes_good) return false;
    memcpy(out, in + 8, size - 8);
    uint8_t block[16];
    memcpy(block, in, 8);
    const auto blocks = size / 8 - 1;
    int status = aes_good;
    for (size_t round = 6; round && status == aes_good; --round) {
        for (size_t i = blocks; i && status == aes_good; --i) {
            const uint64_t counter = blocks * (round - 1) + i;
            for (unsigned byte = 0; byte < 8; ++byte) block[7 - byte] ^= uint8_t(counter >> (byte * 8));
            memcpy(block + 8, out + (i - 1) * 8, 8);
            // One block of CBC without an IV is the kernel's ECB operation.
            status = aes_decrypt_cbc(block, nullptr, 1, block, &cipher);
            memcpy(out + (i - 1) * 8, block + 8, 8);
        }
    }
    constexpr uint8_t check[] = {0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6};
    const bool valid = status == aes_good && equalSecret(block, check, sizeof(check));
    clear(sizeof(block), block);
    clear(sizeof(cipher), &cipher);
    return valid;
}
}

void WPA2Supplicant::reset() {
    clear(sizeof(*this), this);
    state = Stage::Off;
}

Result WPA2Supplicant::begin(const uint8_t *station, const uint8_t *ap, const uint8_t *key) {
    if (!station || !ap || !key) return Result::Invalid;
    reset();
    memcpy(self, station, sizeof(self));
    memcpy(accessPoint, ap, sizeof(accessPoint));
    memcpy(pmk, key, sizeof(pmk));
    read_random(snonce, sizeof(snonce));
    state = Stage::First;
    return Result::Success;
}

void WPA2Supplicant::derivePTK() {
    constexpr char label[] = "Pairwise key expansion";
    uint8_t input[sizeof(label) + 12 + 64 + 1];
    memcpy(input, label, sizeof(label));
    ordered(input + sizeof(label), self, accessPoint, sizeof(self));
    ordered(input + sizeof(label) + 12, snonce, anonce, sizeof(snonce));
    uint8_t bytes[SHA1Bytes];
    for (size_t offset = 0; offset < sizeof(ptk); offset += sizeof(bytes)) {
        input[sizeof(input) - 1] = uint8_t(offset / sizeof(bytes));
        hmac(pmk, sizeof(pmk), input, sizeof(input), bytes);
        const auto remaining = sizeof(ptk) - offset;
        memcpy(ptk + offset, bytes, remaining < sizeof(bytes) ? remaining : sizeof(bytes));
    }
    clear(sizeof(input), input);
    clear(sizeof(bytes), bytes);
}

void WPA2Supplicant::prepare(const uint8_t *received, uint16_t info, bool second) {
    memset(response, 0, sizeof(response));
    memcpy(response, accessPoint, sizeof(accessPoint));
    memcpy(response + 6, self, sizeof(self));
    response[12] = 0x88;
    response[13] = 0x8e;
    auto *eapol = response + Ethernet;
    const size_t total = FixedKey + (second ? sizeof(RSNElement) : 0);
    responseLength = Ethernet + total;
    eapol[0] = received[0];
    eapol[1] = 3;
    writeBE16(eapol + 2, uint16_t(total - EAPOLHeader));
    eapol[4] = 2;
    writeBE16(eapol + 5, info);
    memcpy(eapol + Replay, received + Replay, sizeof(firstReplay));
    if (second) {
        memcpy(eapol + Nonce, snonce, sizeof(snonce));
        memcpy(eapol + FixedKey, RSNElement, sizeof(RSNElement));
        writeBE16(eapol + KeyDataLength, sizeof(RSNElement));
    }
    uint8_t hash[SHA1Bytes];
    hmac(ptk, 16, eapol, total, hash);
    memcpy(eapol + MIC, hash, 16);
    clear(sizeof(hash), hash);
}

bool WPA2Supplicant::validMIC(const uint8_t *eapol, size_t size) const {
    uint8_t copy[MaximumEAPOL], hash[SHA1Bytes];
    memcpy(copy, eapol, size);
    memset(copy + MIC, 0, 16);
    hmac(ptk, 16, copy, size, hash);
    const bool same = equalSecret(hash, eapol + MIC, 16);
    clear(sizeof(hash), hash);
    clear(sizeof(copy), copy);
    return same;
}

bool WPA2Supplicant::readGroupKey(const uint8_t *eapol, size_t length) {
    uint8_t plain[MaximumEAPOL];
    RadioKey candidate{};
    bool found = false;
    if (unwrap(ptk + 16, eapol + FixedKey, length, plain)) {
        const size_t plainSize = length - 8;
        for (size_t offset = 0; offset + 2 <= plainSize;) {
            const auto type = plain[offset], width = plain[offset + 1];
            offset += 2;
            if (width > plainSize - offset) { found = false; break; }
            const auto *data = plain + offset;
            if (type == 221 && width >= sizeof(GroupKeyKDE) && !memcmp(data, GroupKeyKDE, sizeof(GroupKeyKDE))) {
                if (found || width != 6 + sizeof(candidate.bytes)) { found = false; break; }
                candidate.index = data[4] & 3;
                memcpy(candidate.bytes, data + 6, sizeof(candidate.bytes));
                for (unsigned i = 0; i < 6; ++i) candidate.receiveSequence |= uint64_t(eapol[KeyRSC + i]) << (8 * i);
                found = true;
            }
            offset += width;
        }
    }
    if (found) group = candidate;
    clear(sizeof(candidate), &candidate);
    clear(sizeof(plain), plain);
    return found;
}

int WPA2Supplicant::installedGroupIndex() const {
    uint8_t hash[SHA1Bytes];
    hmac(ptk, 16, group.bytes, sizeof(group.bytes), hash);
    int index = -1;
    for (unsigned i = 0; i < 4; ++i) {
        if ((installedGroupMask & (1u << i)) && equalSecret(hash, installedGroup[i], sizeof(hash))) {
            index = int(i);
            break;
        }
    }
    clear(sizeof(hash), hash);
    return index;
}

bool WPA2Supplicant::consume(const void *frame, size_t bytes) {
    if (state == Stage::Off || state == Stage::Failed || !frame || bytes < Ethernet) return false;
    const auto *ethernet = static_cast<const uint8_t *>(frame);
    if (ethernet[12] != 0x88 || ethernet[13] != 0x8e || memcmp(ethernet, self, 6) ||
        memcmp(ethernet + 6, accessPoint, 6)) return false;
    if (bytes < Ethernet + FixedKey) return true;
    const auto *eapol = ethernet + Ethernet;
    const size_t size = EAPOLHeader + readBE16(eapol + 2);
    if (eapol[0] < 1 || eapol[0] > 3 || eapol[1] != 3 || eapol[4] != 2 ||
        size > bytes - Ethernet || size < FixedKey || size > MaximumEAPOL) return true;
    const size_t keyData = readBE16(eapol + KeyDataLength);
    if (keyData != size - FixedKey) return true;

    constexpr uint16_t messageOne = Version | Pairwise | ACK;
    constexpr uint16_t messageThree = messageOne | Install | HasMIC | Secure | EncryptedData;
    constexpr uint16_t groupMessage = Version | ACK | HasMIC | Secure | EncryptedData;
    const uint16_t info = readBE16(eapol + 5);
    const auto *replay = eapol + Replay;
    if (info == messageOne && (state == Stage::First || state == Stage::Third || state == Stage::SendSecond)) {
        if (state != Stage::First) {
            const int difference = memcmp(replay, firstReplay, sizeof(firstReplay));
            if (difference < 0 || (!difference && memcmp(eapol + Nonce, anonce, sizeof(anonce)))) return true;
        }
        memcpy(anonce, eapol + Nonce, sizeof(anonce));
        memcpy(firstReplay, replay, sizeof(firstReplay));
        derivePTK();
        prepare(eapol, Version | Pairwise | HasMIC, true);
        state = Stage::SendSecond;
        return true;
    }

    const bool pairwise = info == messageThree;
    if (!pairwise && info != groupMessage) return true;
    if (pairwise && memcmp(eapol + Nonce, anonce, sizeof(anonce))) return true;
    const uint16_t replyInfo = Version | HasMIC | Secure | (pairwise ? Pairwise : 0);
    if (pairwise && state == Stage::Third && memcmp(replay, firstReplay, sizeof(firstReplay)) > 0 &&
        validMIC(eapol, size) && readGroupKey(eapol, keyData)) {
        memcpy(acceptedReplay, replay, sizeof(acceptedReplay));
        acceptedPairwise = true;
        prepare(eapol, replyInfo, false);
        clear(sizeof(pmk), pmk);
        clear(sizeof(snonce), snonce);
        state = Stage::PairwiseKey;
    } else if (state == Stage::Complete || state == Stage::ResendReply) {
        const int comparison = memcmp(replay, acceptedReplay, sizeof(acceptedReplay));
        if (!comparison && pairwise == acceptedPairwise && validMIC(eapol, size)) {
            // A retransmitted message may need another reply. Installed keys
            // retain their hardware packet counters and are never replayed.
            prepare(eapol, replyInfo, false);
            state = Stage::ResendReply;
        } else if (!pairwise && comparison > 0 && validMIC(eapol, size) && readGroupKey(eapol, keyData)) {
            const int installed = installedGroupIndex();
            if (installed >= 0 && installed != group.index) {
                clear(sizeof(group), &group);
                return true;
            }
            memcpy(acceptedReplay, replay, sizeof(acceptedReplay));
            acceptedPairwise = false;
            prepare(eapol, replyInfo, false);
            state = installed < 0 ? Stage::RekeyGroup : Stage::ResendReply;
            if (installed >= 0) clear(sizeof(group), &group);
        }
    }
    return true;
}

Result WPA2Supplicant::advance(Radio &radio) {
    auto result = Result::Success;
    auto next = state;
    switch (state) {
    case Stage::SendSecond:
        result = radio.sendEthernet(response, responseLength);
        next = Stage::Third;
        break;
    case Stage::PairwiseKey: {
        RadioKey key{};
        key.pairwise = true;
        memcpy(key.bytes, ptk + 32, sizeof(key.bytes));
        result = radio.installKey(key);
        clear(sizeof(key), &key);
        next = Stage::GroupKey;
        break;
    }
    case Stage::GroupKey:
    case Stage::RekeyGroup:
        result = radio.installKey(group);
        next = state == Stage::GroupKey ? Stage::SendFourth : Stage::SendGroupReply;
        if (result == Result::Success) {
            hmac(ptk, 16, group.bytes, sizeof(group.bytes), installedGroup[group.index]);
            installedGroupMask |= uint8_t(1u << group.index);
            clear(sizeof(group), &group);
        }
        break;
    case Stage::SendFourth:
    case Stage::SendGroupReply:
        if (!radio.keysReady()) return Result::Success;
        [[fallthrough]];
    case Stage::ResendReply:
        result = radio.sendEthernet(response, responseLength);
        next = state == Stage::SendFourth ? Stage::Authorize : Stage::Complete;
        break;
    case Stage::Authorize:
        result = radio.authorize();
        next = Stage::Complete;
        break;
    default: break;
    }

    if (result == Result::Busy || result == Result::NotReady) return Result::Success;
    if (result == Result::Success) state = next;
    else {
        reset();
        state = Stage::Failed;
    }
    return result;
}
}
