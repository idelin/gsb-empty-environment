// ISO 9660 directory tree parsing and POSIX path lookup.
#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "isorr/isorr.hpp"
#include "susp.hpp"

namespace isorr {

struct Extent {
    uint32_t lba = 0;
    uint32_t bytes = 0;
};

struct RawRecord {
    uint8_t flags = 0;
    uint32_t dataLba = 0;
    uint32_t dataBytes = 0;
    std::vector<Extent> extents;
    std::vector<uint8_t> body;   // Final record's full bytes (SUSP source).
    uint8_t recordLen = 0;
};

struct DirNode {
    Stat stat;
    SuspData susp;
    std::vector<Extent> extents;
    bool reHidden = false;
};

class TreeReader {
public:
    TreeReader(const BlockDevice& device);

    bool open(std::string& err);
    bool lookup(const std::string& path, DirNode& out) const;
    bool listDir(const std::string& path, std::vector<DirEntry>& out) const;
    bool readRange(const DirNode& node, uint64_t offset, uint8_t* dst,
                   uint32_t bytes, uint32_t& readBytes) const;
    const ReaderStats& suspStats() const { return readerStats_; }

    const BlockDevice& device() const { return device_; }
    const std::string& internalError() const { return lastErr_; }

private:
    struct CachedDir {
        struct CachedEntry {
            std::string name;
            DirNode node;
        };
        std::vector<CachedEntry> entries;
        std::unordered_map<std::string, size_t> index;
    };

    bool readPvd(std::string& err);
    const CachedDir* getDir(uint32_t dataLba) const;
    bool buildDir(uint32_t dataLba, CachedDir& cache) const;
    bool probeRe(uint32_t dataLba, bool& hidden) const;
    bool readRecordChain(uint32_t lba, uint32_t pos, std::vector<uint8_t>& block,
                         RawRecord& rec, uint32_t& nextLba, uint32_t& nextPos,
                         std::string& err) const;
    bool fillNode(const RawRecord& rec, DirNode& node, std::string& err) const;
    bool rootNode(DirNode& node) const;
    void syncSuspStats() const;

    const BlockDevice& device_;
    std::unique_ptr<SuspParser> suspParser_;
    uint32_t volumeBlocks_ = 0;
    uint32_t rootLba_ = 0;
    uint32_t rootBytes_ = 0;
    uint32_t pathTableL_ = 0;
    uint32_t pathTableM_ = 0;
    mutable ReaderStats readerStats_;
    mutable std::unordered_map<uint32_t, std::unique_ptr<CachedDir>> dirCache_;
    mutable std::string lastErr_;
};

std::vector<std::string> splitPath(const std::string& path);
std::string isoFallbackName(const uint8_t* id, uint8_t len);

}  // namespace isorr
