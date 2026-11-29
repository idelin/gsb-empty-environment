#include "internal.hpp"

#include <limits>

namespace dotnet_audit {
namespace detail {
namespace {

constexpr u16 kDosMz = 0x5A4Du;
constexpr u32 kPeSignature = 0x00004550u;  // "PE\0\0"
constexpr u16 kOptionalMagicPe32 = 0x010Bu;
constexpr u16 kOptionalMagicPe32Plus = 0x020Bu;
constexpr u32 kImageScnMemWrite = 0x80000000u;
constexpr std::size_t kSectionHeaderSize = 40u;
constexpr std::size_t kCor20HeaderSize = 72u;
constexpr std::size_t kClrDataDirectoryIndex = 14u;

bool map_rva_to_file(const PeContext& ctx, u32 rva, u32 size,
                     std::size_t* file_offset) {
    if (size == 0) {
        return false;
    }
    for (const SectionInfo& section : ctx.sections) {
        const u64 section_begin = section.rva;
        const u64 section_end = section_begin + section.virtual_size;
        const u64 range_begin = rva;
        const u64 range_end = static_cast<u64>(rva) + size;
        if (range_end > section_end || range_begin < section_begin) {
            continue;
        }
        const u64 delta = range_begin - section_begin;
        if (delta > section.raw_size ||
            static_cast<u64>(size) >
                static_cast<u64>(section.raw_size) - delta) {
            return false;  // virtual range has no backing raw data
        }
        if (add_overflow(section.raw_offset, delta)) {
            return false;
        }
        *file_offset = static_cast<std::size_t>(section.raw_offset + delta);
        return true;
    }
    return false;
}

}  // namespace

bool map_rva_range(const PeContext& ctx, u32 rva, u32 size,
                   std::size_t* file_offset) {
    return map_rva_to_file(ctx, rva, size, file_offset);
}

bool parse_pe(ByteReader& reader, AuditReport* report, PeContext* ctx) {
    // ---------- DOS header ----------
    if (!reader.seek(0) || !reader.can_read(64)) {
        add_error(report, finding_code::kPeTruncated,
                  "image too small for an MZ header");
        return false;
    }
    const u16 dos_magic = static_cast<u16>(
        static_cast<u16>(reader.base()[0]) |
        (static_cast<u16>(reader.base()[1]) << 8));
    if (dos_magic != kDosMz) {
        add_error(report, finding_code::kPeDosSignature,
                  "DOS header magic is not 0x5A4D (MZ)");
        return false;
    }

    u32 e_lfanew = 0;
    {
        const u8* base = reader.base();
        e_lfanew = static_cast<u32>(base[0x3C]) |
                   (static_cast<u32>(base[0x3D]) << 8) |
                   (static_cast<u32>(base[0x3E]) << 16) |
                   (static_cast<u32>(base[0x3F]) << 24);
    }
    if (e_lfanew >= reader.size() ||
        static_cast<u64>(e_lfanew) + 4u > reader.size()) {
        add_error(report, finding_code::kPeTruncated,
                  "e_lfanew points outside the image");
        return false;
    }

    // ---------- PE signature ----------
    if (!reader.seek(e_lfanew)) {
        add_error(report, finding_code::kPeTruncated,
                  "cannot seek to PE signature");
        return false;
    }
    u32 pe_signature = 0;
    if (!reader.read_u32(&pe_signature) || pe_signature != kPeSignature) {
        add_error(report, finding_code::kPeSignature,
                  "missing PE\\0\\0 signature");
        return false;
    }

    // ---------- COFF file header ----------
    u16 machine = 0;
    u16 number_of_sections = 0;
    u16 optional_header_size_narrow = 0;
    u32 size_of_optional_header = 0;
    if (!reader.read_u16(&machine) ||       // Machine
        !reader.read_u16(&number_of_sections) ||
        !reader.skip(4) ||   // TimeDateStamp
        !reader.skip(4) ||   // PointerToSymbolTable
        !reader.skip(4) ||   // NumberOfSymbols
        !reader.read_u16(&optional_header_size_narrow) ||
        !reader.skip(2)) {  // Characteristics
        add_error(report, finding_code::kPeTruncated,
                  "truncated COFF file header");
        return false;
    }
    (void)machine;
    size_of_optional_header = optional_header_size_narrow;
    if (number_of_sections == 0 || number_of_sections > 96) {
        add_error(report, finding_code::kPeSectionBounds,
                  "invalid NumberOfSections");
        return false;
    }

    // ---------- Optional header ----------
    const std::size_t optional_offset = reader.position();
    u16 optional_magic = 0;
    if (!reader.read_u16(&optional_magic)) {
        add_error(report, finding_code::kPeTruncated,
                  "truncated optional header magic");
        return false;
    }
    if (optional_magic == kOptionalMagicPe32) {
        ctx->pe32_plus = false;
    } else if (optional_magic == kOptionalMagicPe32Plus) {
        ctx->pe32_plus = true;
    } else {
        add_error(report, finding_code::kPeOptionalMagic,
                  "unsupported optional header magic (expected PE32/PE32+)");
        return false;
    }

    const std::size_t dd_count_offset =
        optional_offset + (ctx->pe32_plus ? 108u : 92u);
    const std::size_t dd_offset =
        optional_offset + (ctx->pe32_plus ? 112u : 96u);
    if (dd_count_offset + 2u > reader.size() || dd_offset > reader.size()) {
        add_error(report, finding_code::kPeTruncated,
                  "optional header extends past end of image");
        return false;
    }
    if (!reader.seek(dd_count_offset)) {
        add_error(report, finding_code::kPeTruncated,
                  "cannot seek to NumberOfRvaAndSizes");
        return false;
    }
    u16 number_of_rva_and_sizes = 0;
    if (!reader.read_u16(&number_of_rva_and_sizes)) {
        add_error(report, finding_code::kPeTruncated,
                  "cannot read NumberOfRvaAndSizes");
        return false;
    }
    if (number_of_rva_and_sizes <= kClrDataDirectoryIndex) {
        add_error(report, finding_code::kPeClrDirectory,
                  "data directory table has no CLR Runtime Header entry");
        return false;
    }
    if (size_of_optional_header <
        (dd_offset - optional_offset) +
            (kClrDataDirectoryIndex + 1u) * 8u) {
        add_error(report, finding_code::kPeClrDirectory,
                  "optional header is too small for 15 data directories");
        return false;
    }

    // SectionAlignment(+32) / FileAlignment(+36) have identical offsets in
    // both the PE32 and PE32+ optional headers.
    const std::size_t align_offset = optional_offset + 32u;
    if (!reader.seek(align_offset) ||
        !reader.read_u32(&ctx->section_alignment) ||
        !reader.read_u32(&ctx->file_alignment)) {
        add_error(report, finding_code::kPeTruncated,
                  "cannot read alignment fields");
        return false;
    }
    if (ctx->file_alignment < 512u ||
        (ctx->file_alignment & (ctx->file_alignment - 1u)) != 0u) {
        add_error(report, finding_code::kPeSectionBounds,
                  "invalid FileAlignment");
        return false;
    }

    // SizeOfHeaders sits at optional-header offset 60 in both PE32 and PE32+
    // (the wider PE32+ ImageBase/stack fields occur later in the layout).
    const std::size_t headers_offset = optional_offset + 60u;
    if (!reader.seek(headers_offset) ||
        !reader.read_u32(&ctx->size_of_headers)) {
        add_error(report, finding_code::kPeTruncated,
                  "cannot read SizeOfHeaders");
        return false;
    }
    if (ctx->size_of_headers > reader.size() ||
        (ctx->size_of_headers % ctx->file_alignment) != 0u) {
        add_error(report, finding_code::kPeSectionBounds,
                  "invalid SizeOfHeaders");
        return false;
    }

    // ---------- Section table ----------
    const std::size_t section_table_offset =
        optional_offset + size_of_optional_header;
    if (static_cast<u64>(section_table_offset) +
            static_cast<u64>(number_of_sections) * kSectionHeaderSize >
        reader.size()) {
        add_error(report, finding_code::kPeSectionBounds,
                  "section table extends past end of image");
        return false;
    }

    for (u16 index = 0; index < number_of_sections; ++index) {
        const std::size_t entry =
            section_table_offset +
            static_cast<std::size_t>(index) * kSectionHeaderSize;
        if (!reader.seek(entry + 8u)) {
            add_error(report, finding_code::kPeSectionBounds,
                      "truncated section header");
            return false;
        }
        SectionInfo section;
        if (!reader.read_u32(&section.virtual_size) ||
            !reader.read_u32(&section.rva) ||
            !reader.read_u32(&section.raw_size) ||
            !reader.read_u32(&section.raw_offset) ||
            !reader.skip(16) ||
            !reader.read_u32(&section.characteristics)) {
            add_error(report, finding_code::kPeSectionBounds,
                      "truncated section header fields");
            return false;
        }
        if (section.virtual_size == 0 || section.raw_size == 0) {
            add_error(report, finding_code::kPeSectionBounds,
                      "section with zero virtual or raw size");
            return false;
        }
        if (add_overflow(section.rva, section.virtual_size) ||
            add_overflow(section.raw_offset, section.raw_size)) {
            add_error(report, finding_code::kPeSectionWraparound,
                      "section range wraps the 64-bit address space");
            return false;
        }
        if (static_cast<u64>(section.raw_offset) + section.raw_size >
            reader.size()) {
            add_error(report, finding_code::kPeSectionBounds,
                      "section raw data extends past end of image");
            return false;
        }
        ctx->sections.push_back(section);
    }

    for (std::size_t i = 0; i < ctx->sections.size(); ++i) {
        for (std::size_t j = i + 1; j < ctx->sections.size(); ++j) {
            const Range raw_i{ctx->sections[i].raw_offset,
                              ctx->sections[i].raw_size};
            const Range raw_j{ctx->sections[j].raw_offset,
                              ctx->sections[j].raw_size};
            const Range virt_i{ctx->sections[i].rva,
                               ctx->sections[i].virtual_size};
            const Range virt_j{ctx->sections[j].rva,
                               ctx->sections[j].virtual_size};
            if (ranges_overlap(raw_i, raw_j) ||
                ranges_overlap(virt_i, virt_j)) {
                add_error(report, finding_code::kPeSectionOverlap,
                          "section physical or virtual ranges overlap");
                return false;
            }
        }
    }

    // ---------- CLR Runtime Header data directory ----------
    const std::size_t clr_dd_offset =
        dd_offset + kClrDataDirectoryIndex * 8u;
    if (!reader.seek(clr_dd_offset)) {
        add_error(report, finding_code::kPeClrDirectory,
                  "cannot seek to CLR data directory");
        return false;
    }
    u32 clr_rva = 0;
    if (!reader.read_u32(&clr_rva) ||
        !reader.read_u32(&ctx->clr_directory_size)) {
        add_error(report, finding_code::kPeClrDirectory,
                  "cannot read CLR data directory");
        return false;
    }
    if (clr_rva == 0 || ctx->clr_directory_size < kCor20HeaderSize) {
        add_error(report, finding_code::kPeClrDirectory,
                  "invalid or absent CLR Runtime Header directory");
        return false;
    }

    std::size_t cor20_offset = 0;
    if (!map_rva_to_file(*ctx, clr_rva,
                         static_cast<u32>(kCor20HeaderSize),
                         &cor20_offset)) {
        add_error(report, finding_code::kPeCor20Bounds,
                  "IMAGE_COR20_HEADER RVA cannot be mapped to raw data");
        return false;
    }
    ctx->cor20_offset = static_cast<u32>(cor20_offset);

    const SectionInfo* cor20_section = nullptr;
    for (const SectionInfo& section : ctx->sections) {
        const u64 begin = section.rva;
        const u64 end = begin + section.virtual_size;
        if (clr_rva >= begin && clr_rva < end) {
            cor20_section = &section;
            break;
        }
    }
    if (cor20_section == nullptr) {
        add_error(report, finding_code::kPeCor20Bounds,
                  "IMAGE_COR20_HEADER is not inside any section");
        return false;
    }
    if ((cor20_section->characteristics & kImageScnMemWrite) != 0u) {
        add_error(report, finding_code::kPeCor20Section,
                  "IMAGE_COR20_HEADER must reside in a read-only section");
        return false;
    }

    if (!reader.seek(ctx->cor20_offset)) {
        add_error(report, finding_code::kPeCor20Bounds,
                  "cannot seek to IMAGE_COR20_HEADER");
        return false;
    }
    if (!reader.read_u32(&ctx->cor20_cb)) {
        add_error(report, finding_code::kPeCor20Bounds,
                  "truncated IMAGE_COR20_HEADER");
        return false;
    }
    if (ctx->cor20_cb != kCor20HeaderSize) {
        add_error(report, finding_code::kPeCor20Cb,
                  "IMAGE_COR20_HEADER.cb must be exactly 72");
        return false;
    }

    if (!reader.skip(4)) {  // MajorRuntimeVersion / MinorRuntimeVersion
        add_error(report, finding_code::kPeCor20Bounds,
                  "truncated runtime version fields");
        return false;
    }
    if (!reader.read_u32(&ctx->metadata_rva) ||
        !reader.read_u32(&ctx->metadata_size) ||
        !reader.read_u32(&ctx->cor20_flags) ||
        !reader.read_u32(&ctx->entry_point) ||
        !reader.read_u32(&ctx->strong_name_rva) ||
        !reader.read_u32(&ctx->strong_name_size)) {
        add_error(report, finding_code::kPeCor20Bounds,
                  "truncated IMAGE_COR20_HEADER core fields");
        return false;
    }

    // ---------- Metadata directory must be fully inside one section ----------
    if (ctx->metadata_rva == 0 || ctx->metadata_size < 16u) {
        add_error(report, finding_code::kPeMetadataBounds,
                  "invalid MetaData directory in IMAGE_COR20_HEADER");
        return false;
    }
    std::size_t metadata_offset = 0;
    if (!map_rva_to_file(*ctx, ctx->metadata_rva, ctx->metadata_size,
                         &metadata_offset)) {
        add_error(report, finding_code::kPeMetadataBounds,
                  "MetaData range cannot be mapped to a single section");
        return false;
    }
    ctx->metadata_file_offset = static_cast<u32>(metadata_offset);

    const SectionInfo* metadata_section = nullptr;
    for (const SectionInfo& section : ctx->sections) {
        const u64 begin = section.rva;
        const u64 end = begin + section.virtual_size;
        if (ctx->metadata_rva >= begin && ctx->metadata_rva < end) {
            metadata_section = &section;
            break;
        }
    }
    if (metadata_section == nullptr) {
        add_error(report, finding_code::kPeMetadataBounds,
                  "MetaData root is not inside any section");
        return false;
    }
    if ((metadata_section->characteristics & kImageScnMemWrite) != 0u) {
        add_error(report, finding_code::kPeMetadataSection,
                  "MetaData must reside in a read-only section");
        return false;
    }

    // ---------- Optional StrongNameSignature mapping ----------
    if (ctx->strong_name_rva != 0 || ctx->strong_name_size != 0) {
        std::size_t sn_offset = 0;
        if (ctx->strong_name_rva == 0 || ctx->strong_name_size == 0 ||
            !map_rva_to_file(*ctx, ctx->strong_name_rva,
                             ctx->strong_name_size, &sn_offset)) {
            // Keep the raw values; the policy stage emits the precise finding.
            ctx->strong_name_file_offset = 0;
        } else {
            ctx->strong_name_file_offset = static_cast<u32>(sn_offset);
        }
    }

    return true;
}

}  // namespace detail
}  // namespace dotnet_audit
