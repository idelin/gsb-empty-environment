#include "emv/types.hpp"

#include <algorithm>
#include <sstream>

namespace emv {

Bytes concat(std::initializer_list<const Bytes*> parts) {
    std::size_t total = 0;
    for (const Bytes* part : parts) {
        if (part != nullptr) {
            total += part->size();
        }
    }
    Bytes result;
    result.reserve(total);
    for (const Bytes* part : parts) {
        if (part != nullptr) {
            result.insert(result.end(), part->begin(), part->end());
        }
    }
    return result;
}

Bytes concat(const Bytes& first, const Bytes& second) {
    return concat({&first, &second});
}

bool contains_subsequence(const Bytes& haystack, const Bytes& needle) {
    if (needle.empty()) {
        return true;
    }
    auto it = std::search(haystack.begin(), haystack.end(),
                          needle.begin(), needle.end());
    return it != haystack.end();
}

bool constant_time_equal(const Bytes& first, const Bytes& second) noexcept {
    if (first.size() != second.size()) {
        return false;
    }
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < first.size(); ++i) {
        difference = static_cast<std::uint8_t>(
            difference | (first[i] ^ second[i]));
    }
    return difference == 0;
}

std::string hex(const Bytes& value) {
    std::ostringstream out;
    out << std::hex << std::uppercase;
    for (std::uint8_t byte : value) {
        out.width(2);
        out.fill('0');
        out << static_cast<unsigned int>(byte);
    }
    return out.str();
}

}  // namespace emv
