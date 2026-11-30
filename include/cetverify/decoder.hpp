#pragma once

#include <cstddef>
#include <cstdint>

namespace cet {

enum class DecodeStatus {
    Ok,
    Truncated,
    InvalidEncoding,
    UnsupportedEncoding,
};

struct DecodedInsn {
    std::size_t length = 0;
    bool endbr64 = false;
    bool notrack_indirect = false;
    bool rstor_ssp = false;
    bool wrss = false;
    bool wruss = false;
};

DecodeStatus decodeInstruction(const std::uint8_t* bytes,
                               std::size_t available,
                               DecodedInsn& out);

}  // namespace cet
