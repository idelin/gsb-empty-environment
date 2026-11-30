#include "sev_snp/rmp_verify.h"

#include <functional>
#include <string>
#include <unordered_map>

namespace sev_snp {

namespace {

// 128-bit head/4K RMP layout (AMD64 APM Vol.2; 4 KiB GPA granularity):
// low  Assigned[0] PageSize[1] Immutable[2] rsvd1[3..17]
// low  GPA field[18..57] holding guest PA bits 51..12
// low  ASID low 6 bits[58..63]
// high ASID high 18 bits[0..17] VMSA[18] Validated[19] rsvd2[20..23]
// high VMPL0[24..31] VMPL1[32..39] VMPL2[40..47] VMPL3[48..55]
// high rsvd3[56..63]
constexpr std::uint64_t kAssignedBit = 1ULL << 0;
constexpr std::uint64_t kPageSizeBit = 1ULL << 1;
constexpr std::uint64_t kImmutableBit = 1ULL << 2;
constexpr std::uint64_t kGpaFieldShift = 18; // GPA[51:12] at entry 18..57
constexpr std::uint64_t kGpaFieldMask =
    ((1ULL << 58) - 1ULL) ^ ((1ULL << 18) - 1ULL); // entry bits 18..57
constexpr std::uint64_t kGpaAddressShift = 12; // field holds GPA[51:12]
constexpr std::uint64_t kLowAsidShift = 58;
constexpr std::uint64_t kLowAsidBits = 6;
constexpr std::uint64_t kLowAsidMask =
    0xFC00000000000000ULL; // low-qword bits 58..63
constexpr std::uint64_t kAsidMask = 0xFFFFFFULL; // 24-bit ASID
constexpr std::uint64_t kLowReservedMask =
    ((1ULL << 18) - 1ULL) ^ 0x7ULL; // low bits 3..17

// High qword layout.
constexpr std::uint64_t kHighAsidBits = 18;
constexpr std::uint64_t kHighAsidMask =
    (1ULL << kHighAsidBits) - 1ULL; // high bits 0..17
constexpr std::uint64_t kVmsaBit = 1ULL << 18;
constexpr std::uint64_t kValidatedBit = 1ULL << 19;
constexpr std::uint64_t kHighReservedMask =
    (0xFULL << 20) | ~((1ULL << 56) - 1ULL); // bits 20..23, 56..63
constexpr std::uint64_t kVmplFieldShift = 24; // high bytes 3..6

// Continuation entries (subpages 1..511 of a live 2MB page) only carry
// Assigned (low bit 0) and the 24-bit ASID split across the two qwords;
// every other bit is reserved.
constexpr std::uint64_t kContinuationLowValidMask =
    kAssignedBit | kLowAsidMask;
constexpr std::uint64_t kContinuationHighValidMask = kHighAsidMask;

constexpr std::uint64_t k2MAlignment =
    static_cast<std::uint64_t>(kPageSize2M) - 1ULL;
constexpr std::uint64_t k4KAlignment =
    static_cast<std::uint64_t>(kPageSize4K) - 1ULL;

std::uint64_t read_le64(const std::uint8_t* p) noexcept {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < sizeof(std::uint64_t); ++i) {
        value |= static_cast<std::uint64_t>(p[i]) << (8U * i);
    }
    return value;
}

void write_le64(std::uint8_t* p, std::uint64_t value) noexcept {
    for (std::size_t i = 0; i < sizeof(std::uint64_t); ++i) {
        p[i] = static_cast<std::uint8_t>(value >> (8U * i));
    }
}

VmplPermissions decode_vmpl(std::uint8_t byte) noexcept {
    VmplPermissions permissions;
    permissions.read = (byte & 0x1U) != 0U;
    permissions.write = (byte & 0x2U) != 0U;
    permissions.execute = (byte & 0x4U) != 0U;
    permissions.sss = (byte & 0x8U) != 0U;
    permissions.reserved_4_7 = (byte & 0xF0U) != 0U;
    return permissions;
}

std::uint8_t encode_vmpl(const VmplPermissions& permissions) noexcept {
    std::uint8_t byte = 0;
    byte = static_cast<std::uint8_t>(byte | (permissions.read ? 0x1U : 0U));
    byte = static_cast<std::uint8_t>(byte | (permissions.write ? 0x2U : 0U));
    byte = static_cast<std::uint8_t>(byte | (permissions.execute ? 0x4U : 0U));
    byte = static_cast<std::uint8_t>(byte | (permissions.sss ? 0x8U : 0U));
    byte =
        static_cast<std::uint8_t>(byte | (permissions.reserved_4_7 ? 0xF0U
                                                                   : 0U));
    return byte;
}

struct ParsedEntry {
    RmpEntry entry;
    std::uint64_t spa;
};

struct AsidGpaKey {
    std::uint32_t asid;
    std::uint64_t gpa;

    bool operator==(const AsidGpaKey& other) const noexcept {
        return asid == other.asid && gpa == other.gpa;
    }
};

struct AsidGpaHash {
    std::size_t operator()(const AsidGpaKey& key) const noexcept {
        std::hash<std::uint64_t> hasher;
        return hasher(static_cast<std::uint64_t>(key.asid)) ^
               (hasher(key.gpa) << 1U);
    }
};

struct Owner {
    std::uint32_t asid;
    std::uint64_t gpa;
    std::uint64_t spa;
};

class Verifier {
public:
    Verifier(const std::uint8_t* rmp,
             std::size_t entry_count,
             std::uint64_t base_spa,
             const std::vector<GuestMapping>* mappings,
             const VerifyConfig& config)
        : rmp_(rmp),
          entry_count_(entry_count),
          base_spa_(base_spa),
          mappings_(mappings),
          config_(config) {}

    VerifyReport run() {
        parse_all();
        verify_groups();
        verify_global_ownership();
        if (config_.cross_check_guest_mappings && mappings_ != nullptr) {
            verify_guest_mappings();
        }
        report_.assigned_frames = assigned_frames_;
        return std::move(report_);
    }

private:
    const std::uint8_t* rmp_;
    std::size_t entry_count_;
    std::uint64_t base_spa_;
    const std::vector<GuestMapping>* mappings_;
    VerifyConfig config_;
    VerifyReport report_;
    std::vector<ParsedEntry> parsed_;
    std::vector<bool> continuation_index_;
    std::size_t assigned_frames_ = 0;

    std::uint64_t spa_of(std::size_t index) const noexcept {
        return base_spa_ +
               static_cast<std::uint64_t>(index) *
                   static_cast<std::uint64_t>(kPageSize4K);
    }

    void push(ViolationCode code,
              std::size_t index,
              std::uint64_t spa,
              std::uint64_t gpa,
              std::uint32_t asid,
              std::string detail) {
        report_.violations.push_back(
            Violation{code, index, spa, gpa, asid, std::move(detail)});
    }

    void parse_all() {
        parsed_.resize(entry_count_);
        continuation_index_.assign(entry_count_, false);
        for (std::size_t i = 0; i < entry_count_; ++i) {
            const std::uint8_t* raw = rmp_ + i * kRmpEntrySize;
            parsed_[i].entry = parse_entry(raw);
            parsed_[i].spa = spa_of(i);
            if (parsed_[i].entry.assigned) {
                ++assigned_frames_;
            }
        }
    }

    void verify_vmpl(std::size_t index) {
        const ParsedEntry& parsed = parsed_[index];
        const RmpEntry& entry = parsed.entry;
        const VmplPermissions& root = entry.vmpl[0];

        for (std::size_t level = 1; level < kVmplCount; ++level) {
            const VmplPermissions& current = entry.vmpl[level];
            bool inverted = false;
            std::string over;
            if (current.write && !root.write) {
                inverted = true;
                over += " write";
            }
            if (current.execute && !root.execute) {
                inverted = true;
                over += " execute";
            }
            if (current.sss && !root.sss) {
                inverted = true;
                over += " sss";
            }
            if (inverted) {
                push(ViolationCode::kVmplInversion, index, parsed.spa,
                     entry.gpa, entry.asid,
                     "VMPL" + std::to_string(level) +
                         " exceeds VMPL0 permissions:" + over);
            }
        }

        if (entry.immutable) {
            std::string writable_levels;
            for (std::size_t level = 0; level < kVmplCount; ++level) {
                if (entry.vmpl[level].write) {
                    writable_levels += " VMPL";
                    writable_levels += std::to_string(level);
                }
            }
            if (!writable_levels.empty()) {
                push(ViolationCode::kImmutableWritable, index, parsed.spa,
                     entry.gpa, entry.asid,
                     "immutable page grants write at:" + writable_levels);
            }
        }
    }

    // Regular per-entry checks for head/4K-format entries.
    void verify_regular_entry(std::size_t index) {
        const ParsedEntry& parsed = parsed_[index];
        const RmpEntry& entry = parsed.entry;

        if (entry.reserved_bits_present) {
            push(ViolationCode::kReservedBits, index, parsed.spa, entry.gpa,
                 entry.asid, "reserved bit set in RMP entry");
        }
        if (!entry.assigned) {
            bool stale_state = entry.asid != 0U || entry.gpa != 0U ||
                               entry.validated || entry.immutable ||
                               entry.vmsa;
            for (std::size_t level = 0;
                 !stale_state && level < kVmplCount; ++level) {
                stale_state = !entry.vmpl[level].empty();
            }
            if (stale_state) {
                push(ViolationCode::kInvalidEntry, index, parsed.spa,
                     entry.gpa, entry.asid,
                     "unassigned RMP entry still carries ownership or "
                     "permission state");
            }
            return;
        }
        if (entry.page_size == RmpPageSize::k2M &&
            (index % kSubpagesPer2M) != 0U) {
            push(ViolationCode::kLargePageUnaligned, index, parsed.spa,
                 entry.gpa, entry.asid,
                 "PageSize=2MB entry is not the head of a 2MB group");
            return;
        }
        if ((entry.gpa & k4KAlignment) != 0U) {
            push(ViolationCode::kGpaAlignment, index, parsed.spa, entry.gpa,
                 entry.asid, "GPA is not 4KiB aligned");
        }
        if (entry.page_size == RmpPageSize::k2M &&
            (entry.gpa & k2MAlignment) != 0U) {
            push(ViolationCode::kGpaAlignment, index, parsed.spa, entry.gpa,
                 entry.asid, "2MB page GPA is not 2MiB aligned");
        }
        verify_vmpl(index);
    }

    void verify_groups() {
        std::size_t offset = 0;
        while (offset < entry_count_) {
            std::size_t remaining = entry_count_ - offset;
            std::size_t group_size = remaining < kSubpagesPer2M
                                         ? remaining
                                         : kSubpagesPer2M;
            verify_group(offset, group_size);
            offset += group_size;
        }
    }

    void verify_group(std::size_t base, std::size_t group_size) {
        const RmpEntry& head = parsed_[base].entry;

        if (head.assigned && head.page_size == RmpPageSize::k2M) {
            if ((base % kSubpagesPer2M) != 0U) {
                push(ViolationCode::kLargePageUnaligned, base,
                     parsed_[base].spa, head.gpa, head.asid,
                     "2MB page head is not 2MiB aligned in the RMP array");
                verify_independent_group(base, group_size);
                return;
            }
            verify_large_page_group(base, group_size);
            return;
        }
        verify_independent_group(base, group_size);
    }

    void verify_large_page_group(std::size_t base, std::size_t group_size) {
        ++report_.large_page_groups;
        const RmpEntry& head = parsed_[base].entry;

        verify_regular_entry(base);

        const std::size_t sub_count =
            group_size < kSubpagesPer2M ? group_size : kSubpagesPer2M;
        for (std::size_t sub = 1; sub < sub_count; ++sub) {
            std::size_t index = base + sub;
            const std::uint8_t* raw = rmp_ + index * kRmpEntrySize;
            std::uint64_t low = read_le64(raw);
            std::uint64_t high = read_le64(raw + sizeof(std::uint64_t));

            bool tampered =
                (low & ~kContinuationLowValidMask) != 0U ||
                (high & ~kContinuationHighValidMask) != 0U;
            bool sub_assigned = (low & kAssignedBit) != 0U;
            std::uint32_t sub_asid = static_cast<std::uint32_t>(
                ((low >> kLowAsidShift) &
                 ((1ULL << kLowAsidBits) - 1ULL)) |
                ((high & kHighAsidMask) << kLowAsidBits));
            if (sub_assigned != head.assigned || sub_asid != head.asid) {
                tampered = true;
            }
            if (tampered) {
                push(ViolationCode::kSubpageTampered, index,
                     parsed_[index].spa, head.gpa, sub_asid,
                     "2MB subpage modified without PSMASH (Assigned/ASID/"
                     "Validated or reserved field changed)");
            }
            if (sub_assigned && sub_asid != head.asid) {
                push(ViolationCode::kCrossAsidSharing, index,
                     parsed_[index].spa, head.gpa, sub_asid,
                     "2MB subpage ASID " + std::to_string(sub_asid) +
                         " differs from head ASID " +
                         std::to_string(head.asid));
            }
            continuation_index_[index] = true;
        }
    }

    // Group whose head is a 4K-format entry: either independent 4K pages or
    // the result of PSMASH (512 contiguous 4K entries inheriting one parent).
    void verify_independent_group(std::size_t base, std::size_t group_size) {
        bool smashed_shape = group_size == kSubpagesPer2M;
        const RmpEntry& head = parsed_[base].entry;
        if (smashed_shape) {
            if (!head.assigned || head.page_size != RmpPageSize::k4K) {
                smashed_shape = false;
            } else if ((head.gpa & k2MAlignment) != 0U) {
                smashed_shape = false;
            } else {
                for (std::size_t sub = 1; sub < kSubpagesPer2M; ++sub) {
                    const RmpEntry& current = parsed_[base + sub].entry;
                    if (!current.assigned ||
                        current.page_size != RmpPageSize::k4K ||
                        current.asid != head.asid) {
                        smashed_shape = false;
                        break;
                    }
                }
            }
        }

        if (!smashed_shape) {
            for (std::size_t sub = 0; sub < group_size; ++sub) {
                verify_regular_entry(base + sub);
            }
            return;
        }

        ++report_.smashed_groups;
        verify_regular_entry(base);
        for (std::size_t sub = 1; sub < kSubpagesPer2M; ++sub) {
            std::size_t index = base + sub;
            verify_regular_entry(index);

            const RmpEntry& current = parsed_[index].entry;
            std::uint64_t expected_gpa =
                head.gpa + static_cast<std::uint64_t>(sub) *
                               static_cast<std::uint64_t>(kPageSize4K);
            bool inheritance_broken = current.gpa != expected_gpa;
            if (current.validated != head.validated) {
                inheritance_broken = true;
            }
            if (current.immutable != head.immutable) {
                inheritance_broken = true;
            }
            if (inheritance_broken) {
                push(ViolationCode::kSmashedInheritance, index,
                     parsed_[index].spa, current.gpa, current.asid,
                     "post-PSMASH subpage must inherit parent ASID/Validated/"
                     "Immutable and use incrementing GPA; expected GPA " +
                         std::to_string(expected_gpa));
            }
        }
    }

    void verify_global_ownership() {
        std::unordered_map<AsidGpaKey, Owner, AsidGpaHash> gpa_owners;
        std::unordered_map<std::uint64_t, Owner> spa_owners;

        for (std::size_t index = 0; index < entry_count_; ++index) {
            if (continuation_index_[index]) {
                continue; // ownership is represented by the 2MB head
            }
            const ParsedEntry& parsed = parsed_[index];
            const RmpEntry& entry = parsed.entry;
            if (!entry.assigned) {
                continue;
            }

            std::size_t frames = entry.page_size == RmpPageSize::k2M
                                     ? kSubpagesPer2M
                                     : 1U;
            for (std::size_t frame = 0; frame < frames; ++frame) {
                std::uint64_t frame_spa =
                    parsed.spa +
                    static_cast<std::uint64_t>(frame) *
                        static_cast<std::uint64_t>(kPageSize4K);
                std::uint64_t frame_gpa =
                    entry.gpa +
                    static_cast<std::uint64_t>(frame) *
                        static_cast<std::uint64_t>(kPageSize4K);
                AsidGpaKey key{entry.asid, frame_gpa};

                auto gpa_result = gpa_owners.emplace(
                    key, Owner{entry.asid, frame_gpa, frame_spa});
                if (!gpa_result.second) {
                    const Owner& existing = gpa_result.first->second;
                    push(ViolationCode::kAliasAsidGpa, index, frame_spa,
                         frame_gpa, entry.asid,
                         "(ASID,GPA) already maps to SPA " +
                             std::to_string(existing.spa) +
                             "; alias remap of a guest page");
                }

                auto spa_result =
                    spa_owners.emplace(frame_spa,
                                       Owner{entry.asid, frame_gpa,
                                             frame_spa});
                if (!spa_result.second) {
                    const Owner& existing = spa_result.first->second;
                    ViolationCode code = existing.asid == entry.asid
                                             ? ViolationCode::kAliasAsidGpa
                                             : ViolationCode::kCrossAsidSharing;
                    push(code, index, frame_spa, frame_gpa, entry.asid,
                         "SPA " + std::to_string(frame_spa) +
                             " is already owned by ASID " +
                             std::to_string(existing.asid) + " GPA " +
                             std::to_string(existing.gpa));
                }
            }
        }
    }

    void verify_guest_mappings() {
        std::unordered_map<std::uint64_t, std::uint32_t> expected_owner;
        for (const GuestMapping& mapping : *mappings_) {
            for (std::size_t frame = 0; frame < mapping.frame_count;
                 ++frame) {
                std::uint64_t gpa =
                    mapping.base_gpa +
                    static_cast<std::uint64_t>(frame) *
                        static_cast<std::uint64_t>(kPageSize4K);
                expected_owner.emplace(gpa, mapping.asid);
            }
        }

        for (std::size_t index = 0; index < entry_count_; ++index) {
            if (continuation_index_[index]) {
                continue;
            }
            const ParsedEntry& parsed = parsed_[index];
            const RmpEntry& entry = parsed.entry;
            if (!entry.assigned) {
                continue;
            }
            std::size_t frames = entry.page_size == RmpPageSize::k2M
                                     ? kSubpagesPer2M
                                     : 1U;
            for (std::size_t frame = 0; frame < frames; ++frame) {
                std::uint64_t gpa =
                    entry.gpa +
                    static_cast<std::uint64_t>(frame) *
                        static_cast<std::uint64_t>(kPageSize4K);
                auto found = expected_owner.find(gpa);
                if (found == expected_owner.end()) {
                    push(ViolationCode::kGuestMappingMismatch, index,
                         parsed.spa, gpa, entry.asid,
                         "assigned frame has no corresponding guest mapping");
                    continue;
                }
                if (found->second != entry.asid) {
                    ViolationCode code =
                        entry.immutable
                            ? ViolationCode::kImmutableReassigned
                            : ViolationCode::kGuestMappingMismatch;
                    push(code, index, parsed.spa, gpa, entry.asid,
                         "RMP ASID " + std::to_string(entry.asid) +
                             " disagrees with guest page-table owner ASID " +
                             std::to_string(found->second));
                }
            }
        }
    }
};

} // namespace

RmpEntry parse_entry(const std::uint8_t raw[kRmpEntrySize]) {
    RmpEntry entry;
    std::uint64_t low = read_le64(raw);
    std::uint64_t high = read_le64(raw + sizeof(std::uint64_t));

    entry.assigned = (low & kAssignedBit) != 0U;
    entry.page_size = (low & kPageSizeBit) != 0U ? RmpPageSize::k2M
                                                 : RmpPageSize::k4K;
    entry.immutable = (low & kImmutableBit) != 0U;
    std::uint32_t asid_low = static_cast<std::uint32_t>(
        (low >> kLowAsidShift) &
        ((1ULL << kLowAsidBits) - 1ULL));
    std::uint32_t asid_high =
        static_cast<std::uint32_t>(high & kHighAsidMask);
    constexpr std::uint32_t kLowAsidSlotCount = 1U
                                                << kLowAsidBits;
    entry.asid =
        (asid_high * kLowAsidSlotCount + asid_low) &
        static_cast<std::uint32_t>(kAsidMask);
    entry.gpa =
        ((low & kGpaFieldMask) >> kGpaFieldShift) << kGpaAddressShift;
    entry.vmsa = (high & kVmsaBit) != 0U;
    entry.validated = (high & kValidatedBit) != 0U;

    for (std::size_t level = 0; level < kVmplCount; ++level) {
        std::uint8_t byte = static_cast<std::uint8_t>(
            (high >> (kVmplFieldShift + 8U * level)) & 0xFFULL);
        entry.vmpl[level] = decode_vmpl(byte);
    }

    entry.reserved_bits_present =
        (low & kLowReservedMask) != 0U || (high & kHighReservedMask) != 0U;
    for (const VmplPermissions& permissions : entry.vmpl) {
        if (permissions.reserved_4_7) {
            entry.reserved_bits_present = true;
        }
    }
    return entry;
}

void encode_entry(const RmpEntry& entry, std::uint8_t out[kRmpEntrySize]) {
    std::uint64_t low = 0;
    if (entry.assigned) {
        low |= kAssignedBit;
    }
    if (entry.page_size == RmpPageSize::k2M) {
        low |= kPageSizeBit;
    }
    if (entry.immutable) {
        low |= kImmutableBit;
    }
    low |= ((entry.gpa >> kGpaAddressShift) << kGpaFieldShift) &
           kGpaFieldMask;
    low |= (static_cast<std::uint64_t>(entry.asid) &
            ((1ULL << kLowAsidBits) - 1ULL))
           << kLowAsidShift;

    std::uint64_t high = 0;
    high |= static_cast<std::uint64_t>(entry.asid >> kLowAsidBits) &
            kHighAsidMask;
    if (entry.vmsa) {
        high |= kVmsaBit;
    }
    if (entry.validated) {
        high |= kValidatedBit;
    }
    for (std::size_t level = 0; level < kVmplCount; ++level) {
        high |= static_cast<std::uint64_t>(
                    encode_vmpl(entry.vmpl[level]))
                << (kVmplFieldShift + 8U * level);
    }

    write_le64(out, low);
    write_le64(out + sizeof(std::uint64_t), high);
}

VerifyReport verify_rmp(const std::uint8_t* rmp,
                        std::size_t entry_count,
                        std::uint64_t rmp_base_spa,
                        const VerifyConfig& config) {
    Verifier verifier(rmp, entry_count, rmp_base_spa, nullptr, config);
    return verifier.run();
}

VerifyReport verify_rmp(const std::uint8_t* rmp,
                        std::size_t entry_count,
                        const std::vector<GuestMapping>& guest_mappings,
                        std::uint64_t rmp_base_spa,
                        const VerifyConfig& config) {
    Verifier verifier(rmp, entry_count, rmp_base_spa, &guest_mappings,
                      config);
    return verifier.run();
}

std::size_t VerifyReport::count(ViolationCode code) const noexcept {
    std::size_t total = 0;
    for (const Violation& violation : violations) {
        if (violation.code == code) {
            ++total;
        }
    }
    return total;
}

const Violation* VerifyReport::find_first(
    ViolationCode code) const noexcept {
    for (const Violation& violation : violations) {
        if (violation.code == code) {
            return &violation;
        }
    }
    return nullptr;
}

const char* violation_name(ViolationCode code) noexcept {
    switch (code) {
    case ViolationCode::kReservedBits:
        return "ReservedBits";
    case ViolationCode::kLargePageUnaligned:
        return "LargePageUnaligned";
    case ViolationCode::kSubpageTampered:
        return "SubpageTampered";
    case ViolationCode::kSmashedInheritance:
        return "SmashedInheritance";
    case ViolationCode::kGpaAlignment:
        return "GpaAlignment";
    case ViolationCode::kInvalidEntry:
        return "InvalidEntry";
    case ViolationCode::kAliasAsidGpa:
        return "AliasAsidGpa";
    case ViolationCode::kCrossAsidSharing:
        return "CrossAsidSharing";
    case ViolationCode::kVmplInversion:
        return "VmplInversion";
    case ViolationCode::kImmutableWritable:
        return "ImmutableWritable";
    case ViolationCode::kImmutableReassigned:
        return "ImmutableReassigned";
    case ViolationCode::kGuestMappingMismatch:
        return "GuestMappingMismatch";
    }
    return "Unknown";
}

} // namespace sev_snp
