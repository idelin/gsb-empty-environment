#pragma once

#include "te_integrity/common.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace te_integrity {

struct FileSnapshot {
    std::uint64_t size = 0;
    std::uint16_t mode = 0;
    bool special_bits_known = false;
    bool owner_known = false;
    bool group_known = false;
    bool regular_file = true;
    std::string owner;
    std::string group;
    std::string sha256;
};

using FileInspector =
    std::function<Status(const std::string& canonical_path, FileSnapshot& snapshot)>;

using MetadataSupplement =
    std::function<Status(const std::string& canonical_path, FileSnapshot& snapshot)>;

FileInspector make_standard_file_inspector(MetadataSupplement supplement = {});

}
