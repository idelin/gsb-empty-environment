#pragma once

#include "ft_wlc/crypto.hpp"
#include "ft_wlc/ie.hpp"

namespace ft_wlc {

enum class MicAlgorithm {
    AesCmac128,
    HmacSha256Truncated16
};

struct FtMicInput {
    MacAddress sta;
    MacAddress ap;
    Byte transactionSequence = 4;
    ByteView rsneIe;
    ByteView mdieIe;
    ByteView ftieIe;  // Complete tagged FTIE; its MIC field is zeroed internally.
    ByteView ricIes;
};

Bytes buildFtMicSignedData(const FtMicInput& input);
Bytes computeFtMic(MicAlgorithm algorithm, ByteView kck, const FtMicInput& input);

Status verifyFtMic(MicAlgorithm algorithm,
                   ByteView kck,
                   const FtMicInput& input,
                   ByteView presentedMic);

// Transaction sequence values used by this profile's four-stage trace.
// The library keeps the sequence explicit so a host can map its frame subtype
// to the exact value required by its deployment/profile.
constexpr Byte ftMicSequenceForStage(int stage) {
    switch (stage) {
        case 3: return 6;  // Reassociation Response
        default: return 4;
    }
}

}  // namespace ft_wlc
