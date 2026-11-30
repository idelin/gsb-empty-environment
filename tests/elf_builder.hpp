#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace cet_test {

enum class ImageProfile {
    Compliant,
    MissingShstk,
    MissingIbt,
    TruncatedNote,
    MidInstructionEndbr,
    NotrackBypass,
    WxorX,
    ShadowStackWrite,
    RstorSsp,
    Wruss,
    NoteLengthWrap,
    NoteMisaligned,
    BadTarget,
};

struct BuiltImage {
    std::vector<unsigned char> bytes;
    uint64_t main_addr = 0;
    uint64_t helper_addr = 0;
    uint64_t gadget_addr = 0;
    uint64_t plt_addr = 0;
};

BuiltImage buildImage(ImageProfile profile);

}  // namespace cet_test
