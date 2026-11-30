// pe_builder.hpp
//
// Deterministic PE32+ image builder used by the unit tests. It produces a
// fully CFG-instrumented x64 image with a fixed section layout and exposes
// mutation helpers so individual attack vectors can be injected.

#ifndef PE_BUILDER_HPP
#define PE_BUILDER_HPP

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "pe_guard_pe_structs.hpp"

namespace pegtest {

using peguard::detail::DosHeader;
using peguard::detail::ExportDirectory;
using peguard::detail::LoadConfigDirectory64;
using peguard::detail::NtHeaders64;
using peguard::detail::OptionalHeader64;
using peguard::detail::RuntimeFunctionEntry;
using peguard::detail::SectionHeader;

constexpr std::uint64_t kImageBase = 0x140000000ull;
constexpr std::uint32_t kSectionAlignment = 0x1000u;
constexpr std::uint32_t kFileAlignment = 0x200u;

constexpr std::uint32_t kTextVa = 0x1000u;
constexpr std::uint32_t kTextRaw = 0x400u;
constexpr std::uint32_t kTextSize = 0x1000u;

constexpr std::uint32_t kRdataVa = 0x2000u;
constexpr std::uint32_t kRdataRaw = 0x1400u;
constexpr std::uint32_t kRdataSize = 0x0E00u;

constexpr std::uint32_t kDataVa = 0x3000u;
constexpr std::uint32_t kDataRaw = 0x2400u;
constexpr std::uint32_t kDataSize = 0x400u;

constexpr std::uint32_t kFileSize = 0x2800u;
constexpr std::uint32_t kSizeOfImage = 0x4000u;

constexpr std::uint32_t kLoadConfigRva = kRdataVa + 0x000u;
constexpr std::uint32_t kGfidsRva = kRdataVa + 0x180u;
constexpr std::uint32_t kLongJumpRva = kRdataVa + 0x240u;
constexpr std::uint32_t kEhTableRva = kRdataVa + 0x280u;
constexpr std::uint32_t kPdataRva = kRdataVa + 0x2c0u;
constexpr std::uint32_t kExportDirRva = kRdataVa + 0x380u;
constexpr std::uint32_t kExportPtrsRva = kRdataVa + 0x3c0u;
constexpr std::uint32_t kImportDirRva = kRdataVa + 0x600u;
constexpr std::uint32_t kGuardCheckPtrRva = kRdataVa + 0x700u;
constexpr std::uint32_t kSecurityCookieRva = kRdataVa + 0x710u;

constexpr std::uint32_t kFunc1Rva = kTextVa + 0x10u;
constexpr std::uint32_t kFunc2Rva = kTextVa + 0x40u;
constexpr std::uint32_t kFunc3Rva = kTextVa + 0x80u;
constexpr std::uint32_t kEntryRva = kFunc1Rva;
constexpr std::uint32_t kWritableTargetRva = kDataVa + 0x10u;

constexpr std::uint32_t kTextFlags =
    peguard::kImageScnMemExecute | peguard::kImageScnMemRead | 0x00000020u;
constexpr std::uint32_t kRdataFlags =
    peguard::kImageScnMemRead | 0x00000040u;
constexpr std::uint32_t kDataFlags =
    peguard::kImageScnMemRead | peguard::kImageScnMemWrite | 0x00000040u;

inline std::uint64_t va_of(std::uint32_t rva) { return kImageBase + rva; }

class PeBuilder {
public:
    PeBuilder() {
        image_.assign(kFileSize, std::uint8_t{0});
        build_headers();
        build_sections();
        build_load_config();
        build_guard_tables();
        build_pdata();
        build_exports();
        build_imports();
    }

    std::vector<std::uint8_t>& bytes() noexcept { return image_; }
    const std::vector<std::uint8_t>& bytes() const noexcept { return image_; }

    std::size_t rva_to_file(std::uint32_t rva) const {
        if (rva >= kTextVa && rva < kTextVa + kTextSize) {
            return kTextRaw + (rva - kTextVa);
        }
        if (rva >= kRdataVa && rva < kRdataVa + kRdataSize) {
            return kRdataRaw + (rva - kRdataVa);
        }
        if (rva >= kDataVa && rva < kDataVa + kDataSize) {
            return kDataRaw + (rva - kDataVa);
        }
        std::fprintf(stderr,
                     "pe_builder: rva 0x%x outside fixed builder layout\n",
                     static_cast<unsigned>(rva));
        std::abort();
        return 0u;
    }

    void put_u16(std::uint32_t rva, std::uint16_t value) {
        std::memcpy(image_.data() + rva_to_file(rva), &value, sizeof(value));
    }

    void put_u32(std::uint32_t rva, std::uint32_t value) {
        std::memcpy(image_.data() + rva_to_file(rva), &value, sizeof(value));
    }

    void put_u64(std::uint32_t rva, std::uint64_t value) {
        std::memcpy(image_.data() + rva_to_file(rva), &value, sizeof(value));
    }

    std::uint32_t get_u32(std::uint32_t rva) const {
        std::uint32_t value = 0u;
        std::memcpy(&value, image_.data() + rva_to_file(rva), sizeof(value));
        return value;
    }

    void put_u32_file(std::size_t offset, std::uint32_t value) {
        std::memcpy(image_.data() + offset, &value, sizeof(value));
    }

    void put_u16_file(std::size_t offset, std::uint16_t value) {
        std::memcpy(image_.data() + offset, &value, sizeof(value));
    }

    OptionalHeader64& optional_header() {
        std::size_t at =
            sizeof(DosHeader) + offsetof(NtHeaders64, optional_header);
        return *reinterpret_cast<OptionalHeader64*>(image_.data() + at);
    }

    void flush_optional_header() {
        std::size_t at =
            sizeof(DosHeader) + offsetof(NtHeaders64, optional_header);
        std::memcpy(image_.data() + at, &optional_header(),
                    sizeof(OptionalHeader64));
    }

    SectionHeader& section_header(std::uint32_t index) {
        std::size_t at = sizeof(DosHeader) + sizeof(NtHeaders64) +
                         (static_cast<std::size_t>(index) *
                          sizeof(SectionHeader));
        return *reinterpret_cast<SectionHeader*>(image_.data() + at);
    }

    LoadConfigDirectory64& load_config() {
        return *reinterpret_cast<LoadConfigDirectory64*>(
            image_.data() + rva_to_file(kLoadConfigRva));
    }

    void flush_load_config() {
        std::memcpy(image_.data() + rva_to_file(kLoadConfigRva),
                    &load_config(), sizeof(LoadConfigDirectory64));
    }

    void set_guard_flags(std::uint32_t flags) {
        load_config().guard_flags = flags;
        flush_load_config();
    }

    ExportDirectory& export_directory() {
        return *reinterpret_cast<ExportDirectory*>(
            image_.data() + rva_to_file(kExportDirRva));
    }

    void flush_exports() {
        std::memcpy(image_.data() + rva_to_file(kExportDirRva),
                    &export_directory(), sizeof(ExportDirectory));
    }

    void set_gfids(const std::vector<std::uint32_t>& targets,
                   std::uint32_t extra_stride_bytes = 0u) {
        std::size_t base = rva_to_file(kGfidsRva);
        std::uint32_t stride = 4u + extra_stride_bytes;
        for (std::size_t i = 0u; i < targets.size(); ++i) {
            std::memcpy(image_.data() + base + (i * stride), &targets[i],
                        sizeof(std::uint32_t));
        }
        load_config().guard_cf_function_count =
            static_cast<std::uint64_t>(targets.size());
        flush_load_config();
    }

    void set_xfg_gfids(
        const std::vector<std::pair<std::uint32_t, std::uint64_t>>& entries) {
        std::size_t base = rva_to_file(kGfidsRva);
        for (std::size_t i = 0u; i < entries.size(); ++i) {
            std::size_t at = base + (i * 12u);
            std::uint32_t rva = entries[i].first;
            std::memcpy(image_.data() + at, &rva, sizeof(rva));
            std::uint64_t hash_value = entries[i].second;
            std::memcpy(image_.data() + at + 4u, &hash_value,
                        sizeof(hash_value));
        }
        load_config().guard_cf_function_count =
            static_cast<std::uint64_t>(entries.size());
        flush_load_config();
    }

    void set_long_jump(const std::vector<std::uint32_t>& targets) {
        std::size_t base = rva_to_file(kLongJumpRva);
        for (std::size_t i = 0u; i < targets.size(); ++i) {
            std::memcpy(image_.data() + base + (i * 4u), &targets[i],
                        sizeof(std::uint32_t));
        }
        load_config().guard_long_jump_target_count =
            static_cast<std::uint64_t>(targets.size());
        flush_load_config();
    }

    void set_eh_table(const std::vector<std::uint32_t>& targets) {
        std::size_t base = rva_to_file(kEhTableRva);
        for (std::size_t i = 0u; i < targets.size(); ++i) {
            std::memcpy(image_.data() + base + (i * 4u), &targets[i],
                        sizeof(std::uint32_t));
        }
        load_config().guard_eh_continuation_count =
            static_cast<std::uint64_t>(targets.size());
        flush_load_config();
    }

    void set_pdata(const std::vector<RuntimeFunctionEntry>& entries) {
        std::size_t base = rva_to_file(kPdataRva);
        std::memcpy(image_.data() + base, entries.data(),
                    entries.size() * sizeof(RuntimeFunctionEntry));
        optional_header()
            .data_directory[peguard::kDirEntryException]
            .size = static_cast<std::uint32_t>(
            entries.size() * sizeof(RuntimeFunctionEntry));
        flush_optional_header();
    }

    void set_export_targets(const std::vector<std::uint32_t>& targets) {
        std::size_t base = rva_to_file(kExportPtrsRva);
        for (std::size_t i = 0u; i < targets.size(); ++i) {
            std::memcpy(image_.data() + base + (i * 4u), &targets[i],
                        sizeof(std::uint32_t));
        }
        export_directory().number_of_functions =
            static_cast<std::uint32_t>(targets.size());
        flush_exports();
    }

private:
    std::vector<std::uint8_t> image_;

    void build_headers() {
        DosHeader dos{};
        dos.e_magic =
            static_cast<std::uint16_t>(peguard::detail::kDosSignature);
        dos.e_lfanew = static_cast<std::int32_t>(sizeof(DosHeader));
        std::memcpy(image_.data(), &dos, sizeof(dos));

        NtHeaders64 nt{};
        nt.signature = peguard::detail::kPeSignature;
        nt.file_header.machine = peguard::kImageFileMachineAmd64;
        nt.file_header.number_of_sections = 3u;
        nt.file_header.size_of_optional_header =
            static_cast<std::uint16_t>(sizeof(OptionalHeader64));

        OptionalHeader64& opt = nt.optional_header;
        opt.magic = peguard::kImageNtOptionalHdr64Magic;
        opt.major_linker_version = 14u;
        opt.minor_linker_version = 0u;
        opt.size_of_code = kTextSize;
        opt.size_of_initialized_data = kRdataSize + kDataSize;
        opt.address_of_entry_point = kEntryRva;
        opt.base_of_code = kTextVa;
        opt.image_base = kImageBase;
        opt.section_alignment = kSectionAlignment;
        opt.file_alignment = kFileAlignment;
        opt.major_os_version = 6u;
        opt.size_of_image = kSizeOfImage;
        opt.size_of_headers = kFileAlignment;
        opt.subsystem = 3u;
        opt.dll_characteristics =
            peguard::kImageDllCharacteristicGuardCf |
            peguard::kImageDllCharacteristicHighEntropyVa |
            peguard::kImageDllCharacteristicDynamicBase |
            peguard::kImageDllCharacteristicNxCompat;
        opt.number_of_rva_and_sizes = 16u;

        opt.data_directory[peguard::kDirEntryLoadConfig] = {
            kLoadConfigRva,
            static_cast<std::uint32_t>(sizeof(LoadConfigDirectory64))};
        opt.data_directory[peguard::kDirEntryException] = {
            kPdataRva, static_cast<std::uint32_t>(
                           2u * sizeof(RuntimeFunctionEntry))};
        opt.data_directory[peguard::kDirEntryExport] = {kExportDirRva,
                                                        sizeof(ExportDirectory)};
        opt.data_directory[peguard::kDirEntryImport] = {kImportDirRva, 0x28u};

        std::memcpy(image_.data() + sizeof(DosHeader), &nt, sizeof(nt));
    }

    static void name_section(SectionHeader& header, const char* name) {
        for (std::size_t i = 0u; i < 8u; ++i) {
            header.name[i] = '\0';
        }
        for (std::size_t i = 0u; name[i] != '\0' && i < 8u; ++i) {
            header.name[i] = name[i];
        }
    }

    void build_sections() {
        SectionHeader text{};
        name_section(text, ".text");
        text.virtual_size = kTextSize;
        text.virtual_address = kTextVa;
        text.size_of_raw_data = kTextSize;
        text.pointer_to_raw_data = kTextRaw;
        text.characteristics = kTextFlags;

        SectionHeader rdata{};
        name_section(rdata, ".rdata");
        rdata.virtual_size = kRdataSize;
        rdata.virtual_address = kRdataVa;
        rdata.size_of_raw_data = kRdataSize;
        rdata.pointer_to_raw_data = kRdataRaw;
        rdata.characteristics = kRdataFlags;

        SectionHeader data{};
        name_section(data, ".data");
        data.virtual_size = kDataSize;
        data.virtual_address = kDataVa;
        data.size_of_raw_data = kDataSize;
        data.pointer_to_raw_data = kDataRaw;
        data.characteristics = kDataFlags;

        SectionHeader headers[3] = {text, rdata, data};
        std::memcpy(image_.data() + sizeof(DosHeader) + sizeof(NtHeaders64),
                    headers, sizeof(headers));
    }

    void build_load_config() {
        LoadConfigDirectory64 config{};
        config.size =
            static_cast<std::uint32_t>(sizeof(LoadConfigDirectory64));
        config.security_cookie = va_of(kSecurityCookieRva);
        config.guard_cf_check_function_pointer =
            va_of(kGuardCheckPtrRva);
        config.guard_cf_function_table = va_of(kGfidsRva);
        config.guard_cf_function_count = 3u;
        config.guard_flags =
            peguard::kImageGuardCfInstrumented |
            peguard::kImageGuardCfFunctionTablePresent |
            peguard::kImageGuardSecurityCookieInUse |
            peguard::kImageGuardCfLongJumpTablePresent |
            peguard::kImageGuardEhContinuationTablePresent;
        config.guard_long_jump_target_table = va_of(kLongJumpRva);
        config.guard_long_jump_target_count = 1u;
        config.guard_eh_continuation_table = va_of(kEhTableRva);
        config.guard_eh_continuation_count = 1u;
        std::memcpy(image_.data() + rva_to_file(kLoadConfigRva), &config,
                    sizeof(config));

        put_u64(kGuardCheckPtrRva, va_of(kFunc1Rva));
        put_u64(kSecurityCookieRva, 0x00002B992DDFA232ull);
    }

    void build_guard_tables() {
        std::uint32_t gfids[3] = {kFunc1Rva, kFunc2Rva, kFunc3Rva};
        std::memcpy(image_.data() + rva_to_file(kGfidsRva), gfids,
                    sizeof(gfids));
        std::uint32_t long_jump[1] = {kFunc2Rva};
        std::memcpy(image_.data() + rva_to_file(kLongJumpRva), long_jump,
                    sizeof(long_jump));
        std::uint32_t eh[1] = {kFunc3Rva};
        std::memcpy(image_.data() + rva_to_file(kEhTableRva), eh,
                    sizeof(eh));
    }

    void build_pdata() {
        RuntimeFunctionEntry entries[2] = {
            RuntimeFunctionEntry{kFunc1Rva, kFunc2Rva, 0u},
            RuntimeFunctionEntry{kFunc2Rva, kFunc3Rva, 0u},
        };
        std::memcpy(image_.data() + rva_to_file(kPdataRva), entries,
                    sizeof(entries));
    }

    void build_exports() {
        ExportDirectory directory{};
        directory.name_rva = kRdataVa + 0x440u;
        directory.base = 1u;
        directory.number_of_functions = 1u;
        directory.number_of_names = 0u;
        directory.address_of_functions = kExportPtrsRva;
        std::memcpy(image_.data() + rva_to_file(kExportDirRva), &directory,
                    sizeof(directory));
        std::uint32_t exported = kFunc1Rva;
        std::memcpy(image_.data() + rva_to_file(kExportPtrsRva), &exported,
                    sizeof(exported));
        const char dll_name[] = "sample.dll";
        std::memcpy(image_.data() + rva_to_file(kRdataVa + 0x440u),
                    dll_name, sizeof(dll_name));
    }

    void build_imports() {
        // A non-zero import directory; content is irrelevant, only its span
        // is used to reject forged guard targets pointing into it.
        for (std::uint32_t i = 0u; i < 0x28u; ++i) {
            image_[rva_to_file(kImportDirRva) + i] =
                static_cast<std::uint8_t>(i);
        }
    }
};

}  // namespace pegtest

#endif  // PE_BUILDER_HPP
