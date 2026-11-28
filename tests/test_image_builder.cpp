#include "test_image_builder.h"

namespace macho_audit_test {

void ImageBuilder::build() {
  const uint32_t align = arm64_ ? 4u : 2u;
  head_pad_ = align;
  function_offsets_.clear();
  function_offsets_.push_back(head_pad_);
  function_offsets_.push_back(head_pad_ + align * 4u);
  function_offsets_.push_back(head_pad_ + align * 8u);

  buf_.reserve(static_cast<std::size_t>(linkedit_file()) + 0x2000u);
  put_u32(MH_MAGIC_64);
  put_u32(cfg_.cpu_type);
  put_u32(arm64_ ? 0x00000001u : 0x00000003u);
  put_u32(MH_EXECUTE);
  put_u32(0u); // ncmds (patched)
  put_u32(0u); // sizeofcmds (patched)
  put_u32(0u); // flags
  put_u32(0u); // reserved

  const std::size_t ncmds_slot = 16u;
  const std::size_t sizeofcmds_slot = 20u;
  const std::size_t cmds_start = buf_.size();
  uint32_t ncmds = 0u;

  // __TEXT segment with one __text section.
  put_u32(LC_SEGMENT_64);
  put_u32(72u + 80u);
  put_name("__TEXT");
  put_u64(TEXT_VM);
  put_u64(cfg_.text_size);
  put_u64(TEXT_FILE);
  put_u64(cfg_.text_size);
  put_u32(VM_PROT_R | VM_PROT_X);
  put_u32(VM_PROT_R | VM_PROT_X);
  put_u32(1u);
  put_u32(0u);
  put_name("__text");
  put_name("__TEXT");
  put_u64(TEXT_VM + head_pad_);
  put_u64(static_cast<uint64_t>(SECTION_CODE_SIZE));
  put_u32(static_cast<uint32_t>(TEXT_FILE + head_pad_));
  put_u32(0u);
  put_u32(0u);
  put_u32(0u);
  put_u32(S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
  put_u32(0u);
  put_u32(0u);
  put_u32(0u);
  ++ncmds;

  // __DATA segment with a zerofill __data section.
  if (cfg_.include_data_segment) {
    put_u32(LC_SEGMENT_64);
    put_u32(72u + 80u);
    put_name("__DATA");
    put_u64(TEXT_VM + cfg_.text_size);
    put_u64(PAGE);
    put_u64(TEXT_FILE + cfg_.text_size);
    put_u64(0u);
    put_u32(VM_PROT_R | VM_PROT_W);
    put_u32(VM_PROT_R | VM_PROT_W);
    put_u32(1u);
    put_u32(0u);
    put_name("__data");
    put_name("__DATA");
    put_u64(TEXT_VM + cfg_.text_size);
    put_u64(PAGE);
    put_u32(0u);
    put_u32(0u);
    put_u32(0u);
    put_u32(0u);
    put_u32(S_ZEROFILL);
    put_u32(0u);
    put_u32(0u);
    put_u32(0u);
    ++ncmds;
  }

  // __LINKEDIT segment.
  put_u32(LC_SEGMENT_64);
  put_u32(72u);
  put_name("__LINKEDIT");
  put_u64(TEXT_VM + cfg_.text_size +
          (cfg_.include_data_segment ? PAGE : 0ull));
  put_u64(PAGE);
  put_u64(linkedit_file());
  put_u64(PAGE);
  put_u32(VM_PROT_R);
  put_u32(VM_PROT_R);
  put_u32(0u);
  put_u32(0u);
  ++ncmds;

  // LC_MAIN.
  if (cfg_.include_main) {
    put_u32(LC_MAIN);
    put_u32(24u);
    main_entryoff_slot_ = buf_.size();
    put_u64(function_offsets_[0]);
    put_u64(0u);
    ++ncmds;
  }

  // LC_ENCRYPTION_INFO_64.
  if (cfg_.include_encryption) {
    put_u32(LC_ENCRYPTION_INFO_64);
    put_u32(24u);
    put_u32(cfg_.cryptoff);
    put_u32(cfg_.cryptsize);
    put_u32(cfg_.cryptid);
    put_u32(0u);
    ++ncmds;
  }

  // LC_DATA_IN_CODE (payload filled later).
  if (cfg_.include_dice) {
    put_u32(LC_DATA_IN_CODE);
    put_u32(16u);
    dice_dataoff_slot_ = buf_.size();
    put_u32(0u);
    dice_datasize_slot_ = buf_.size();
    put_u32(static_cast<uint32_t>(cfg_.dice_blob.size()));
    ++ncmds;
  }

  // LC_FUNCTION_STARTS (payload filled later).
  if (cfg_.include_function_starts) {
    put_u32(LC_FUNCTION_STARTS);
    put_u32(16u);
    fs_dataoff_slot_ = buf_.size();
    put_u32(0u);
    fs_datasize_slot_ = buf_.size();
    put_u32(0u);
    ++ncmds;
  }

  const std::size_t cmds_end = buf_.size();
  patch_u32(ncmds_slot, ncmds);
  patch_u32(sizeofcmds_slot, static_cast<uint32_t>(cmds_end - cmds_start));

  // __TEXT file region: fill with architecture NOPs, then real instruction
  // words at the function boundaries.
  pad_to(static_cast<std::size_t>(TEXT_FILE));
  const std::size_t text_region = buf_.size();
  for (uint32_t i = 0; i < cfg_.text_size; ++i) {
    buf_.push_back(0u);
  }
  for (std::size_t i = 0; i < cfg_.text_size; i += arm64_ ? 4u : 2u) {
    if (arm64_) {
      buf_[text_region + i] = 0x1fu;
      buf_[text_region + i + 1u] = 0x20u;
      buf_[text_region + i + 2u] = 0x03u;
      buf_[text_region + i + 3u] = 0xd5u;
    } else {
      buf_[text_region + i] = 0x90u;
      if (i + 1u < cfg_.text_size) {
        buf_[text_region + i + 1u] = 0x90u;
      }
    }
  }
  // Mark function starts with distinct but valid instruction bytes.
  for (uint32_t off : function_offsets_) {
    const std::size_t p = text_region + off;
    if (arm64_) {
      buf_[p] = 0x00u;
      buf_[p + 1u] = 0x00u;
      buf_[p + 2u] = 0x00u;
      buf_[p + 3u] = 0x94u; // BL
    } else {
      buf_[p] = 0x55u; // push rbp
      buf_[p + 1u] = 0x48u;
    }
  }

  // __DATA region (zero-filled, no file backing for zerofill, but reserve the
  // file page so linkedit offsets stay page-aligned).
  if (cfg_.include_data_segment) {
    for (uint64_t i = 0; i < PAGE; ++i) {
      buf_.push_back(0u);
    }
  }

  // __LINKEDIT payloads.
  pad_to(static_cast<std::size_t>(linkedit_file()));

  if (cfg_.include_dice) {
    dice_payload_ = buf_.size();
    for (uint8_t byte : cfg_.dice_blob) {
      buf_.push_back(byte);
    }
    while ((buf_.size() % 8u) != 0u) {
      buf_.push_back(0u);
    }
    patch_u32(dice_dataoff_slot_, static_cast<uint32_t>(dice_payload_));
    patch_u32(dice_datasize_slot_,
              static_cast<uint32_t>(cfg_.dice_blob.size()));
  }

  if (cfg_.include_function_starts) {
    fs_payload_ = buf_.size();
    if (!cfg_.fs_blob.empty()) {
      for (uint8_t byte : cfg_.fs_blob) {
        buf_.push_back(byte);
      }
    } else {
      uint32_t previous = 0u;
      for (uint32_t off : function_offsets_) {
        const uint32_t delta = off - previous;
        for (uint8_t byte : uleb(delta)) {
          buf_.push_back(byte);
        }
        previous = off;
      }
      buf_.push_back(0u); // zero terminator
    }
    patch_u32(fs_dataoff_slot_, static_cast<uint32_t>(fs_payload_));
    patch_u32(fs_datasize_slot_,
              static_cast<uint32_t>(buf_.size() - fs_payload_));
  }

  // Pad the linkedit page so segment ranges stay inside the file.
  while (buf_.size() < static_cast<std::size_t>(linkedit_file()) + PAGE) {
    buf_.push_back(0u);
  }
}

} // namespace macho_audit_test
