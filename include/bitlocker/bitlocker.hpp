#ifndef BITLOCKER_CONSENSUS_BITLOCKER_HPP
#define BITLOCKER_CONSENSUS_BITLOCKER_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace bitlocker {

inline constexpr std::size_t kFveInfoHeaderSize = 64;
inline constexpr std::size_t kMetadataHeaderSize = 48;
inline constexpr std::size_t kDatumHeaderSize = 8;
inline constexpr std::size_t kSignatureSize = 8;
inline constexpr std::size_t kGuidSize = 16;
inline constexpr std::size_t kProtectionIdSize = 16;
inline constexpr std::size_t kSha256Size = 32;
inline constexpr std::size_t kNonceSize = 12;
inline constexpr std::size_t kMacSize = 16;
inline constexpr std::size_t kValidationDigestSize = 32;

// Tail consensus block uses the marker explicitly required by the format.
inline constexpr std::uint16_t kTailValidationMarker = 0xFFFF;

// The reference policy refuses deliberately weak stretch parameters. Callers may
// lower this for interoperability tests, but production mounts should use the
// real BitLocker iteration count supplied by the host policy.
inline constexpr std::uint32_t kDefaultMinStretchIterations = 1024;
inline constexpr std::size_t kDefaultMaxNestingDepth = 32;

extern const std::array<std::uint8_t, kSignatureSize> kFveSignature;

struct ByteView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;

    ByteView() = default;
    ByteView(const std::uint8_t* pointer, std::size_t length)
        : data(pointer), size(length) {}
    explicit ByteView(const std::vector<std::uint8_t>& bytes)
        : data(bytes.data()), size(bytes.size()) {}

    template <std::size_t N>
    ByteView(const std::array<std::uint8_t, N>& bytes)
        : data(bytes.data()), size(N) {}

    const std::uint8_t* begin() const { return data; }
    const std::uint8_t* end() const { return data + size; }
};

enum class Status {
    Ok = 0,
    InvalidArgument,
    MediaTooShort,
    InvalidMagic,
    InvalidVersion,
    InvalidHeaderSize,
    SizeBelowHeader,
    LayoutOverflow,
    CopyOverlap,
    TruncatedDatumHeader,
    DatumSizeBelowHeader,
    DatumOutOfBounds,
    NestingTooDeep,
    TrailingBytes,
    MalformedDatumValue,
    UnsupportedEntryType,
    UnsupportedValueType,
    UnknownAlgorithm,
    ClearKeyRejected,
    AlgorithmDowngrade,
    ValidationBlockMissing,
    ValidationDigestMismatch,
    NoValidReplica,
    GenerationRollback,
    GenerationConflict,
    WatermarkError,
    ProtectionNotFound,
    MultipleProtectors,
    MissingStretchKey,
    WeakStretchIterations,
    CryptoCallbackMissing,
    CryptoOperationFailed,
    AuthenticationFailed,
    InvalidWrappedKeyLength,
    NonceReuse,
    InternalError
};

const char* statusName(Status status);

enum class EntryType : std::uint16_t {
    Vmk = 0x0002,
    Fvek = 0x0003,
    Validation = 0x0004,
    VolumeHeaderBlock = 0x000F,
    TailValidation = kTailValidationMarker
};

enum class ValueType : std::uint16_t {
    Erased = 0x0000,
    Key = 0x0001,
    Unicode = 0x0002,
    StretchKey = 0x0003,
    UseKey = 0x0004,
    AesCcmEnc = 0x0005,
    TpmEnc = 0x0006,
    Vmk = 0x0008,
    ExternalKey = 0x0009
};

// Canonical algorithm identifiers used by this library's strict metadata
// profile. ClearKey is never accepted by the mount path.
enum class FvekAlgorithm : std::uint32_t {
    ClearKey = 0x0000,
    Aes128Ccm = 0x0001,
    Aes256Ccm = 0x0002,
    Aes128Xts = 0x0003,
    Aes256Xts = 0x0004
};

using Sha256Callback =
    std::function<bool(ByteView input, std::array<std::uint8_t, kSha256Size>& digest)>;

struct CcmRequest {
    const std::uint8_t* key = nullptr;
    std::size_t key_size = 0;

    const std::uint8_t* nonce = nullptr;
    std::size_t nonce_size = 0;

    const std::uint8_t* aad = nullptr;
    std::size_t aad_size = 0;

    const std::uint8_t* ciphertext = nullptr;
    std::size_t ciphertext_size = 0;

    const std::uint8_t* mac = nullptr;
    std::size_t mac_size = 0;
};

struct CcmOutput {
    std::vector<std::uint8_t> plaintext;
    std::array<std::uint8_t, kMacSize> computed_mac{};
    bool operation_succeeded = false;
};

// The host callback performs AES-CCM CTR decryption and returns the computed
// 16-byte tag. The library performs the final constant-time tag comparison.
using AesCcmDecryptCallback =
    std::function<bool(const CcmRequest& request, CcmOutput& output)>;

struct CryptoHost {
    Sha256Callback sha256;
    AesCcmDecryptCallback aes_ccm_decrypt;
};

class WatermarkStore {
public:
    virtual ~WatermarkStore() = default;
    virtual bool loadGeneration(std::uint64_t& generation) = 0;
    virtual bool storeGeneration(std::uint64_t generation) = 0;
};

class MemoryWatermark final : public WatermarkStore {
public:
    explicit MemoryWatermark(std::uint64_t generation = 0)
        : generation_(generation) {}

    bool loadGeneration(std::uint64_t& generation) override {
        generation = generation_;
        return true;
    }

    bool storeGeneration(std::uint64_t generation) override {
        generation_ = generation;
        return true;
    }

    std::uint64_t generation() const { return generation_; }
    void setGeneration(std::uint64_t generation) { generation_ = generation; }

private:
    std::uint64_t generation_;
};

struct FveInfoHeader {
    std::array<std::uint8_t, kSignatureSize> signature{};
    std::array<std::uint8_t, kGuidSize> volume_guid{};
    std::uint32_t next_nonce_counter = 0;
    std::array<std::uint64_t, 3> metadata_offsets{};
};

struct MetadataHeader {
    std::uint32_t size = 0;
    std::uint32_t version = 0;
    std::uint32_t header_size = 0;
    std::uint32_t copy_size = 0;
    std::uint32_t fvek_algorithm =
        static_cast<std::uint32_t>(FvekAlgorithm::Aes256Ccm);
    std::uint32_t generation = 0;
    std::uint32_t flags = 0;
};

struct Datum {
    std::uint16_t datum_size = 0;
    std::uint16_t entry_type = 0;
    std::uint16_t value_type = 0;
    std::uint16_t error_status = 0;

    // Offsets are relative to the start of the complete metadata replica.
    std::size_t header_offset_in_copy = 0;
    std::size_t value_offset_in_copy = 0;

    std::vector<std::uint8_t> value;
    std::vector<Datum> children;
};

struct DatumTree {
    std::vector<Datum> entries;
};

struct ParseOptions {
    std::size_t max_nesting_depth = kDefaultMaxNestingDepth;
};

struct ReplicaReport {
    std::size_t index = 0;
    std::uint64_t offset = 0;
    Status status = Status::Ok;
    std::string message;
    std::uint32_t generation = 0;
    bool structurally_valid = false;
    bool validation_valid = false;
    std::array<std::uint8_t, kSha256Size> validation_digest{};
    std::array<std::uint8_t, kSha256Size> content_digest{};
};

struct ConsensusResult {
    FveInfoHeader info;
    MetadataHeader metadata;
    DatumTree tree;
    ByteView replica;
    std::size_t selected_index = 0;
    std::uint64_t generation = 0;
    std::array<std::uint8_t, kSha256Size> content_digest{};
    std::vector<ReplicaReport> replicas;
};

struct UnlockRequest {
    std::array<std::uint8_t, kProtectionIdSize> protection_id{};

    // Raw bytes passed to the stretch KDF. For a BitLocker password this is
    // normally encodeUtf16Le(password); recovery keys use the host's decoded
    // recovery-key secret according to its protector policy.
    std::vector<std::uint8_t> secret;

    std::uint32_t min_stretch_iterations = kDefaultMinStretchIterations;
    std::size_t max_nesting_depth = kDefaultMaxNestingDepth;
    bool enforce_algorithm_policy = true;

    // Empty means the built-in strong algorithm allow-list.
    std::vector<std::uint32_t> allowed_fvek_algorithms;
};

struct UnlockResult {
    std::vector<std::uint8_t> volume_master_key;
    std::vector<std::uint8_t> full_volume_encryption_key;
    std::array<std::uint8_t, kProtectionIdSize> protection_id{};
    std::uint32_t generation = 0;
    std::size_t selected_copy = 0;
    std::uint32_t stretch_iterations = 0;
};

bool constantTimeEqual(const std::uint8_t* left,
                      const std::uint8_t* right,
                      std::size_t length);

std::vector<std::uint8_t> encodeUtf16Le(std::string_view text);

// Derives a 32-byte KEK with the host SHA-256 callback. The iteration count
// is enforced against minimum_iterations. The construction is a salted,
// counter-separated iterated SHA-256 stretch.
Status deriveStretchKek(ByteView secret,
                        ByteView salt,
                        std::uint32_t iterations,
                        std::uint32_t minimum_iterations,
                        const Sha256Callback& sha256,
                        std::array<std::uint8_t, kSha256Size>& kek);

class BitlockerMetadata {
public:
    explicit BitlockerMetadata(CryptoHost crypto);

    Status parseInfoHeader(ByteView media, FveInfoHeader& header,
                           std::string* error = nullptr) const;

    Status parseMetadataHeader(ByteView replica, MetadataHeader& header,
                               std::string* error = nullptr) const;

    // datum_region must point at the bytes following the 48-byte metadata
    // header and extend through metadata.size, not metadata.copy_size.
    Status parseDatumTree(ByteView datum_region,
                         DatumTree& tree,
                         const ParseOptions& options = {},
                         std::string* error = nullptr) const;

    Status validateLayout(ByteView media,
                          const FveInfoHeader& info,
                          const std::array<MetadataHeader, 3>& headers,
                          std::string* error = nullptr) const;

    Status resolveConsensus(ByteView media,
                           WatermarkStore* watermark,
                           ConsensusResult& result,
                           std::string* error = nullptr) const;

    Status unlock(ByteView media,
                  const UnlockRequest& request,
                  WatermarkStore* watermark,
                  UnlockResult& result,
                  std::string* error = nullptr) const;

    const CryptoHost& crypto() const { return crypto_; }

private:
    CryptoHost crypto_;
};

}  // namespace bitlocker

#endif
