#include "vbmeta_fixture.h"

#include <cstring>

namespace avb_audit_test {

namespace {

bool ConstantTimeEqualBytes(const uint8_t* a, size_t a_size,
                            const uint8_t* b, size_t b_size) {
  if (a_size != b_size) {
    return false;
  }
  uint8_t diff = 0;
  for (size_t i = 0; i < a_size; ++i) {
    diff = static_cast<uint8_t>(diff ^ a[i] ^ b[i]);
  }
  return diff == 0;
}

const char* const kMockDomain = "avb-audit-mock-signature-v1";

std::vector<uint8_t> WrapDescriptor(std::vector<uint8_t> body) {
  std::vector<uint8_t> descriptor;
  descriptor.reserve(8 + body.size());
  AppendBe64(&descriptor, static_cast<uint64_t>(body.size()));
  descriptor.insert(descriptor.end(), body.begin(), body.end());
  return descriptor;
}

size_t RoundUp64(size_t value) { return (value + 63u) & ~static_cast<size_t>(63); }

}  // namespace

void PutBe32(std::vector<uint8_t>* out, size_t offset, uint32_t value) {
  (*out)[offset] = static_cast<uint8_t>(value >> 24);
  (*out)[offset + 1] = static_cast<uint8_t>(value >> 16);
  (*out)[offset + 2] = static_cast<uint8_t>(value >> 8);
  (*out)[offset + 3] = static_cast<uint8_t>(value);
}

void PutBe64(std::vector<uint8_t>* out, size_t offset, uint64_t value) {
  for (size_t i = 0; i < 8; ++i) {
    (*out)[offset + i] = static_cast<uint8_t>((value >> (56 - 8 * i)) & 0xffu);
  }
}

void AppendBe32(std::vector<uint8_t>* out, uint32_t value) {
  out->push_back(static_cast<uint8_t>(value >> 24));
  out->push_back(static_cast<uint8_t>(value >> 16));
  out->push_back(static_cast<uint8_t>(value >> 8));
  out->push_back(static_cast<uint8_t>(value));
}

void AppendBe64(std::vector<uint8_t>* out, uint64_t value) {
  for (int i = 7; i >= 0; --i) {
    out->push_back(static_cast<uint8_t>((value >> (8 * i)) & 0xffu));
  }
}

void AppendBytes(std::vector<uint8_t>* out, const std::string& text) {
  out->insert(out->end(), text.data(), text.data() + text.size());
}

void AppendFixedString(std::vector<uint8_t>* out, const std::string& text,
                       size_t field_size) {
  const size_t write_length = std::min(text.size(), field_size - 1);
  AppendBytes(out, text.substr(0, write_length));
  out->insert(out->end(), field_size - write_length, static_cast<uint8_t>(0));
}

std::vector<uint8_t> SerializeChainDescriptor(
    const std::string& partition_name, uint32_t rollback_location,
    const std::vector<uint8_t>& key) {
  std::vector<uint8_t> body;
  AppendBe64(&body, static_cast<uint64_t>(avb_audit::DescriptorTag::ChainPartition));
  AppendBe32(&body, rollback_location);
  AppendFixedString(&body, partition_name, 32);
  AppendBe64(&body, key.size());
  body.insert(body.end(), key.begin(), key.end());
  return WrapDescriptor(std::move(body));
}

std::vector<uint8_t> SerializeHashDescriptor(
    const std::string& partition_name, const std::string& hash_alg,
    uint64_t image_size, const std::vector<uint8_t>& salt,
    const std::vector<uint8_t>& digest) {
  std::vector<uint8_t> body;
  AppendBe64(&body, static_cast<uint64_t>(avb_audit::DescriptorTag::Hash));
  AppendBe64(&body, image_size);
  AppendFixedString(&body, hash_alg, 64);
  AppendFixedString(&body, partition_name, 32);
  AppendBe64(&body, salt.size());
  body.insert(body.end(), salt.begin(), salt.end());
  AppendBe64(&body, digest.size());
  body.insert(body.end(), digest.begin(), digest.end());
  return WrapDescriptor(std::move(body));
}

std::vector<uint8_t> SerializeHashtreeDescriptor(
    const std::string& partition_name, const std::string& hash_alg,
    uint32_t dm_verity_version, uint64_t image_size, uint64_t tree_offset,
    uint64_t tree_size, const std::vector<uint8_t>& salt,
    const std::vector<uint8_t>& root_digest, uint64_t flags) {
  std::vector<uint8_t> body;
  AppendBe64(&body, static_cast<uint64_t>(avb_audit::DescriptorTag::Hashtree));
  AppendBe32(&body, dm_verity_version);
  AppendBe64(&body, image_size);
  AppendBe64(&body, tree_offset);
  AppendBe64(&body, tree_size);
  AppendFixedString(&body, hash_alg, 64);
  AppendFixedString(&body, partition_name, 32);
  AppendBe64(&body, salt.size());
  body.insert(body.end(), salt.begin(), salt.end());
  AppendBe64(&body, root_digest.size());
  body.insert(body.end(), root_digest.begin(), root_digest.end());
  AppendBe64(&body, flags);
  return WrapDescriptor(std::move(body));
}

std::vector<uint8_t> SerializePropertyDescriptor(
    const std::string& key, const std::vector<uint8_t>& value) {
  std::vector<uint8_t> body;
  AppendBe64(&body, static_cast<uint64_t>(avb_audit::DescriptorTag::Property));
  AppendBe64(&body, key.size());
  AppendBytes(&body, key);
  AppendBe64(&body, value.size());
  body.insert(body.end(), value.begin(), value.end());
  return WrapDescriptor(std::move(body));
}

std::vector<uint8_t> SerializeKernelCmdlineDescriptor(uint32_t flags,
                                                      const std::string& cmdline) {
  std::vector<uint8_t> body;
  AppendBe64(&body,
             static_cast<uint64_t>(avb_audit::DescriptorTag::KernelCmdline));
  AppendBe32(&body, flags);
  AppendBe64(&body, cmdline.size());
  AppendBytes(&body, cmdline);
  return WrapDescriptor(std::move(body));
}

std::vector<uint8_t> MakeMockKey(uint32_t seed, size_t length) {
  std::vector<uint8_t> key(length);
  uint32_t state = seed == 0 ? 0x12345678u : seed;
  for (size_t i = 0; i < length; ++i) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    key[i] = static_cast<uint8_t>(state & 0xffu);
  }
  return key;
}

std::vector<uint8_t> FixtureBytes(uint8_t seed, size_t length) {
  std::vector<uint8_t> bytes(length);
  for (size_t i = 0; i < length; ++i) {
    bytes[i] = static_cast<uint8_t>((seed + static_cast<uint32_t>(i) * 37u) &
                                   0xffu);
  }
  return bytes;
}

std::vector<uint8_t> MockSign(const std::vector<uint8_t>& key,
                              const std::vector<uint8_t>& signed_data) {
  const std::array<uint8_t, 32> digest = Sha256::Hash(signed_data);
  Sha256 hasher;
  hasher.Update(reinterpret_cast<const uint8_t*>(kMockDomain),
                std::strlen(kMockDomain));
  uint8_t key_length_bytes[8];
  for (int i = 0; i < 8; ++i) {
    key_length_bytes[i] =
        static_cast<uint8_t>(key.size() >> (56 - 8 * i));
  }
  hasher.Update(key_length_bytes, sizeof(key_length_bytes));
  hasher.Update(key);
  hasher.Update(digest.data(), digest.size());
  return DigestVector(hasher.Final());
}

bool MockSignatureVerifier(const avb_audit::SignatureRequest& request) {
  if (request.algorithm != avb_audit::AlgorithmType::Sha256Rsa2048 &&
      request.algorithm != avb_audit::AlgorithmType::Sha256Rsa4096) {
    return false;
  }
  if (request.hash.size != 32 || request.signature.size == 0 ||
      request.public_key.size == 0) {
    return false;
  }
  const std::array<uint8_t, 32> computed_hash =
      Sha256::Hash(request.signed_data.data, request.signed_data.size);
  if (!ConstantTimeEqualBytes(computed_hash.data(), computed_hash.size(),
                              request.hash.data, request.hash.size)) {
    return false;
  }
  const std::vector<uint8_t> key(request.public_key.data,
                                 request.public_key.data +
                                     request.public_key.size);
  const std::vector<uint8_t> signed_data(request.signed_data.data,
                                         request.signed_data.data +
                                             request.signed_data.size);
  const std::vector<uint8_t> expected_signature = MockSign(key, signed_data);
  return ConstantTimeEqualBytes(expected_signature.data(),
                                expected_signature.size(),
                                request.signature.data,
                                request.signature.size);
}

bool AcceptAllVerifier(const avb_audit::SignatureRequest&) { return true; }

void RollbackStore::Set(uint32_t location, uint64_t index) {
  slots_[location] = index;
}

bool RollbackStore::Read(uint32_t location, uint64_t* out_index) const {
  const auto it = slots_.find(location);
  if (it == slots_.end()) {
    return false;
  }
  if (out_index != nullptr) {
    *out_index = it->second;
  }
  return true;
}

avb_audit::RollbackIndexReader RollbackStore::Reader() const {
  return [this](uint32_t location, uint64_t* out_index) {
    return Read(location, out_index);
  };
}

void ChainImageRegistry::Add(const std::string& partition_name,
                             std::vector<uint8_t> image) {
  images_[partition_name] = std::move(image);
}

avb_audit::ChainImageLoader ChainImageRegistry::Loader() const {
  return [this](const std::string& partition_name,
                std::vector<uint8_t>* out_image) {
    const auto it = images_.find(partition_name);
    if (it == images_.end() || out_image == nullptr) {
      return false;
    }
    *out_image = it->second;
    return true;
  };
}

VbMetaBuilder& VbMetaBuilder::AddHash(
    const std::string& name, const std::string& alg, uint64_t image_size,
    const std::vector<uint8_t>& salt, const std::vector<uint8_t>& digest) {
  descriptors_.push_back(
      {SerializeHashDescriptor(name, alg, image_size, salt, digest)});
  return *this;
}

VbMetaBuilder& VbMetaBuilder::AddHashtree(
    const std::string& name, const std::string& alg, uint32_t version,
    uint64_t image_size, uint64_t tree_offset, uint64_t tree_size,
    const std::vector<uint8_t>& salt, const std::vector<uint8_t>& root_digest,
    uint64_t flags) {
  descriptors_.push_back({SerializeHashtreeDescriptor(
      name, alg, version, image_size, tree_offset, tree_size, salt,
      root_digest, flags)});
  return *this;
}

VbMetaBuilder& VbMetaBuilder::AddChain(
    const std::string& name, uint32_t location,
    const std::vector<uint8_t>& key) {
  descriptors_.push_back({SerializeChainDescriptor(name, location, key)});
  return *this;
}

VbMetaBuilder& VbMetaBuilder::AddProperty(const std::string& key,
                                          const std::vector<uint8_t>& value) {
  descriptors_.push_back({SerializePropertyDescriptor(key, value)});
  return *this;
}

VbMetaBuilder& VbMetaBuilder::AddCmdline(uint32_t flags,
                                         const std::string& cmdline) {
  descriptors_.push_back({SerializeKernelCmdlineDescriptor(flags, cmdline)});
  return *this;
}

std::vector<uint8_t> VbMetaBuilder::Build() {
  layout_ = Layout{};

  std::vector<uint8_t> descriptor_blob;
  if (has_raw_blob_) {
    descriptor_blob = raw_blob_;
  } else {
    for (const DescriptorSpec& spec : descriptors_) {
      descriptor_blob.insert(descriptor_blob.end(), spec.bytes.begin(),
                             spec.bytes.end());
    }
  }
  layout_.descriptors_size = descriptor_blob.size();
  layout_.descriptors_offset_in_aux = 0;

  const bool signed_image = algorithm_ != avb_audit::AlgorithmType::None;
  const size_t hash_length = signed_image ? 32 : 0;
  const size_t signature_length = signed_image ? 32 : 0;
  const size_t key_length = signed_image ? signing_key_.size() : 0;

  const size_t hash_offset = 0;
  const size_t signature_offset = hash_offset + hash_length;
  const size_t public_key_offset = signature_offset + signature_length;
  const size_t public_key_metadata_offset = public_key_offset + key_length;
  const size_t auth_used = public_key_metadata_offset;
  const size_t auth_size = signed_image ? RoundUp64(auth_used) : 0;
  const size_t aux_size = RoundUp64(descriptor_blob.size());

  std::vector<uint8_t> header(avb_audit::kVbMetaHeaderSize, 0);
  std::memcpy(header.data() + 0, "AVB0", 4);
  PutBe32(&header, 4, major_);
  PutBe32(&header, 8, minor_);
  PutBe64(&header, 12, auth_size);
  PutBe64(&header, 20, aux_size);
  PutBe32(&header, 28, static_cast<uint32_t>(algorithm_));
  if (signed_image) {
    PutBe64(&header, 32, hash_offset);
    PutBe64(&header, 40, hash_length);
    PutBe64(&header, 48, signature_offset);
    PutBe64(&header, 56, signature_length);
    PutBe64(&header, 64, public_key_offset);
    PutBe64(&header, 72, key_length);
    PutBe64(&header, 80, 0);
    PutBe64(&header, 88, 0);
  }
  PutBe64(&header, 96, 0);
  PutBe64(&header, 104, descriptor_blob.size());
  PutBe64(&header, 112, rollback_index_);
  PutBe32(&header, 120, flags_);
  PutBe32(&header, 124, rollback_location_);
  const size_t release_length = std::min(release_string_.size(),
                                        static_cast<size_t>(47));
  std::memcpy(header.data() + 128, release_string_.data(), release_length);

  std::vector<uint8_t> aux_block(aux_size, 0);
  std::copy(descriptor_blob.begin(), descriptor_blob.end(),
            aux_block.begin());

  std::vector<uint8_t> signed_data;
  signed_data.reserve(header.size() + aux_block.size());
  signed_data.insert(signed_data.end(), header.begin(), header.end());
  signed_data.insert(signed_data.end(), aux_block.begin(), aux_block.end());

  std::vector<uint8_t> hash_block;
  std::vector<uint8_t> signature_block;
  if (signed_image) {
    hash_block = DigestVector(Sha256::Hash(signed_data));
    signature_block = MockSign(signing_key_, signed_data);
  }

  std::vector<uint8_t> auth_block(auth_size, 0);
  if (signed_image) {
    std::copy(hash_block.begin(), hash_block.end(),
              auth_block.begin() + hash_offset);
    std::copy(signature_block.begin(), signature_block.end(),
              auth_block.begin() + signature_offset);
    std::copy(signing_key_.begin(), signing_key_.end(),
              auth_block.begin() + public_key_offset);
  }

  std::vector<uint8_t> image;
  image.reserve(header.size() + auth_block.size() + aux_block.size());
  image.insert(image.end(), header.begin(), header.end());
  image.insert(image.end(), auth_block.begin(), auth_block.end());
  image.insert(image.end(), aux_block.begin(), aux_block.end());

  layout_.auth_size = auth_size;
  layout_.aux_offset = avb_audit::kVbMetaHeaderSize + auth_size;
  layout_.aux_size = aux_size;
  return image;
}

}  // namespace avb_audit_test
