#include "knxsecure/ccm.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

#include "knxsecure/aes128.hpp"

namespace knxsecure {
namespace {

void writeBe16(std::uint16_t value, std::uint8_t* out) {
    out[0] = static_cast<std::uint8_t>(value >> 8);
    out[1] = static_cast<std::uint8_t>(value & 0xFF);
}

void writeSequence(std::uint64_t sequence, std::uint8_t* out) {
    for (std::size_t i = 0; i < kSequenceBytes; ++i) {
        out[kSequenceBytes - 1 - i] = static_cast<std::uint8_t>(sequence & 0xFF);
        sequence >>= 8;
    }
}

Block encrypt(const Aes128& aes, const Block& block) {
    Block out{};
    aes.encryptBlock(block, out);
    return out;
}

Block counterBlock(const Block& ctr0, std::uint32_t counter) {
    Block block = ctr0;
    block[12] = static_cast<std::uint8_t>((counter >> 24) & 0xFF);
    block[13] = static_cast<std::uint8_t>((counter >> 16) & 0xFF);
    block[14] = static_cast<std::uint8_t>((counter >> 8) & 0xFF);
    block[15] = static_cast<std::uint8_t>(counter & 0xFF);
    return block;
}

void ctrXor(const Aes128& aes, const Block& ctr0, std::uint32_t firstCounter,
            std::uint8_t* data, std::size_t length) {
    std::size_t offset = 0;
    std::uint32_t counter = firstCounter;
    while (offset < length) {
        const Block stream = encrypt(aes, counterBlock(ctr0, counter));
        const std::size_t take = std::min(length - offset, kAesBlockSize);
        for (std::size_t i = 0; i < take; ++i) {
            data[offset + i] ^= stream[i];
        }
        offset += take;
        ++counter;
    }
}

std::uint32_t cbcMac(const Aes128& aes, const Block& b0, const std::uint8_t* data,
                     std::size_t length) {
    Block chain = b0;
    std::size_t offset = 0;
    while (offset < length) {
        Block block{};
        const std::size_t take = std::min(length - offset, kAesBlockSize);
        std::memcpy(block.data(), data + offset, take);
        for (std::size_t i = 0; i < kAesBlockSize; ++i) {
            chain[i] ^= block[i];
        }
        chain = encrypt(aes, chain);
        offset += take;
    }
    // Even an empty message has B0 as its MAC chain.
    return (static_cast<std::uint32_t>(chain[0]) << 24) |
           (static_cast<std::uint32_t>(chain[1]) << 16) |
           (static_cast<std::uint32_t>(chain[2]) << 8) |
           static_cast<std::uint32_t>(chain[3]);
}

std::uint32_t computeMac(const Aes128& aes, const Block& b0, const Block& ctr0,
                         const std::uint8_t* data, std::size_t length) {
    const std::uint32_t tag = cbcMac(aes, b0, data, length);
    const Block s0 = encrypt(aes, ctr0);
    const std::uint32_t mask = (static_cast<std::uint32_t>(s0[0]) << 24) |
                               (static_cast<std::uint32_t>(s0[1]) << 16) |
                               (static_cast<std::uint32_t>(s0[2]) << 8) |
                               static_cast<std::uint32_t>(s0[3]);
    return tag ^ mask;
}

}  // namespace

Block buildB0(const NonceContext& context) {
    Block block{};
    writeSequence(context.sequence, block.data());
    writeBe16(context.source, block.data() + 6);
    writeBe16(context.destination, block.data() + 8);
    block[10] = context.control2;
    block[11] = context.tpci;
    block[12] = 0xF1;
    block[13] = static_cast<std::uint8_t>(context.payloadLength & 0xFF);
    block[14] = context.scf;
    block[15] = 0x00;
    return block;
}

Block buildCtr0(const NonceContext& context) {
    Block block{};
    writeSequence(context.sequence, block.data());
    writeBe16(context.source, block.data() + 6);
    writeBe16(context.destination, block.data() + 8);
    block[10] = context.control2;
    return block;
}

SealedPayload seal(const Key& key, const NonceContext& context,
                   const std::vector<std::uint8_t>& plaintext,
                   bool confidentiality) {
    SealedPayload result;
    if (context.payloadLength > 255) {
        result.error = Error::PayloadTooLong;
        return result;
    }
    if (context.payloadLength != plaintext.size()) {
        result.error = Error::InternalError;
        return result;
    }

    Aes128 aes(key);
    const Block b0 = buildB0(context);
    const Block ctr0 = buildCtr0(context);
    result.mac = computeMac(aes, b0, ctr0, plaintext.data(), plaintext.size());
    result.body = plaintext;
    if (confidentiality) {
        ctrXor(aes, ctr0, 1, result.body.data(), result.body.size());
    }
    return result;
}

Error unseal(const Key& key, const NonceContext& context,
             const std::vector<std::uint8_t>& body, std::uint32_t mac,
             bool confidentiality, std::vector<std::uint8_t>& plaintext) {
    plaintext.clear();
    if (context.payloadLength > 255) {
        return Error::PayloadTooLong;
    }
    if (context.payloadLength != body.size()) {
        return Error::InternalError;
    }

    Aes128 aes(key);
    const Block ctr0 = buildCtr0(context);
    std::vector<std::uint8_t> candidate = body;
    if (confidentiality) {
        ctrXor(aes, ctr0, 1, candidate.data(), candidate.size());
    }

    const Block b0 = buildB0(context);
    const std::uint32_t expectedMac =
        computeMac(aes, b0, ctr0, candidate.data(), candidate.size());
    const std::uint32_t supplied = mac;

    std::uint8_t expectedBytes[4] = {
        static_cast<std::uint8_t>((expectedMac >> 24) & 0xFF),
        static_cast<std::uint8_t>((expectedMac >> 16) & 0xFF),
        static_cast<std::uint8_t>((expectedMac >> 8) & 0xFF),
        static_cast<std::uint8_t>(expectedMac & 0xFF),
    };
    std::uint8_t suppliedBytes[4] = {
        static_cast<std::uint8_t>((supplied >> 24) & 0xFF),
        static_cast<std::uint8_t>((supplied >> 16) & 0xFF),
        static_cast<std::uint8_t>((supplied >> 8) & 0xFF),
        static_cast<std::uint8_t>(supplied & 0xFF),
    };

    if (!constantTimeEqual(expectedBytes, suppliedBytes, sizeof(expectedBytes))) {
        std::fill(candidate.begin(), candidate.end(), 0);
        return Error::AuthenticationFailed;
    }

    plaintext = std::move(candidate);
    return Error::Ok;
}

bool constantTimeEqual(const std::uint8_t* a, const std::uint8_t* b, std::size_t length) {
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < length; ++i) {
        diff = static_cast<std::uint8_t>(diff | (a[i] ^ b[i]));
    }
    return diff == 0;
}

}  // namespace knxsecure
