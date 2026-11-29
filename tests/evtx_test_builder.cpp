#include "evtx_test_builder.h"

#include <cstring>

#include "evtx/evtx.h"

namespace evtxtest {

namespace {

constexpr std::size_t kChunkSize = evtx::kChunkSize;
constexpr std::size_t kRecordHeaderSize = 24;
constexpr std::size_t kRecordTrailerSize = 4;

void putU16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
}

void putU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32U; shift += 8U) {
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
    }
}

void putU64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    for (unsigned shift = 0; shift < 64U; shift += 8U) {
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
    }
}

}  // namespace

void ByteWriter::u8(std::uint8_t value) { data.push_back(value); }

void ByteWriter::u16(std::uint16_t value) { putU16(data, value); }

void ByteWriter::u32(std::uint32_t value) { putU32(data, value); }

void ByteWriter::u64(std::uint64_t value) { putU64(data, value); }

void ByteWriter::append(const std::vector<std::uint8_t>& bytes) {
    data.insert(data.end(), bytes.begin(), bytes.end());
}

void ByteWriter::append(const std::uint8_t* bytes, std::size_t size) {
    data.insert(data.end(), bytes, bytes + size);
}

void ByteWriter::patchU16(std::size_t offset, std::uint16_t value) {
    data[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    data[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
}

void ByteWriter::patchU32(std::size_t offset, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32U; shift += 8U) {
        data[offset + shift / 8U] =
            static_cast<std::uint8_t>((value >> shift) & 0xFFU);
    }
}

void ByteWriter::patchU64(std::size_t offset, std::uint64_t value) {
    for (unsigned shift = 0; shift < 64U; shift += 8U) {
        data[offset + shift / 8U] =
            static_cast<std::uint8_t>((value >> shift) & 0xFFU);
    }
}

std::vector<std::uint8_t> buildNameString(const std::u16string& text) {
    std::vector<std::uint8_t> out;
    const std::uint16_t charCount =
        static_cast<std::uint16_t>(text.size() + 1U);
    putU16(out, charCount);
    for (char16_t unit : text) {
        putU16(out, static_cast<std::uint16_t>(unit));
    }
    putU16(out, 0);
    putU16(out, 0);
    return out;
}

std::vector<std::uint8_t> buildSimpleFragment(const std::u16string& elementName,
                                              const std::u16string& valueText) {
    std::vector<std::uint8_t> out;
    out.push_back(0x0F);
    out.push_back(0x02);
    out.push_back(0x03);
    out.push_back(0x01);
    out.push_back(0x00);

    out.push_back(0x01);
    auto name = buildNameString(elementName);
    out.insert(out.end(), name.begin(), name.end());
    out.push_back(0x02);

    out.push_back(0x05);
    auto value = buildNameString(valueText);
    out.insert(out.end(), value.begin(), value.end());

    out.push_back(0x04);
    out.push_back(0x00);
    return out;
}

namespace {

std::vector<std::uint8_t> buildRecord(const EvtxRecordSpec& spec) {
    const std::uint32_t payloadSize =
        static_cast<std::uint32_t>(spec.payload.size());
    const std::uint32_t declaredSize =
        spec.sizeOverride != 0U
            ? spec.sizeOverride
            : static_cast<std::uint32_t>(kRecordHeaderSize + payloadSize +
                                         kRecordTrailerSize);
    const std::uint32_t trailingSize =
        spec.trailingSizeOverride != 0U ? spec.trailingSizeOverride
                                        : declaredSize;

    std::vector<std::uint8_t> record;
    putU32(record, static_cast<std::uint32_t>(evtx::kRecordMagic));
    putU32(record, declaredSize);
    putU64(record, spec.eventRecordId);
    putU64(record, spec.writtenTime);
    record.insert(record.end(), spec.payload.begin(), spec.payload.end());
    putU32(record, trailingSize);
    return record;
}

}  // namespace

std::vector<std::uint8_t> EvtxChunkBuilder::build() const {
    std::vector<std::uint8_t> chunk(kChunkSize, 0);

    static const std::uint8_t signature[8] = {'E', 'l', 'f', 'C', 'h', 'n', 'k', 0};
    std::memcpy(chunk.data(), signature, 8);

    std::uint32_t cursor =
        static_cast<std::uint32_t>(evtx::kChunkCommonStringOffset);
    std::uint64_t firstId = 0;
    std::uint64_t lastId = 0;
    std::uint32_t lastRecordDataOffset = 0;

    for (std::size_t index = 0; index < records.size(); ++index) {
        const EvtxRecordSpec& spec = records[index];
        if (index == 0) {
            firstId = spec.eventRecordId;
        }
        lastId = spec.eventRecordId;
        lastRecordDataOffset = cursor;
        std::vector<std::uint8_t> record = buildRecord(spec);
        std::memcpy(chunk.data() + cursor, record.data(), record.size());
        cursor += static_cast<std::uint32_t>(record.size());
    }

    const std::uint32_t freeSpaceOffset =
        freeSpaceOverride != 0U ? freeSpaceOverride : cursor;
    const std::uint64_t headerFirstId = overrideRecordIds ? firstRecordIdOverride
                                                          : firstId;
    const std::uint64_t headerLastId = overrideRecordIds ? lastRecordIdOverride
                                                         : lastId;

    auto storeU32 = [&](std::size_t offset, std::uint32_t value) {
        for (unsigned shift = 0; shift < 32U; shift += 8U) {
            chunk[offset + shift / 8U] =
                static_cast<std::uint8_t>((value >> shift) & 0xFFU);
        }
    };
    auto storeU64 = [&](std::size_t offset, std::uint64_t value) {
        for (unsigned shift = 0; shift < 64U; shift += 8U) {
            chunk[offset + shift / 8U] =
                static_cast<std::uint8_t>((value >> shift) & 0xFFU);
        }
    };

    storeU64(8, firstId);
    storeU64(16, lastId);
    storeU64(24, headerFirstId);
    storeU64(32, headerLastId);
    storeU32(40, 128);
    storeU32(44, lastRecordDataOffset);
    storeU32(48, freeSpaceOffset);

    const std::size_t eventRegionSize =
        freeSpaceOffset >= evtx::kChunkCommonStringOffset &&
                freeSpaceOffset <= evtx::kChunkSize
            ? static_cast<std::size_t>(freeSpaceOffset) -
                  evtx::kChunkCommonStringOffset
            : 0U;
    const std::uint32_t computedEventChecksum =
        evtx::crc32Ieee(chunk.data() + evtx::kChunkCommonStringOffset,
                        eventRegionSize) ^
        0xFFFFFFFFU;
    std::uint32_t headerCrc = 0xFFFFFFFFU;
    headerCrc = evtx::crc32Ieee(chunk.data(), 120, headerCrc);
    headerCrc = evtx::crc32Ieee(chunk.data() + 128, 512 - 128, headerCrc);
    const std::uint32_t computedHeaderChecksum = headerCrc ^ 0xFFFFFFFFU;

    storeU32(120, eventChecksumOverride != 0xFFFFFFFFU
                       ? eventChecksumOverride
                       : computedEventChecksum);
    storeU32(124, headerChecksumOverride != 0xFFFFFFFFU
                       ? headerChecksumOverride
                       : computedHeaderChecksum);
    return chunk;
}

std::vector<std::uint8_t> EvtxFileBuilder::build() const {
    const std::uint32_t chunkCount =
        numberOfChunksOverride != 0U
            ? numberOfChunksOverride
            : static_cast<std::uint32_t>(chunks.size());
    const std::size_t totalSize =
        evtx::kFileHeaderSize +
        static_cast<std::size_t>(chunkCount) * evtx::kChunkSize;
    std::vector<std::uint8_t> file(totalSize, 0);

    static const std::uint8_t signature[8] = {'E', 'l', 'f', 'F', 'i', 'l', 'e', 0};
    std::memcpy(file.data(), signature, 8);

    auto storeU16 = [&](std::size_t offset, std::uint16_t value) {
        file[offset] = static_cast<std::uint8_t>(value & 0xFFU);
        file[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    };
    auto storeU32 = [&](std::size_t offset, std::uint32_t value) {
        for (unsigned shift = 0; shift < 32U; shift += 8U) {
            file[offset + shift / 8U] =
                static_cast<std::uint8_t>((value >> shift) & 0xFFU);
        }
    };
    auto storeU64 = [&](std::size_t offset, std::uint64_t value) {
        for (unsigned shift = 0; shift < 64U; shift += 8U) {
            file[offset + shift / 8U] =
                static_cast<std::uint8_t>((value >> shift) & 0xFFU);
        }
    };

    storeU64(8, 0);
    storeU64(16, static_cast<std::uint64_t>(chunkCount) - 1U);
    storeU64(24, nextRecordIdentifier);
    storeU32(32, 128);
    storeU16(36, 1);
    storeU16(38, 3);
    storeU16(40, 4096);
    storeU32(42, chunkCount);
    storeU32(116, flags);

    for (std::size_t index = 0; index < chunks.size(); ++index) {
        std::vector<std::uint8_t> chunk = chunks[index].build();
        std::memcpy(file.data() + evtx::kFileHeaderSize +
                        index * evtx::kChunkSize,
                    chunk.data(), chunk.size());
    }

    const std::uint32_t computedChecksum =
        evtx::crc32Ieee(file.data(), 120) ^ 0xFFFFFFFFU;
    storeU32(124, headerChecksumOverride != 0xFFFFFFFFU
                       ? headerChecksumOverride
                       : computedChecksum);
    return file;
}

void flipByte(std::vector<std::uint8_t>& bytes, std::size_t offset) {
    bytes[offset] = static_cast<std::uint8_t>(bytes[offset] ^ 0x01U);
}

void truncateTo(std::vector<std::uint8_t>& bytes, std::size_t size) {
    bytes.resize(size);
}
std::vector<std::uint8_t> buildEmptyElementFragment(
    const std::u16string& elementName) {
    std::vector<std::uint8_t> out;
    out.push_back(0x0F);
    out.push_back(0x02);
    out.push_back(0x03);
    out.push_back(0x01);
    out.push_back(0x00);

    out.push_back(0x01);
    auto name = buildNameString(elementName);
    out.insert(out.end(), name.begin(), name.end());
    out.push_back(0x03);
    out.push_back(0x00);
    return out;
}

std::vector<std::uint8_t> buildNestedFragment(unsigned depth) {
    std::vector<std::uint8_t> out;
    out.push_back(0x0F);
    out.push_back(0x02);
    out.push_back(0x03);
    out.push_back(0x01);
    out.push_back(0x00);

    for (unsigned level = 0; level < depth; ++level) {
        out.push_back(0x01);
        auto name = buildNameString(u"n");
        out.insert(out.end(), name.begin(), name.end());
        out.push_back(0x02);
    }
    for (unsigned level = 0; level < depth; ++level) {
        out.push_back(0x04);
    }
    out.push_back(0x00);
    return out;
}

std::vector<std::uint8_t> buildTemplateFragment(
    std::uint32_t templateBodyOffset,
    const std::u16string& elementName,
    const std::vector<std::vector<std::uint8_t>>& substitutionValues) {
    std::vector<std::uint8_t> out;
    out.push_back(0x0F);
    out.push_back(0x02);
    out.push_back(0x03);
    out.push_back(0x01);
    out.push_back(0x00);

    out.push_back(0x01);
    auto name = buildNameString(elementName);
    out.insert(out.end(), name.begin(), name.end());
    out.push_back(0x02);

    out.push_back(0x0C);
    out.push_back(0x01);
    putU32(out, 1);
    putU32(out, templateBodyOffset);

    for (const auto& value : substitutionValues) {
        out.insert(out.end(), value.begin(), value.end());
    }

    out.push_back(0x04);
    out.push_back(0x00);
    return out;
}

}  // namespace evtxtest
