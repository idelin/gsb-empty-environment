#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "spdmv/endian.hpp"
#include "spdmv/error.hpp"
#include "spdmv/hash.hpp"

namespace spdmv {

// Named SPDM transcript streams maintained by the verification session.
//
//   VCA : GET_VERSION/VERSION + GET_CAPABILITIES/CAPABILITIES +
//         NEGOTIATE_ALGORITHMS/ALGORITHMS raw bytes.
//   M1  : VCA plus the CHALLENGE/CHALLENGE_AUTH (signature domain stripped)
//         attestation transcript covered by the CHALLENGE_AUTH signature.
//   M2  : challenge-stage segment (CHALLENGE request + CHALLENGE_AUTH body).
//   L1  : VCA plus GET_MEASUREMENTS request and MEASUREMENTS response with
//         the trailing signature domain stripped -- the data signed by the
//         device measurement signature.
//   L2  : the concatenated DMTF measurement-block record (block headers and
//         values, signature excluded) -- the measurement summary bound into
//         KEY_EXCHANGE.
//   Th1 : VCA + measurement exchange + KEY_EXCHANGE request + KEY_EXCHANGE_RSP
//         with its trailing signature stripped.
//   Th2 : Th1 plus FINISH request and FINISH_RSP verification-data-stripped
//         body.
enum class TranscriptStream {
    Vca,
    M1,
    M2,
    L1,
    L2,
    Th1,
    Th2,
};

constexpr size_t TH_CONTEXT_PREFIX_SIZE = 64;
constexpr uint8_t TH_CONTEXT_FRAME_VERSION = 1;
constexpr uint8_t TH_STAGE_1 = 1;
constexpr uint8_t TH_STAGE_2 = 2;

// Build the deterministic 64-byte TH context prefix:
//   [0..3]   magic "SPDM"
//   [4]      context frame version (1)
//   [5]      negotiated SPDM version byte (e.g. 0x12)
//   [6]      stage tag (TH_STAGE_1 / TH_STAGE_2)
//   [7]      hash algorithm id (HashAlgo ordinal: 0=SHA-256, 1=SHA-384)
//   [8..63]  ASCII label, NUL-padded to exactly 56 bytes.
// The fixed width and NUL padding give unambiguous domain separation and
// bind the protocol version, stage and hash choice into the TH digest.
Status makeThContextPrefix(HashAlgo algo, uint8_t spdmVersion, uint8_t stage,
                           const std::string& label, Bytes& out);

const char* defaultTh1Label();
const char* defaultTh2Label();

// Incremental transcript assembler.  Every appended message chunk is retained
// as a boundary-preserving fragment and re-fed through the caller-injected
// HashApi when a digest is requested, so the callback sees a true
// init/update/final incremental hash over the exact assembled byte sequence.
class Transcript {
public:
    Transcript();
    Transcript(const HashApi& api, HashAlgo algo);

    void setHashApi(const HashApi& api, HashAlgo algo);
    HashAlgo algo() const { return algo_; }
    size_t digestSize() const { return hashDigestSize(algo_); }

    void append(TranscriptStream stream, const uint8_t* data, size_t length);
    void append(TranscriptStream stream, const Bytes& data);

    size_t chunkCount(TranscriptStream stream) const;
    size_t byteSize(TranscriptStream stream) const;
    void clear();

    // Raw transcript digest (canonical DSP0274 message concatenation).
    Bytes digest(TranscriptStream stream) const;

    // Digest of prefix followed by the stream chunks.
    Bytes digestWithPrefix(TranscriptStream stream,
                           const uint8_t* prefix, size_t prefixLength) const;

    // TH1/TH2 digest including the mandatory 64-byte context frame.
    Status thDigest(uint8_t spdmVersion, uint8_t stage, Bytes& out,
                    const std::string& label = {}) const;

private:
    const HashApi* api_ = nullptr;
    HashAlgo algo_ = HashAlgo::Sha256;
    std::map<TranscriptStream, std::vector<Bytes>> chunks_;
};

}  // namespace spdmv
