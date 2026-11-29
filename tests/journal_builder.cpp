#include "journal_builder.hpp"

#include <cstring>
#include <stdexcept>

namespace jbd2audit::testutil {
namespace {

void PutBe32At(uint8_t* block, std::size_t offset, uint32_t value) {
  block[offset] = static_cast<uint8_t>((value >> 24) & 0xFFU);
  block[offset + 1] = static_cast<uint8_t>((value >> 16) & 0xFFU);
  block[offset + 2] = static_cast<uint8_t>((value >> 8) & 0xFFU);
  block[offset + 3] = static_cast<uint8_t>(value & 0xFFU);
}

void PutBe64At(uint8_t* block, std::size_t offset, uint64_t value) {
  PutBe32At(block, offset, static_cast<uint32_t>(value >> 32));
  PutBe32At(block, offset + 4, static_cast<uint32_t>(value & 0xFFFFFFFFU));
}

void PutBe16At(uint8_t* block, std::size_t offset, uint16_t value) {
  block[offset] = static_cast<uint8_t>((value >> 8) & 0xFFU);
  block[offset + 1] = static_cast<uint8_t>(value & 0xFFU);
}

}  // namespace

JournalBuilder::JournalBuilder(uint32_t maxlen, uint32_t first, uint32_t start,
                               uint32_t first_sequence)
    : maxlen_(maxlen),
      first_(first),
      start_(start),
      next_sequence_(first_sequence),
      cursor_(start) {
  blocks_.resize(maxlen);
  for (auto& block : blocks_) {
    block.data.assign(kBlockSize, 0);
  }
  for (int i = 0; i < 16; ++i) {
    uuid_[static_cast<std::size_t>(i)] = static_cast<uint8_t>(0xA0 + i);
  }
  uuid_seed_ = Crc32C(0xFFFFFFFFU, uuid_.data(), uuid_.size());
}

uint32_t JournalBuilder::NextRing(uint32_t block) const {
  const uint32_t next = block + 1;
  return next >= maxlen_ ? first_ : next;
}

uint32_t JournalBuilder::AllocateBlock() {
  if (blocks_[cursor_].used) {
    throw std::runtime_error("journal ring exhausted while building test image");
  }
  const uint32_t allocated = cursor_;
  blocks_[allocated].used = true;
  std::fill(blocks_[allocated].data.begin(), blocks_[allocated].data.end(),
            static_cast<uint8_t>(0));
  cursor_ = NextRing(cursor_);
  return allocated;
}

void JournalBuilder::WriteHeader(Block& block, uint32_t type, uint32_t sequence) {
  PutBe32At(block.data.data(), 0, kJournalMagic);
  PutBe32At(block.data.data(), 4, type);
  PutBe32At(block.data.data(), 8, sequence);
}

void JournalBuilder::WriteTail(Block& block) {
  const uint32_t crc =
      Crc32C(uuid_seed_, block.data.data(), kBlockSize - 4U);
  PutBe32At(block.data.data(), kBlockSize - 4U, crc);
}

void JournalBuilder::AddTransaction(const BuildTransaction& txn) {
  const uint32_t sequence = next_sequence_;
  txn_start_blocks_.push_back(cursor_);
  tag_data_blocks_.emplace_back();
  descriptor_blocks_.emplace_back();
  revoke_blocks_.emplace_back();

  // Optional revoke blocks (each holds up to 125 64-bit entries).
  std::size_t revoke_left = txn.revokes.size();
  std::size_t revoke_index = 0;
  while (revoke_left > 0) {
    const uint32_t rb = AllocateBlock();
    revoke_blocks_.back().push_back(rb);
    Block& block = blocks_[rb];
    WriteHeader(block, static_cast<uint32_t>(BlockType::kRevoke), sequence);
    const std::size_t capacity = (kBlockSize - 4U - 16U) / 8U;
    const std::size_t take = std::min(capacity, revoke_left);
    const uint32_t count = static_cast<uint32_t>(16U + take * 8U);
    PutBe32At(block.data.data(), 12, count);
    for (std::size_t i = 0; i < take; ++i) {
      PutBe64At(block.data.data(), 16 + i * 8, txn.revokes[revoke_index + i]);
    }
    WriteTail(block);
    revoke_index += take;
    revoke_left -= take;
    if (revoke_left == 0) {
      break;
    }
  }

  // Descriptor blocks, each holding up to 63 tags.
  constexpr std::size_t kTagsPerDescriptor = 63;
  const std::size_t descriptor_count =
      std::max<std::size_t>(1, (txn.tags.size() + kTagsPerDescriptor - 1) /
                                    kTagsPerDescriptor);

  // All descriptor blocks are laid out contiguously first; the payload blocks
  // follow afterwards in tag order, matching the kernel layout.
  std::vector<Block*> desc_blocks;
  for (std::size_t d = 0; d < descriptor_count; ++d) {
    const uint32_t db = AllocateBlock();
    descriptor_blocks_.back().push_back(db);
    Block& desc = blocks_[db];
    WriteHeader(desc, static_cast<uint32_t>(BlockType::kDescriptor), sequence);
    desc_blocks.push_back(&desc);
  }

  std::size_t tag_index = 0;
  std::array<uint8_t, 20> seed{};
  std::memcpy(seed.data(), uuid_.data(), 16);
  PutBe32At(seed.data(), 16, sequence);
  uint32_t running_crc = Crc32C(0xFFFFFFFFU, seed.data(), seed.size());

  std::size_t desc_index = 0;
  std::size_t offset = 12;
  for (std::size_t t = 0; t < txn.tags.size(); ++t) {
    const BuildTag& build_tag = txn.tags[tag_index];
    if (t > 0 && t % kTagsPerDescriptor == 0) {
      WriteTail(*desc_blocks[desc_index]);
      ++desc_index;
      offset = 12;
    }
    Block& current_desc = *desc_blocks[desc_index];
    uint32_t data_block = 0;
    if (!build_tag.deleted) {
      if (build_tag.escape) {
        const uint32_t escape = AllocateBlock();
        Block& escape_block = blocks_[escape];
        WriteHeader(escape_block, static_cast<uint32_t>(BlockType::kDescriptor),
                    sequence);
        data_block = AllocateBlock();
      } else {
        data_block = AllocateBlock();
      }
      Block& payload = blocks_[data_block];
      for (std::size_t b = 0; b < kBlockSize; ++b) {
        payload.data[b] =
            static_cast<uint8_t>((sequence + tag_index * 7U + b * 13U) & 0xFFU);
      }
      running_crc =
          Crc32C(running_crc, payload.data.data(), payload.data.size());
      tag_data_blocks_.back().push_back(data_block);
    }

    uint16_t flags = 0;
    if (build_tag.escape) {
      flags |= kTagFlagEscape;
    }
    if (build_tag.same_uuid) {
      flags |= kTagFlagSameUuid;
    }
    if (build_tag.deleted) {
      flags |= kTagFlagDeleted;
    }
    if (tag_index + 1 == txn.tags.size()) {
      flags |= kTagFlagLastTag;
    }

    PutBe32At(current_desc.data.data(), offset,
              static_cast<uint32_t>(build_tag.target & 0xFFFFFFFFU));
    PutBe32At(current_desc.data.data(), offset + 4, static_cast<uint32_t>(flags));
    PutBe32At(current_desc.data.data(), offset + 8,
              static_cast<uint32_t>(build_tag.target >> 32));
    const uint32_t stored_crc =
        build_tag.corrupt_data_crc ? running_crc ^ 0xDEADBEEFU : running_crc;
    PutBe32At(current_desc.data.data(), offset + 12, stored_crc);
    offset += 16;
    if (!build_tag.same_uuid) {
      std::memcpy(current_desc.data.data() + offset, uuid_.data(), 16);
      offset += 16;
    }
    ++tag_index;
  }
  WriteTail(*desc_blocks.back());

  if (!txn.skip_commit) {
    const uint32_t cb = AllocateBlock();
    txn_commit_blocks_.push_back(cb);
    Block& commit = blocks_[cb];
    WriteHeader(commit, static_cast<uint32_t>(BlockType::kCommit), sequence);
    const uint32_t commit_crc =
        Crc32C(0xFFFFFFFFU, seed.data(), seed.size());
    PutBe32At(commit.data.data(), 12, commit_crc);
    const uint64_t seconds = txn.bad_commit_time ? 0U : txn.commit_seconds;
    const uint32_t nanos =
        txn.bad_commit_time ? 2'000'000'000U : txn.commit_nanoseconds;
    PutBe64At(commit.data.data(), 16, seconds);
    PutBe32At(commit.data.data(), 24, nanos);
    WriteTail(commit);
  } else {
    txn_commit_blocks_.push_back(0xFFFFFFFFU);
  }

  next_sequence_ = sequence + 1;
}

std::vector<uint8_t> JournalBuilder::Build(uint32_t feature_incompat) {
  std::vector<uint8_t> image(
      static_cast<std::size_t>(maxlen_) * kBlockSize, 0);
  for (uint32_t i = 0; i < maxlen_; ++i) {
    if (blocks_[i].used) {
      std::memcpy(image.data() + static_cast<std::size_t>(i) * kBlockSize,
                  blocks_[i].data.data(), kBlockSize);
    }
  }

  // Superblock at block 0.
  PutBe32At(image.data(), 0, kJournalMagic);
  PutBe32At(image.data(), 4, static_cast<uint32_t>(BlockType::kSuperblockV2));
  PutBe32At(image.data(), 8, 0);
  PutBe32At(image.data(), 0x0C, kBlockSize);
  PutBe32At(image.data(), 0x10, maxlen_);
  PutBe32At(image.data(), 0x14, first_);
  PutBe32At(image.data(), 0x18,
            next_sequence_ - static_cast<uint32_t>(txn_start_blocks_.size()));
  PutBe32At(image.data(), 0x1C, start_);
  PutBe32At(image.data(), 0x24, 0);  // feature_compat
  PutBe32At(image.data(), 0x28, feature_incompat);
  PutBe32At(image.data(), 0x2C, 0);  // feature_ro_compat
  std::memcpy(image.data() + 0x30, uuid_.data(), 16);
  image[0x190] = (feature_incompat & kFeatureIncompatChecksumV3) != 0 ? 3 : 0;
  if ((feature_incompat & kFeatureIncompatChecksumV3) != 0) {
    const uint32_t crc = Crc32C(0xFFFFFFFFU, image.data(), kBlockSize);
    PutBe32At(image.data(), 0x1A2, crc);
  }
  return image;
}

void JournalBuilder::PutBe32(std::vector<uint8_t>& image, uint32_t block,
                             std::size_t offset, uint32_t value) {
  const std::size_t base =
      static_cast<std::size_t>(block) * kBlockSize + offset;
  PutBe32At(image.data(), base, value);
}

void JournalBuilder::PutBe16(std::vector<uint8_t>& image, uint32_t block,
                             std::size_t offset, uint16_t value) {
  const std::size_t base =
      static_cast<std::size_t>(block) * kBlockSize + offset;
  PutBe16At(image.data(), base, value);
}

void JournalBuilder::PutByte(std::vector<uint8_t>& image, uint32_t block,
                             std::size_t offset, uint8_t value) {
  image[static_cast<std::size_t>(block) * kBlockSize + offset] = value;
}

void JournalBuilder::FlipByte(std::vector<uint8_t>& image, uint32_t block,
                              std::size_t offset) {
  uint8_t& byte =
      image[static_cast<std::size_t>(block) * kBlockSize + offset];
  byte = static_cast<uint8_t>(byte ^ 0xFFU);
}

}  // namespace jbd2audit::testutil
