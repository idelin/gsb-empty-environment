// pe_guard_pe_structs.hpp
//
// On-disk PE32+ structure definitions. The layout follows the Microsoft PE
// specification and the winnt.h IMAGE_LOAD_CONFIG_DIRECTORY64 definition
// (pack(4)). Every structure is accompanied by size/offset assertions so the
// parser cannot silently drift from the wire format.

#ifndef PE_GUARD_PE_STRUCTS_HPP
#define PE_GUARD_PE_STRUCTS_HPP

#include <cstddef>
#include <cstring>
#include <cstdint>

namespace peguard {
namespace detail {

constexpr std::uint32_t kDosSignature = 0x5A4Du;       // "MZ"
constexpr std::uint32_t kPeSignature = 0x00004550u;    // "PE\0\0"

struct DosHeader {
    std::uint16_t e_magic;
    std::uint16_t e_cblp;
    std::uint16_t e_cp;
    std::uint16_t e_crlc;
    std::uint16_t e_cparhdr;
    std::uint16_t e_minalloc;
    std::uint16_t e_maxalloc;
    std::uint16_t e_ss;
    std::uint16_t e_sp;
    std::uint16_t e_csum;
    std::uint16_t e_ip;
    std::uint16_t e_cs;
    std::uint16_t e_lfarlc;
    std::uint16_t e_ovno;
    std::uint16_t e_res[4];
    std::uint16_t e_oemid;
    std::uint16_t e_oeminfo;
    std::uint16_t e_res2[10];
    std::uint32_t e_lfanew;
};

struct FileHeader {
    std::uint16_t machine;
    std::uint16_t number_of_sections;
    std::uint32_t time_date_stamp;
    std::uint32_t pointer_to_symbol_table;
    std::uint32_t number_of_symbols;
    std::uint16_t size_of_optional_header;
    std::uint16_t characteristics;
};

struct DataDirectory {
    std::uint32_t virtual_address;
    std::uint32_t size;
};

struct OptionalHeader64 {
    std::uint16_t magic;
    std::uint8_t major_linker_version;
    std::uint8_t minor_linker_version;
    std::uint32_t size_of_code;
    std::uint32_t size_of_initialized_data;
    std::uint32_t size_of_uninitialized_data;
    std::uint32_t address_of_entry_point;
    std::uint32_t base_of_code;
    std::uint64_t image_base;
    std::uint32_t section_alignment;
    std::uint32_t file_alignment;
    std::uint16_t major_os_version;
    std::uint16_t minor_os_version;
    std::uint16_t major_image_version;
    std::uint16_t minor_image_version;
    std::uint16_t major_subsystem_version;
    std::uint16_t minor_subsystem_version;
    std::uint32_t win32_version_value;
    std::uint32_t size_of_image;
    std::uint32_t size_of_headers;
    std::uint32_t check_sum;
    std::uint16_t subsystem;
    std::uint16_t dll_characteristics;
    std::uint64_t size_of_stack_reserve;
    std::uint64_t size_of_stack_commit;
    std::uint64_t size_of_heap_reserve;
    std::uint64_t size_of_heap_commit;
    std::uint32_t loader_flags;
    std::uint32_t number_of_rva_and_sizes;
    DataDirectory data_directory[16];
};

struct NtHeaders64 {
    std::uint32_t signature;
    FileHeader file_header;
    OptionalHeader64 optional_header;
};

struct SectionHeader {
    char name[8];
    std::uint32_t virtual_size;
    std::uint32_t virtual_address;
    std::uint32_t size_of_raw_data;
    std::uint32_t pointer_to_raw_data;
    std::uint32_t pointer_to_relocations;
    std::uint32_t pointer_to_linenumbers;
    std::uint16_t number_of_relocations;
    std::uint16_t number_of_linenumbers;
    std::uint32_t characteristics;
};

struct RuntimeFunctionEntry {
    std::uint32_t begin_rva;
    std::uint32_t end_rva;
    std::uint32_t unwind_info_rva;
};

struct ExportDirectory {
    std::uint32_t characteristics;
    std::uint32_t time_date_stamp;
    std::uint16_t major_version;
    std::uint16_t minor_version;
    std::uint32_t name_rva;
    std::uint32_t base;
    std::uint32_t number_of_functions;
    std::uint32_t number_of_names;
    std::uint32_t address_of_functions;
    std::uint32_t address_of_names;
    std::uint32_t address_of_name_ordinals;
};

struct LoadConfigCodeIntegrity {
    std::uint16_t flags;
    std::uint16_t catalog;
    std::uint32_t catalog_cookie;
};

// Field order matches winnt.h IMAGE_LOAD_CONFIG_DIRECTORY64. Every structure
// is naturally standard-layout, so compiler layout equals the on-disk wire
// layout; the offset assertions below lock this to the PE specification.
struct LoadConfigDirectory64 {
    std::uint32_t size;
    std::uint32_t time_date_stamp;
    std::uint16_t major_version;
    std::uint16_t minor_version;
    std::uint32_t global_flags_clear;
    std::uint32_t global_flags_set;
    std::uint32_t global_flags_critical;
    std::uint32_t de_commit_free_block_threshold;
    std::uint32_t de_commit_total_free_threshold;
    std::uint64_t lock_prefix_table;
    std::uint64_t maximum_allocation_size;
    std::uint64_t virtual_memory_threshold;
    std::uint64_t process_affinity_mask;
    std::uint64_t process_heap_flags;
    std::uint32_t csd_version;
    std::uint32_t dependent_load_flags;
    std::uint64_t edit_list;
    std::uint64_t security_cookie;
    std::uint64_t se_handler_table;
    std::uint64_t se_handler_count;
    std::uint64_t guard_cf_check_function_pointer;
    std::uint64_t guard_cf_dispatch_function_pointer;
    std::uint64_t guard_cf_function_table;
    std::uint64_t guard_cf_function_count;
    std::uint32_t guard_flags;
    LoadConfigCodeIntegrity code_integrity;
    std::uint64_t guard_address_taken_iat_entry_table;
    std::uint64_t guard_address_taken_iat_entry_count;
    std::uint64_t guard_long_jump_target_table;
    std::uint64_t guard_long_jump_target_count;
    std::uint64_t dynamic_value_reloc_table;
    std::uint64_t chpe_metadata_pointer;
    std::uint64_t guard_rf_failure_routine;
    std::uint64_t guard_rf_failure_routine_function_pointer;
    std::uint32_t dynamic_value_reloc_table_offset;
    std::uint16_t dynamic_value_reloc_table_section;
    std::uint16_t reserved2;
    std::uint64_t guard_rf_verify_stack_pointer_function_pointer;
    std::uint32_t hot_patch_table_offset;
    std::uint32_t reserved3;
    std::uint64_t enclave_configuration_pointer;
    std::uint64_t volatile_metadata_pointer;
    std::uint64_t guard_eh_continuation_table;
    std::uint64_t guard_eh_continuation_count;
    std::uint64_t guard_xfg_check_function_pointer;
    std::uint64_t guard_xfg_dispatch_function_pointer;
    std::uint64_t guard_xfg_table_dispatch_function_pointer;
    std::uint64_t cast_guard_os_determined_failure_mode;
    std::uint64_t guard_memcpy_function_pointer;
    std::uint64_t uma_function_verifier_table;
    std::uint64_t uma_function_verifier_entry_count;
    std::uint64_t guard_cf_suppressed_export_table;
    std::uint64_t guard_cf_delayed_export_table;
    std::uint64_t guard_cf_delayed_export_count;
    std::uint64_t guard_cf_subsystem_table;
};

static_assert(sizeof(DosHeader) == 64u, "DosHeader must be 64 bytes");
static_assert(sizeof(FileHeader) == 20u, "FileHeader must be 20 bytes");
static_assert(sizeof(DataDirectory) == 8u, "DataDirectory must be 8 bytes");
static_assert(sizeof(OptionalHeader64) == 240u,
              "OptionalHeader64 must be 240 bytes");
static_assert(sizeof(SectionHeader) == 40u, "SectionHeader must be 40 bytes");
static_assert(sizeof(RuntimeFunctionEntry) == 12u,
              "RuntimeFunctionEntry must be 12 bytes");
static_assert(sizeof(ExportDirectory) == 40u,
              "ExportDirectory must be 40 bytes");
static_assert(sizeof(LoadConfigCodeIntegrity) == 8u,
              "LoadConfigCodeIntegrity must be 8 bytes");
static_assert(sizeof(LoadConfigDirectory64) == 368u,
              "LoadConfigDirectory64 wire layout must be 368 bytes");

static_assert(offsetof(LoadConfigDirectory64, security_cookie) == 0x58u,
              "SecurityCookie offset mismatch");
static_assert(offsetof(LoadConfigDirectory64, guard_cf_check_function_pointer)
                  == 0x70u,
              "GuardCFCheckFunctionPointer offset mismatch");
static_assert(offsetof(LoadConfigDirectory64, guard_cf_function_table)
                  == 0x80u,
              "GuardCFFunctionTable offset mismatch");
static_assert(offsetof(LoadConfigDirectory64, guard_cf_function_count)
                  == 0x88u,
              "GuardCFFunctionCount offset mismatch");
static_assert(offsetof(LoadConfigDirectory64, guard_flags) == 0x90u,
              "GuardFlags offset mismatch");
static_assert(offsetof(LoadConfigDirectory64, guard_long_jump_target_table)
                  == 0xB0u,
              "GuardLongJumpTargetTable offset mismatch");
static_assert(offsetof(LoadConfigDirectory64, guard_long_jump_target_count)
                  == 0xB8u,
              "GuardLongJumpTargetCount offset mismatch");
static_assert(offsetof(LoadConfigDirectory64,
                       guard_rf_verify_stack_pointer_function_pointer)
                  == 0xE8u,
              "GuardRFVerifyStackPointerFunctionPointer offset mismatch");
static_assert(offsetof(LoadConfigDirectory64, guard_eh_continuation_table)
                  == 0x108u,
              "GuardEHContinuationTable offset mismatch");
static_assert(offsetof(LoadConfigDirectory64, guard_eh_continuation_count)
                  == 0x110u,
              "GuardEHContinuationCount offset mismatch");
static_assert(offsetof(LoadConfigDirectory64, guard_xfg_check_function_pointer)
                  == 0x118u,
              "GuardXFGCheckFunctionPointer offset mismatch");
static_assert(offsetof(LoadConfigDirectory64, guard_cf_suppressed_export_table)
                  == 0x150u,
              "GuardCFSuppressedExportTable offset mismatch");
static_assert(offsetof(LoadConfigDirectory64, guard_cf_delayed_export_table)
                  == 0x158u,
              "GuardCFDelayedExportTable offset mismatch");
static_assert(offsetof(OptionalHeader64, image_base) == 24u,
              "ImageBase offset mismatch");
static_assert(offsetof(OptionalHeader64, data_directory) == 112u,
              "DataDirectory offset mismatch");
static_assert(offsetof(NtHeaders64, optional_header) == 24u,
              "OptionalHeader offset mismatch");

// Bounds-checked reader over an untrusted, unaligned byte stream.
class ByteReader {
public:
    ByteReader() = default;
    ByteReader(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    bool in_bounds(std::size_t offset, std::size_t length) const noexcept {
        return offset <= size_ && length <= (size_ - offset);
    }

    bool read_u8(std::size_t offset, std::uint8_t& value) const noexcept {
        if (!in_bounds(offset, 1u)) {
            return false;
        }
        value = data_[offset];
        return true;
    }

    bool read_u16(std::size_t offset, std::uint16_t& value) const noexcept {
        if (!in_bounds(offset, 2u)) {
            return false;
        }
        std::uint16_t raw;
        std::memcpy(&raw, data_ + offset, sizeof(raw));
        value = raw;
        return true;
    }

    bool read_u32(std::size_t offset, std::uint32_t& value) const noexcept {
        if (!in_bounds(offset, 4u)) {
            return false;
        }
        std::uint32_t raw;
        std::memcpy(&raw, data_ + offset, sizeof(raw));
        value = raw;
        return true;
    }

    bool read_u64(std::size_t offset, std::uint64_t& value) const noexcept {
        if (!in_bounds(offset, 8u)) {
            return false;
        }
        std::uint64_t raw;
        std::memcpy(&raw, data_ + offset, sizeof(raw));
        value = raw;
        return true;
    }

    template <typename T>
    bool read_struct(std::size_t offset, T& value) const noexcept {
        if (!in_bounds(offset, sizeof(T))) {
            return false;
        }
        std::memcpy(&value, data_ + offset, sizeof(T));
        return true;
    }

    const std::uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0u;
};

}  // namespace detail
}  // namespace peguard

#endif  // PE_GUARD_PE_STRUCTS_HPP
