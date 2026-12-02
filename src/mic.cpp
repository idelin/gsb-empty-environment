#include "ft_wlc/mic.hpp"

#include <algorithm>
#include <stdexcept>

namespace ft_wlc {

Bytes buildFtMicSignedData(const FtMicInput& input) {
    Bytes ftieWithoutMic = toBytes(input.ftieIe);
    // The MIC field lives at FTIE payload offset 2, i.e. complete tagged
    // IE offset 4 after Element ID and Length.
    if (ftieWithoutMic.size() >= 20 && ftieWithoutMic[0] == kIeIdFtie) {
        std::fill(ftieWithoutMic.begin() + 4, ftieWithoutMic.begin() + 4 + kMicLength, 0);
    }

    Bytes sequence(1, input.transactionSequence);
    return concatBytes({
        ByteView(input.sta.octets),
        ByteView(input.ap.octets),
        ByteView(sequence),
        input.rsneIe,
        input.mdieIe,
        ByteView(ftieWithoutMic),
        input.ricIes
    });
}

Bytes computeFtMic(MicAlgorithm algorithm, ByteView kck, const FtMicInput& input) {
    const Bytes signedData = buildFtMicSignedData(input);
    switch (algorithm) {
        case MicAlgorithm::AesCmac128:
            if (kck.size() < 16) {
                throw std::invalid_argument("AES-CMAC FT MIC requires a 16-byte KCK");
            }
            return aes128Cmac(kck.subspan(0, 16), ByteView(signedData));
        case MicAlgorithm::HmacSha256Truncated16:
            return hmacSha256TruncatedMic(kck, ByteView(signedData), kMicLength);
    }
    throw std::invalid_argument("Unknown FT MIC algorithm");
}

Status verifyFtMic(MicAlgorithm algorithm,
                   ByteView kck,
                   const FtMicInput& input,
                   ByteView presentedMic) {
    if (presentedMic.size() != kMicLength) {
        return failStatus(ErrorCode::InvalidFtie, "FT MIC must be 16 bytes");
    }
    Bytes expected;
    try {
        expected = computeFtMic(algorithm, kck, input);
    } catch (const std::invalid_argument& error) {
        return failStatus(ErrorCode::UnsupportedMicAlgorithm, error.what());
    }
    if (!constantTimeEqual(expected, presentedMic)) {
        return failStatus(ErrorCode::MicVerificationFailed, "FTIE MIC mismatch");
    }
    return okStatus();
}

}  // namespace ft_wlc
