#pragma once

#include "aries/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace aries {

// Raw fixed-size page file: page id P occupies bytes [P*kPageSize,
// (P+1)*kPageSize). Writes are full-page pwrite() calls and are optionally
// fsynced.
class PageFile {
public:
    PageFile(std::string path, bool fsync);
    ~PageFile();

    PageFile(const PageFile&) = delete;
    PageFile& operator=(const PageFile&) = delete;

    bool exists(PageId page_id) const;
    uint64_t pageCount() const;

    std::vector<uint8_t> read(PageId page_id) const;
    std::optional<std::vector<uint8_t>> tryRead(PageId page_id) const;
    void write(PageId page_id, const std::vector<uint8_t>& bytes);
    void sync();

    const std::string& path() const noexcept { return path_; }

private:
    std::string path_;
    bool fsync_;
    int fd_ = -1;
};

}  // namespace aries
