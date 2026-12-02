#include "u2f/u2f.hpp"

namespace u2f {

void append_bytes(std::vector<uint8_t>& output, const uint8_t* data, std::size_t size) {
    if (data == nullptr || size == 0) {
        return;
    }
    output.insert(output.end(), data, data + size);
}

} // namespace u2f
