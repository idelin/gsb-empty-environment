// SUSP (IEEE P1281) / RRIP 1.12 System Use entry parser.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "isorr/isorr.hpp"

namespace isorr {

// NM entry and SL component flag bits (RRIP 1.12 sections 4.1.4 / 4.1.5).
inline constexpr uint8_t kSuspContinue = 0x01;
inline constexpr uint8_t kSuspCurrent = 0x02;
inline constexpr uint8_t kSuspParent = 0x04;
inline constexpr uint8_t kSuspRoot = 0x08;

// Two-character SUSP signatures packed as big-endian uint16.
constexpr uint16_t sig(char a, char b) {
    return static_cast<uint16_t>((static_cast<uint16_t>(static_cast<uint8_t>(a)) << 8)
                                 | static_cast<uint8_t>(b));
}

inline constexpr uint16_t kSigSP = ('S' << 8) | 'P';
inline constexpr uint16_t kSigCE = ('C' << 8) | 'E';
inline constexpr uint16_t kSigST = ('S' << 8) | 'T';
inline constexpr uint16_t kSigER = ('E' << 8) | 'R';
inline constexpr uint16_t kSigES = ('E' << 8) | 'S';
inline constexpr uint16_t kSigPX = ('P' << 8) | 'X';
inline constexpr uint16_t kSigNM = ('N' << 8) | 'M';
inline constexpr uint16_t kSigSL = ('S' << 8) | 'L';
inline constexpr uint16_t kSigCL = ('C' << 8) | 'L';
inline constexpr uint16_t kSigPL = ('P' << 8) | 'L';
inline constexpr uint16_t kSigRE = ('R' << 8) | 'E';
inline constexpr uint16_t kSigTF = ('T' << 8) | 'F';

struct SlComponent {
    uint8_t flags = 0;
    std::string name;
};

// All Rock Ridge information recovered from one directory record's SU area.
struct SuspData {
    bool spSeen = false;
    uint8_t lenSkp = 0;

    bool hasPx = false;
    uint32_t mode = 0;
    uint32_t uid = 0;
    uint32_t gid = 0;
    uint32_t nlink = 1;

    bool hasNm = false;
    std::string nm;

    bool hasSl = false;
    std::vector<SlComponent> slComponents;
    std::string slTarget;

    bool hasCl = false;
    uint32_t clLba = 0;
    bool hasPl = false;
    uint32_t plLba = 0;
    bool hasRe = false;
};

// Parses the SU area of directory records, following CE continuation areas.
// One instance is shared by an Image so CE statistics accumulate globally.
class SuspParser {
public:
    SuspParser(const BlockDevice& device, uint32_t volumeBlocks);

    // Parses a full directory record (including any CE chains) into out.
    bool parseRecord(const uint8_t* record, uint8_t recordLen,
                     SuspData& out, std::string& err) const;

    const ReaderStats& stats() const { return stats_; }

private:
    struct CeRef {
        uint32_t lba = 0;
        uint32_t offset = 0;
        uint32_t length = 0;
    };

    bool parseArea(const uint8_t* area, uint32_t areaLen, bool allowCe,
                   SuspData& out, bool& nmOpen, bool& slOpen,
                   std::string& err) const;
    bool followCe(const CeRef& ref, SuspData& out, bool& nmOpen, bool& slOpen,
                  std::vector<CeRef>& chain, std::string& err) const;
    bool handleEntry(uint16_t signature, uint8_t entryLen, const uint8_t* body,
                     uint8_t bodyLen, SuspData& out, bool& nmOpen, bool& slOpen,
                     CeRef& ce, bool& sawCe, std::string& err) const;

    const BlockDevice& device_;
    uint32_t volumeBlocks_;
    static constexpr uint32_t kMaxCeDepth = 64;
    mutable ReaderStats stats_;
};

// Byte offset at which the SUSP area starts inside a directory record.
inline uint8_t suspAreaOffset(uint8_t fileIdLen) {
    uint8_t off = static_cast<uint8_t>(33u + fileIdLen);
    if ((off & 1u) != 0) off = static_cast<uint8_t>(off + 1u);
    return off;
}

// Reconstructs an SL target path from its decoded components.
std::string buildSlTarget(const std::vector<SlComponent>& components);

}  // namespace isorr
