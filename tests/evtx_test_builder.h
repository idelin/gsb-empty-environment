#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace evtxtest {

class ByteWriter {
public:
    std::vector<std::uint8_t> data;

    void u8(std::uint8_t value);
    void u16(std::uint16_t value);
    void u32(std::uint32_t value);
    void u64(std::uint64_t value);
    void append(const std::vector<std::uint8_t>& bytes);
    void append(const std::uint8_t* bytes, std::size_t size);
    void patchU16(std::size_t offset, std::uint16_t value);
    void patchU32(std::size_t offset, std::uint32_t value);
    void patchU64(std::size_t offset, std::uint64_t value);
    std::size_t size() const { return data.size(); }
};

std::vector<std::uint8_t> buildNameString(const std::u16string& text);
std::vector<std::uint8_t> buildSimpleFragment(const std::u16string& elementName,
                                              const std::u16string& valueText);
std::vector<std::uint8_t> buildEmptyElementFragment(const std::u16string& elementName);
std::vector<std::uint8_t> buildNestedFragment(unsigned depth);
std::vector<std::uint8_t> buildTemplateFragment(
    std::uint32_t templateBodyOffset,
    const std::u16string& elementName,
    const std::vector<std::vector<std::uint8_t>>& substitutionValues);

struct EvtxRecordSpec {
    std::uint64_t eventRecordId;
    std::uint64_t writtenTime;
    std::vector<std::uint8_t> payload;
    std::uint32_t sizeOverride = 0;
    std::uint32_t trailingSizeOverride = 0;
};

class EvtxChunkBuilder {
public:
    std::vector<EvtxRecordSpec> records;
    std::uint32_t freeSpaceOverride = 0;
    std::uint32_t eventChecksumOverride = 0xFFFFFFFFU;
    std::uint32_t headerChecksumOverride = 0xFFFFFFFFU;
    std::uint32_t firstRecordIdOverride = 0;
    std::uint32_t lastRecordIdOverride = 0;
    bool overrideRecordIds = false;

    std::vector<std::uint8_t> build() const;
};

class EvtxFileBuilder {
public:
    std::vector<EvtxChunkBuilder> chunks;
    std::uint32_t flags = 0;
    std::uint32_t numberOfChunksOverride = 0;
    std::uint32_t headerChecksumOverride = 0xFFFFFFFFU;
    std::uint64_t nextRecordIdentifier = 0;

    std::vector<std::uint8_t> build() const;
};

void flipByte(std::vector<std::uint8_t>& bytes, std::size_t offset);
void truncateTo(std::vector<std::uint8_t>& bytes, std::size_t size);

}  // namespace evtxtest
