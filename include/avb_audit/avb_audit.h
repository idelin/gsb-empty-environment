// SPDX-License-Identifier: MIT
//
// avb_audit - strict AVB 2.0 VBMeta binary metadata audit library.
//
// Pure C++17 standard library. The library parses the raw VBMeta byte
// stream (256-byte big-endian AvbVBMetaImageHeader, authentication and
// auxiliary blocks, TLV descriptors) and performs the security policy
// checks required by a bootloader audit host:
//
//   * header magic/version/size/alignment/overflow/bounds validation
//   * caller-injected signature verification (crypto stays outside)
//   * recursive chain-partition verification with exact key pinning
//   * rollback_index_location range/uniqueness and monotonic slots
//   * LOCKED-state disable-flag rejection
//   * chain cycle and nesting-depth rejection
//   * hashtree/hash salt and digest bounds plus descriptor padding checks
//
// The library never performs cryptographic operations itself; the host
// supplies SignatureVerifyCallback, ChainImageLoader and the rollback
// slot reader.

#ifndef AVB_AUDIT_AVB_AUDIT_H
#define AVB_AUDIT_AVB_AUDIT_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace avb_audit {

// On-disk constants from the AVB 2.0 specification.
constexpr uint32_t kVbMetaHeaderSize = 256;
constexpr uint32_t kBlockAlignment = 64;
constexpr uint32_t kAvbRequiredMajor = 1;
constexpr uint32_t kAvbRequiredMinor = 0;

// Audit policy (stricter than upstream libavb): rollback slot locations
// assigned to VBMeta levels/chain edges must be in [1, 31].
constexpr uint32_t kMinRollbackLocation = 1;
constexpr uint32_t kMaxRollbackLocation = 31;

// Default safety cap for recursive chain nesting (root image is depth 0).
constexpr uint32_t kDefaultMaxChainDepth = 8;

enum class BootState : uint8_t {
  Locked = 0,
  Unlocked = 1,
};

// Mirrors AvbAlgorithmType in avb_vbmeta_image.h.
enum class AlgorithmType : uint32_t {
  None = 0,
  Sha256Rsa2048 = 1,
  Sha256Rsa4096 = 2,
  Sha512Rsa2048 = 3,
  Sha512Rsa4096 = 4,
};

// Mirrors AvbVBMetaImageFlags.
enum class VbMetaFlag : uint32_t {
  VerificationDisabled = 1u << 0,
  HashtreeDisabled = 1u << 1,
};

// Mirrors AvbDescriptorTag.
enum class DescriptorTag : uint64_t {
  Property = 0,
  Hashtree = 1,
  Hash = 2,
  ChainPartition = 3,
  KernelCmdline = 4,
};

enum class AuditError {
  Ok = 0,
  NullData,
  ImageTooShort,
  BadMagic,
  UnsupportedVersion,
  BlockSizeNotAligned,
  BlockSizeOverflow,
  BadAlgorithmType,
  BadFlags,
  HeaderFieldOutOfBounds,
  AuthBlockInconsistent,
  DescriptorRegionOutOfBounds,
  DescriptorTruncated,
  UnknownDescriptorTag,
  MalformedDescriptor,
  DescriptorPaddingInvalid,
  HashDescriptorInvalid,
  HashtreeBounds,
  ChainKeyMismatch,
  ChainImageUnavailable,
  ChainCycleDetected,
  ChainDepthExceeded,
  RollbackLocationInvalid,
  DuplicateRollbackLocation,
  RollbackIndexTooLow,
  LockedVerificationDisabled,
  LockedHashtreeDisabled,
  SignatureVerifierMissing,
  SignatureVerificationFailed,
  RootKeyMismatch,
  CallbackError,
};

// Human-readable name for an error code (never null).
const char* ErrorCodeName(AuditError error);

// Non-owning byte range. The referenced memory must stay valid for the
// duration of the call that receives the span.
struct ByteSpan {
  const uint8_t* data = nullptr;
  size_t size = 0;
};

// Everything the injected signature verifier needs.
//
// signed_data is the exact byte range covered by the AVB signature:
// the 256-byte header followed by the whole auxiliary data block
// (including its 64-byte alignment padding), assembled as one contiguous
// canonical message even though the authentication block is stored
// between the header and the auxiliary block on disk. public_key/hash/
// signature are the regions declared by the header offsets inside the
// authentication data block.
struct SignatureRequest {
  AlgorithmType algorithm = AlgorithmType::None;
  ByteSpan public_key;
  ByteSpan hash;
  ByteSpan signature;
  ByteSpan signed_data;
};

using SignatureVerifyCallback = std::function<bool(const SignatureRequest&)>;

// Loads the raw VBMeta image of a chained partition. The host reads the
// named partition (or any tamper-resistant backing store) and returns the
// complete image bytes. Returning false or an empty vector aborts audit.
using ChainImageLoader =
    std::function<bool(const std::string& partition_name,
                       std::vector<uint8_t>* out_image)>;

// Reads the monotonic anti-rollback value stored in tamper-resistant
// storage (RPMB/TEE/fuse) for one slot location. Return false when the
// slot has no stored value; the audit treats that as zero.
using RollbackIndexReader =
    std::function<bool(uint32_t location, uint64_t* out_index)>;

struct AuditOptions {
  BootState boot_state = BootState::Locked;

  // Maximum number of chain edges below the root image.
  uint32_t max_chain_depth = kDefaultMaxChainDepth;

  // Logical name of the root VBMeta partition used for cycle detection
  // (the chain loader is keyed by descriptor partition names).
  std::string root_partition_name = "vbmeta";

  SignatureVerifyCallback verify_signature;
  ChainImageLoader load_chain_image;
  RollbackIndexReader read_rollback_index;

  // Optional pinned root public key. When non-null/non-empty and the root
  // image uses a real algorithm, the authentication-block public key must
  // be byte-for-byte equal to this span.
  const uint8_t* expected_root_key = nullptr;
  size_t expected_root_key_size = 0;

  // When true (default), every byte outside the declared descriptor
  // region inside the auxiliary block and every gap inside the
  // authentication block must be zero padding.
  bool enforce_strict_padding = true;
};

// Parsed AvbVBMetaImageHeader (all integers host-order).
struct HeaderInfo {
  std::string magic;
  uint32_t required_major = 0;
  uint32_t required_minor = 0;
  uint64_t auth_block_size = 0;
  uint64_t aux_block_size = 0;
  AlgorithmType algorithm = AlgorithmType::None;
  uint64_t hash_offset = 0;
  uint64_t hash_size = 0;
  uint64_t signature_offset = 0;
  uint64_t signature_size = 0;
  uint64_t public_key_offset = 0;
  uint64_t public_key_size = 0;
  uint64_t public_key_metadata_offset = 0;
  uint64_t public_key_metadata_size = 0;
  uint64_t descriptors_offset = 0;
  uint64_t descriptors_size = 0;
  uint64_t rollback_index = 0;
  uint32_t flags = 0;
  uint32_t rollback_location = 0;
  std::string release_string;
};

struct ChainDescriptorInfo {
  std::string partition_name;
  uint32_t rollback_location = 0;
  std::vector<uint8_t> public_key;
};

struct HashDescriptorInfo {
  std::string partition_name;
  std::string hash_alg;
  uint64_t image_size = 0;
  std::vector<uint8_t> salt;
  std::vector<uint8_t> digest;
};

struct HashtreeDescriptorInfo {
  std::string partition_name;
  std::string hash_alg;
  uint32_t dm_verity_version = 0;
  uint64_t image_size = 0;
  uint64_t tree_offset = 0;
  uint64_t tree_size = 0;
  std::vector<uint8_t> salt;
  std::vector<uint8_t> root_digest;
  uint64_t flags = 0;
};

struct PropertyDescriptorInfo {
  std::string key;
  std::vector<uint8_t> value;
};

struct KernelCmdlineDescriptorInfo {
  uint32_t flags = 0;
  std::string cmdline;
};

struct DescriptorInfo {
  DescriptorTag tag = DescriptorTag::Property;
  size_t offset_in_aux = 0;  // descriptor start offset within aux block
  size_t total_size = 0;     // 8 + num_bytes_following
  ChainDescriptorInfo chain;
  HashDescriptorInfo hash;
  HashtreeDescriptorInfo hashtree;
  PropertyDescriptorInfo property;
  KernelCmdlineDescriptorInfo cmdline;
};

// One verified VBMeta image in the chain tree (root first, depth-first).
struct LevelReport {
  std::string partition_name;  // "" only if root_partition_name override empty
  uint32_t depth = 0;
  HeaderInfo header;
  std::vector<DescriptorInfo> descriptors;
  uint64_t stored_rollback_index = 0;
  bool rollback_slot_present = false;
};

struct AuditReport {
  bool ok = false;
  AuditError error = AuditError::Ok;
  std::string error_message;

  // All verified levels, in pre-order traversal order.
  std::vector<LevelReport> levels;

  // Rollback slot locations occupied across the whole tree.
  std::vector<uint32_t> used_rollback_locations;

  // Partition names of every visited VBMeta level in depth-first order
  // (root first). On failure the list ends at the level/edge where audit
  // stopped; cycle diagnostics use the active ancestor stack internally.
  std::vector<std::string> chain_path;
};

// Audit a raw root VBMeta image and recursively verify every chained
// partition reachable through ChainPartition descriptors. The input
// buffer must remain valid for the duration of the call.
AuditReport AuditVbMeta(const uint8_t* data, size_t size,
                        const AuditOptions& options);

// Convenience overload for an owned byte vector.
AuditReport AuditVbMeta(const std::vector<uint8_t>& image,
                        const AuditOptions& options);

}  // namespace avb_audit

#endif  // AVB_AUDIT_AVB_AUDIT_H
