#pragma once

#include "avb_audit/avb_audit.h"
#include "sha256.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace avb_audit_test {

// Big-endian serialization helpers used by the fixture and by negative
// tests that craft malformed descriptor bytes by hand.
void PutBe32(std::vector<uint8_t>* out, size_t offset, uint32_t value);
void PutBe64(std::vector<uint8_t>* out, size_t offset, uint64_t value);
void AppendBe32(std::vector<uint8_t>* out, uint32_t value);
void AppendBe64(std::vector<uint8_t>* out, uint64_t value);
void AppendBytes(std::vector<uint8_t>* out, const std::string& text);
void AppendFixedString(std::vector<uint8_t>* out, const std::string& text,
                      size_t field_size);

std::vector<uint8_t> SerializeChainDescriptor(const std::string& partition_name,
                                              uint32_t rollback_location,
                                              const std::vector<uint8_t>& key);

std::vector<uint8_t> SerializeHashDescriptor(
    const std::string& partition_name, const std::string& hash_alg,
    uint64_t image_size, const std::vector<uint8_t>& salt,
    const std::vector<uint8_t>& digest);

std::vector<uint8_t> SerializeHashtreeDescriptor(
    const std::string& partition_name, const std::string& hash_alg,
    uint32_t dm_verity_version, uint64_t image_size, uint64_t tree_offset,
    uint64_t tree_size, const std::vector<uint8_t>& salt,
    const std::vector<uint8_t>& root_digest, uint64_t flags);

std::vector<uint8_t> SerializePropertyDescriptor(const std::string& key,
                                                 const std::vector<uint8_t>& value);

std::vector<uint8_t> SerializeKernelCmdlineDescriptor(uint32_t flags,
                                                      const std::string& cmdline);

// Deterministic mock key blob (opaque to the audit library).
std::vector<uint8_t> MakeMockKey(uint32_t seed, size_t length = 48);

// Mock signature scheme: sig = SHA256(domain || key || digest(signed_data)).
// This is test-only cryptography; the library only sees the callback.
std::vector<uint8_t> MockSign(const std::vector<uint8_t>& key,
                              const std::vector<uint8_t>& signed_data);

// Callback compatible with avb_audit::SignatureVerifyCallback.
bool MockSignatureVerifier(const avb_audit::SignatureRequest& request);

// A callback that accepts every signature (used to isolate structural
// validation in negative tests).
bool AcceptAllVerifier(const avb_audit::SignatureRequest& request);

// In-memory tamper-resistant rollback slot store.
class RollbackStore {
 public:
  void Set(uint32_t location, uint64_t index);
  bool Read(uint32_t location, uint64_t* out_index) const;
  avb_audit::RollbackIndexReader Reader() const;

 private:
  std::map<uint32_t, uint64_t> slots_;
};

// In-memory partition image registry for ChainImageLoader.
class ChainImageRegistry {
 public:
  void Add(const std::string& partition_name, std::vector<uint8_t> image);
  avb_audit::ChainImageLoader Loader() const;

 private:
  std::map<std::string, std::vector<uint8_t>> images_;
};

// Builds well-formed (and, via raw descriptor overrides, malformed)
// AVB 2.0 VBMeta images with the mock signing scheme.
class VbMetaBuilder {
 public:
  struct Layout {
    size_t header_size = avb_audit::kVbMetaHeaderSize;
    size_t auth_offset = avb_audit::kVbMetaHeaderSize;
    size_t auth_size = 0;
    size_t aux_offset = 0;
    size_t aux_size = 0;
    size_t descriptors_offset_in_aux = 0;
    size_t descriptors_size = 0;
  };

  VbMetaBuilder& Major(uint32_t value) {
    major_ = value;
    return *this;
  }
  VbMetaBuilder& Minor(uint32_t value) {
    minor_ = value;
    return *this;
  }
  VbMetaBuilder& RollbackIndex(uint64_t value) {
    rollback_index_ = value;
    return *this;
  }
  VbMetaBuilder& RollbackLocation(uint32_t value) {
    rollback_location_ = value;
    return *this;
  }
  VbMetaBuilder& Flags(uint32_t value) {
    flags_ = value;
    return *this;
  }
  VbMetaBuilder& Algorithm(avb_audit::AlgorithmType value) {
    algorithm_ = value;
    return *this;
  }
  VbMetaBuilder& ReleaseString(const std::string& value) {
    release_string_ = value;
    return *this;
  }
  VbMetaBuilder& SignWith(const std::vector<uint8_t>& key) {
    signing_key_ = key;
    has_signing_key_ = true;
    return *this;
  }

  VbMetaBuilder& AddHash(const std::string& name, const std::string& alg,
                         uint64_t image_size,
                         const std::vector<uint8_t>& salt,
                         const std::vector<uint8_t>& digest);
  VbMetaBuilder& AddHashtree(const std::string& name, const std::string& alg,
                             uint32_t version, uint64_t image_size,
                             uint64_t tree_offset, uint64_t tree_size,
                             const std::vector<uint8_t>& salt,
                             const std::vector<uint8_t>& root_digest,
                             uint64_t flags = 0);
  VbMetaBuilder& AddChain(const std::string& name, uint32_t location,
                          const std::vector<uint8_t>& key);
  VbMetaBuilder& AddProperty(const std::string& key,
                             const std::vector<uint8_t>& value);
  VbMetaBuilder& AddCmdline(uint32_t flags, const std::string& cmdline);

  // Replaces the serialized descriptor list with arbitrary bytes (for
  // malformed-descriptor tests).
  VbMetaBuilder& SetRawDescriptorBlob(std::vector<uint8_t> blob) {
    raw_blob_ = std::move(blob);
    has_raw_blob_ = true;
    return *this;
  }

  std::vector<uint8_t> Build();
  const Layout& layout() const { return layout_; }

 private:
  struct DescriptorSpec {
    std::vector<uint8_t> bytes;
  };

  std::vector<DescriptorSpec> descriptors_;
  std::vector<uint8_t> raw_blob_;
  bool has_raw_blob_ = false;

  uint32_t major_ = avb_audit::kAvbRequiredMajor;
  uint32_t minor_ = avb_audit::kAvbRequiredMinor;
  uint64_t rollback_index_ = 0;
  uint32_t rollback_location_ = 1;
  uint32_t flags_ = 0;
  avb_audit::AlgorithmType algorithm_ =
      avb_audit::AlgorithmType::Sha256Rsa2048;
  std::string release_string_ = "avb-audit-test 1.0.0";
  std::vector<uint8_t> signing_key_ = MakeMockKey(0x41564230u);
  bool has_signing_key_ = true;

  Layout layout_;
};

// Convenience: deterministic 32-byte digest-like fixture values.
std::vector<uint8_t> FixtureBytes(uint8_t seed, size_t length);

}  // namespace avb_audit_test
