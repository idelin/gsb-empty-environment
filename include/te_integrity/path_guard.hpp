#pragma once

#include "te_integrity/common.hpp"

#include <string>
#include <string_view>

namespace te_integrity {

class PathGuard {
public:
    explicit PathGuard(std::string trusted_root = "/");

    const Status& status() const noexcept { return status_; }
    const std::string& lexical_root() const noexcept { return lexical_root_; }
    const std::string& canonical_root() const noexcept { return canonical_root_; }

    Status resolve(std::string_view path,
                   bool require_existing_regular_file,
                   std::string& canonical_path) const;

private:
    Status status_;
    std::string lexical_root_;
    std::string canonical_root_;
};

}
