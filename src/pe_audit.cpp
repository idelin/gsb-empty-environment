#include "pe_audit/pe_audit.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <utility>
#include <vector>

namespace pe_audit {
namespace {

constexpr std::uint16_t kDosMagic = 0x5A4DU;
constexpr std::uint32_t kPeSignature = 0x00004550U;
constexpr std::uint16_t kPe32Magic = 0x010BU;
constexpr std::uint16_t kPe32PlusMagic = 0x020BU;
constexpr std::size_t kDosHeaderSize = 64U;
constexpr std::size_t kCoffHeaderSize = 20U;
constexpr std::size_t kSectionHeaderSize = 40U;
constexpr std::size_t kMinimumSectionCount = 1U;
constexpr std::size_t kMaximumSectionCount = 96U;
constexpr std::uint16_t kMaximumDataDirectories = 16U;
constexpr std::uint32_t kCertificateDirectoryIndex = 4U;
constexpr std::uint32_t kRelocationDirectoryIndex = 5U;
constexpr std::uint32_t kDelayLoadDirectoryIndex = 13U;
constexpr std::size_t kDataDirectoryEntrySize = 8U;
constexpr std::size_t kWinCertificateHeaderSize = 8U;
constexpr std::size_t kDelayLoadDescriptorSize = 32U;
constexpr std::uint16_t kWinCertificateRevision = 0x0200U;
constexpr std::uint16_t kWinCertificateTypePkcsSignedData = 0x0002U;
constexpr std::uint32_t kScnMemExecute = 0x20000000U;
constexpr std::uint32_t kScnMemWrite = 0x80000000U;
constexpr std::uint64_t kU32ExclusiveEnd = 0x1'0000'0000ULL;
constexpr std::size_t kMaximumCertificateCount = 4096U;
constexpr std::size_t kMaximumDelayLoadCount = 4096U;
constexpr std::size_t kMaximumDllNameLength = 32768U;

struct Directory {
    std::uint32_t rva{0};
    std::uint32_t size{0};
};

struct Section {
    std::string name;
    std::uint32_t virtual_address{0};
    std::uint32_t virtual_size{0};
    std::uint32_t raw_offset{0};
    std::uint32_t raw_size{0};
    std::uint32_t characteristics{0};

    std::uint64_t RawEnd() const noexcept {
        return static_cast<std::uint64_t>(raw_offset) + raw_size;
    }

    std::uint64_t VirtualEnd() const noexcept {
        return static_cast<std::uint64_t>(virtual_address) + virtual_size;
    }

    std::uint32_t MappedSize() const noexcept {
        return std::max(virtual_size, raw_size);
    }

    std::uint64_t MappedEnd() const noexcept {
        return static_cast<std::uint64_t>(virtual_address) + MappedSize();
    }
};

struct ParsedImage {
    std::uint64_t file_size{0};
    std::uint64_t optional_header_offset{0};
    std::uint64_t checksum_offset{0};
    std::uint64_t data_directory_offset{0};
    std::uint64_t certificate_directory_entry_offset{0};
    std::uint64_t section_table_offset{0};
    std::uint32_t pe_offset{0};
    std::uint32_t size_of_headers{0};
    std::uint32_t size_of_image{0};
    std::uint16_t optional_magic{0};
    std::uint16_t number_of_directories{0};
    std::uint16_t section_count{0};
    std::uint64_t max_raw_end{0};
    std::array<Directory, kMaximumDataDirectories> directories{};
    std::vector<Section> sections;
};

class Reader final {
public:
    Reader(const std::uint8_t* data, std::size_t size) noexcept
        : data_(data), size_(size) {}

    bool Has(std::uint64_t offset, std::uint64_t length) const noexcept {
        return offset <= static_cast<std::uint64_t>(size_) &&
               length <= static_cast<std::uint64_t>(size_) - offset;
    }

    std::size_t Size() const noexcept { return size_; }

    const std::uint8_t* Data() const noexcept { return data_; }

    std::uint8_t U8(std::uint64_t offset) const noexcept {
        return data_[static_cast<std::size_t>(offset)];
    }

    std::uint16_t U16(std::uint64_t offset) const noexcept {
        return static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(data_[static_cast<std::size_t>(offset)]) |
            static_cast<std::uint16_t>(
                static_cast<std::uint16_t>(
                    data_[static_cast<std::size_t>(offset + 1U)])
                << 8U));
    }

    std::uint32_t U32(std::uint64_t offset) const noexcept {
        return static_cast<std::uint32_t>(data_[static_cast<std::size_t>(offset)]) |
               (static_cast<std::uint32_t>(
                    data_[static_cast<std::size_t>(offset + 1U)])
                << 8U) |
               (static_cast<std::uint32_t>(
                    data_[static_cast<std::size_t>(offset + 2U)])
                << 16U) |
               (static_cast<std::uint32_t>(
                    data_[static_cast<std::size_t>(offset + 3U)])
                << 24U);
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
};

bool RangesOverlap(std::uint64_t first_start, std::uint64_t first_end,
                   std::uint64_t second_start,
                   std::uint64_t second_end) noexcept {
    return first_start < first_end && second_start < second_end &&
           first_start < second_end && second_start < first_end;
}

void AddDiagnostic(AuditResult& result, Code code, std::uint64_t offset,
                   std::string message, Severity severity = Severity::error) {
    result.diagnostics.push_back(
        Diagnostic{code, severity, offset, std::move(message)});
}

std::string ReadSectionName(const Reader& reader, std::uint64_t offset) {
    std::string name;
    for (std::size_t index = 0; index < 8U; ++index) {
        const std::uint8_t value = reader.U8(offset + index);
        if (value == 0U) {
            break;
        }
        if (value >= 0x20U && value <= 0x7EU) {
            name.push_back(static_cast<char>(value));
        } else {
            name.push_back('?');
        }
    }
    return name;
}

const Directory* DirectoryAt(const ParsedImage& image,
                             std::uint32_t index) noexcept {
    if (index >= image.number_of_directories) {
        return nullptr;
    }
    return &image.directories[index];
}

const Section* FindMappedSection(const ParsedImage& image,
                                 std::uint64_t rva) noexcept {
    for (const Section& section : image.sections) {
        if (rva >= section.virtual_address && rva < section.MappedEnd()) {
            return &section;
        }
    }
    return nullptr;
}

const Section* FindFileBackedSection(const ParsedImage& image,
                                     std::uint64_t rva,
                                     std::uint64_t length) noexcept {
    if (length == 0U) {
        return FindMappedSection(image, rva);
    }
    for (const Section& section : image.sections) {
        const std::uint64_t start = section.virtual_address;
        const std::uint64_t end =
            start + static_cast<std::uint64_t>(section.raw_size);
        if (rva >= start && rva < end && length <= end - rva) {
            return &section;
        }
    }
    return nullptr;
}

bool MapRvaToFile(const ParsedImage& image, std::uint64_t rva,
                  std::uint64_t length, std::uint64_t& file_offset) noexcept {
    const Section* section = FindFileBackedSection(image, rva, length);
    if (section == nullptr) {
        return false;
    }
    const std::uint64_t delta = rva - section->virtual_address;
    const std::uint64_t offset =
        static_cast<std::uint64_t>(section->raw_offset) + delta;
    if (offset > image.file_size || length > image.file_size - offset) {
        return false;
    }
    file_offset = offset;
    return true;
}

bool ParseHeaders(const Reader& reader, AuditResult& result,
                  ParsedImage& image) {
    if (!reader.Has(0, kDosHeaderSize)) {
        AddDiagnostic(result, Code::file_too_small, 0,
                      "file is smaller than the 64-byte DOS header");
        return false;
    }

    image.file_size = static_cast<std::uint64_t>(reader.Size());

    if (reader.U16(0) != kDosMagic) {
        AddDiagnostic(result, Code::invalid_dos_magic, 0,
                      "missing MZ DOS signature");
        return false;
    }

    const std::uint64_t pe_offset = reader.U32(0x3CU);
    if (pe_offset < kDosHeaderSize || (pe_offset % 4U) != 0U ||
        pe_offset > image.file_size ||
        image.file_size - pe_offset <
            static_cast<std::uint64_t>(4U + kCoffHeaderSize)) {
        AddDiagnostic(result, Code::invalid_pe_offset, 0x3CU,
                      "e_lfanew must be 4-byte aligned and point inside the file");
        return false;
    }
    image.pe_offset = static_cast<std::uint32_t>(pe_offset);

    if (reader.U32(pe_offset) != kPeSignature) {
        AddDiagnostic(result, Code::invalid_pe_signature, pe_offset,
                      "missing PE\\0\\0 signature");
        return false;
    }

    const std::uint64_t coff_offset = pe_offset + 4U;
    const std::uint16_t section_count = reader.U16(coff_offset + 2U);
    const std::uint16_t optional_size = reader.U16(coff_offset + 16U);
    if (section_count < kMinimumSectionCount ||
        section_count > kMaximumSectionCount) {
        AddDiagnostic(result, Code::invalid_coff_header, coff_offset + 2U,
                      "NumberOfSections is outside the supported PE range");
        return false;
    }
    image.section_count = section_count;

    const std::uint64_t optional_offset = coff_offset + kCoffHeaderSize;
    if (optional_size < 2U || !reader.Has(optional_offset, optional_size)) {
        AddDiagnostic(result, Code::invalid_optional_header, optional_offset,
                      "SizeOfOptionalHeader does not fit the file");
        return false;
    }
    image.optional_header_offset = optional_offset;
    image.optional_magic = reader.U16(optional_offset);

    std::uint64_t base_optional_size = 0;
    std::uint64_t number_of_directories_offset = 0;
    std::uint64_t directories_offset = 0;
    if (image.optional_magic == kPe32Magic) {
        base_optional_size = 96U;
        number_of_directories_offset = optional_offset + 92U;
        directories_offset = optional_offset + 96U;
    } else if (image.optional_magic == kPe32PlusMagic) {
        base_optional_size = 112U;
        number_of_directories_offset = optional_offset + 108U;
        directories_offset = optional_offset + 112U;
    } else {
        AddDiagnostic(result, Code::unsupported_optional_magic, optional_offset,
                      "Optional Header magic is neither PE32 (0x10b) nor PE32+ (0x20b)");
        return false;
    }

    if (optional_size < base_optional_size) {
        AddDiagnostic(result, Code::invalid_optional_header, optional_offset,
                      "Optional Header is too short for its declared format");
        return false;
    }

    const std::uint16_t number_of_directories =
        reader.U16(number_of_directories_offset);
    if (number_of_directories > kMaximumDataDirectories) {
        AddDiagnostic(result, Code::too_many_data_directories,
                      number_of_directories_offset,
                      "NumberOfRvaAndSizes exceeds the 16-entry PE limit");
        return false;
    }
    image.number_of_directories = number_of_directories;
    image.data_directory_offset = directories_offset;

    const std::uint64_t directory_bytes =
        static_cast<std::uint64_t>(number_of_directories) *
        kDataDirectoryEntrySize;
    if (directories_offset > image.file_size ||
        directory_bytes > image.file_size - directories_offset ||
        directories_offset + directory_bytes >
            optional_offset + optional_size) {
        AddDiagnostic(result, Code::invalid_data_directory_table,
                      directories_offset,
                      "data-directory array exceeds SizeOfOptionalHeader");
        return false;
    }

    for (std::uint16_t index = 0; index < number_of_directories; ++index) {
        const std::uint64_t entry_offset =
            directories_offset +
            static_cast<std::uint64_t>(index) * kDataDirectoryEntrySize;
        image.directories[index].rva = reader.U32(entry_offset);
        image.directories[index].size = reader.U32(entry_offset + 4U);
    }
    if (number_of_directories > kCertificateDirectoryIndex) {
        image.certificate_directory_entry_offset =
            directories_offset +
            static_cast<std::uint64_t>(kCertificateDirectoryIndex) *
                kDataDirectoryEntrySize;
    }

    image.checksum_offset = optional_offset + 64U;
    image.size_of_image = reader.U32(optional_offset + 56U);
    image.size_of_headers = reader.U32(optional_offset + 60U);
    const std::uint64_t section_table_offset =
        optional_offset + optional_size;
    const std::uint64_t section_table_size =
        static_cast<std::uint64_t>(section_count) * kSectionHeaderSize;
    if (image.size_of_headers < section_table_offset ||
        image.size_of_headers > image.file_size ||
        section_table_offset > image.file_size ||
        section_table_size > image.file_size - section_table_offset ||
        section_table_size > image.size_of_headers - section_table_offset) {
        AddDiagnostic(result, Code::invalid_size_of_headers,
                      optional_offset + 60U,
                      "SizeOfHeaders does not cover the PE and section headers");
        return false;
    }

    image.section_table_offset = section_table_offset;
    image.max_raw_end = image.size_of_headers;
    image.sections.reserve(section_count);

    for (std::uint16_t index = 0; index < section_count; ++index) {
        const std::uint64_t header_offset =
            section_table_offset +
            static_cast<std::uint64_t>(index) * kSectionHeaderSize;
        Section section;
        section.name = ReadSectionName(reader, header_offset);
        section.virtual_size = reader.U32(header_offset + 8U);
        section.virtual_address = reader.U32(header_offset + 12U);
        section.raw_size = reader.U32(header_offset + 16U);
        section.raw_offset = reader.U32(header_offset + 20U);
        section.characteristics = reader.U32(header_offset + 36U);

        const std::uint64_t raw_end = section.RawEnd();
        if (raw_end > kU32ExclusiveEnd) {
            AddDiagnostic(result, Code::section_raw_range_overflow,
                          header_offset + 16U,
                          "section raw interval wraps the 32-bit file-offset space");
        } else if (raw_end > image.file_size) {
            AddDiagnostic(result, Code::section_raw_out_of_bounds,
                          header_offset + 16U,
                          "section raw interval extends beyond EOF");
        }
        if (section.raw_size != 0U &&
            section.raw_offset < image.size_of_headers) {
            AddDiagnostic(result, Code::section_raw_overlaps_headers,
                          header_offset + 20U,
                          "section raw data overlaps PE headers");
        }

        const std::uint64_t virtual_end = section.VirtualEnd();
        if (virtual_end > kU32ExclusiveEnd) {
            AddDiagnostic(result, Code::section_virtual_range_overflow,
                          header_offset + 8U,
                          "section virtual interval wraps the 32-bit RVA space");
        }
        if (section.virtual_size != 0U &&
            section.virtual_address < image.size_of_headers) {
            AddDiagnostic(result, Code::section_virtual_overlaps_headers,
                          header_offset + 12U,
                          "section virtual range overlaps PE headers");
        }
        if (raw_end > image.max_raw_end && raw_end <= kU32ExclusiveEnd) {
            image.max_raw_end = raw_end;
        }
        image.sections.push_back(std::move(section));
    }

    for (std::size_t left = 0; left < image.sections.size(); ++left) {
        for (std::size_t right = left + 1U; right < image.sections.size();
             ++right) {
            const Section& first = image.sections[left];
            const Section& second = image.sections[right];
            if (RangesOverlap(first.raw_offset, first.RawEnd(),
                              second.raw_offset, second.RawEnd())) {
                AddDiagnostic(
                    result, Code::section_raw_ranges_overlap,
                    image.section_table_offset +
                        static_cast<std::uint64_t>(right) *
                            kSectionHeaderSize,
                    "section raw intervals overlap");
            }
            if (RangesOverlap(first.virtual_address, first.VirtualEnd(),
                              second.virtual_address, second.VirtualEnd())) {
                AddDiagnostic(
                    result, Code::section_virtual_ranges_overlap,
                    image.section_table_offset +
                        static_cast<std::uint64_t>(right) *
                            kSectionHeaderSize,
                    "section virtual intervals overlap");
            }
        }
    }

    return true;
}

void AuditCertificateTable(const Reader& reader, const ParsedImage& image,
                           const AuditOptions& options, AuditResult& result) {
    const Directory* certificate = DirectoryAt(
        image, static_cast<std::uint32_t>(kCertificateDirectoryIndex));
    if (certificate == nullptr ||
        (certificate->rva == 0U && certificate->size == 0U)) {
        AddDiagnostic(result, Code::certificate_table_missing, 0,
                      "DataDirectory[4] has no Authenticode certificate table",
                      options.require_authenticode_certificate
                          ? Severity::error
                          : Severity::warning);
        return;
    }
    if (certificate->rva == 0U || certificate->size == 0U) {
        AddDiagnostic(result, Code::certificate_directory_invalid,
                      image.certificate_directory_entry_offset,
                      "certificate file offset and size must both be non-zero");
        return;
    }

    const std::uint64_t certificate_offset = certificate->rva;
    const std::uint64_t certificate_size = certificate->size;
    const std::uint64_t certificate_end =
        certificate_offset + certificate_size;
    if (certificate_end < certificate_offset ||
        certificate_end > image.file_size) {
        AddDiagnostic(result, Code::certificate_range_out_of_bounds,
                      image.certificate_directory_entry_offset,
                      "certificate table range is outside the file");
        return;
    }
    if ((certificate_offset % 8U) != 0U) {
        AddDiagnostic(result, Code::certificate_offset_unaligned,
                      image.certificate_directory_entry_offset,
                      "certificate table file offset is not 8-byte aligned");
    }
    if (certificate_offset < image.max_raw_end) {
        AddDiagnostic(
            result, Code::certificate_offset_before_sections,
            image.certificate_directory_entry_offset,
            "certificate table starts before the end of a section's raw data");
    }

    std::uint64_t cursor = certificate_offset;
    std::size_t count = 0;
    bool chain_complete = true;
    while (cursor < certificate_end) {
        const std::uint64_t remaining = certificate_end - cursor;
        if (remaining < kWinCertificateHeaderSize) {
            AddDiagnostic(result, Code::certificate_chain_bounds, cursor,
                          "truncated WIN_CERTIFICATE header");
            chain_complete = false;
            break;
        }
        if (count >= kMaximumCertificateCount) {
            AddDiagnostic(result, Code::certificate_chain_too_long, cursor,
                          "WIN_CERTIFICATE chain exceeds the safety limit");
            chain_complete = false;
            break;
        }

        const std::uint32_t length = reader.U32(cursor);
        const std::uint16_t revision = reader.U16(cursor + 4U);
        const std::uint16_t type = reader.U16(cursor + 6U);
        if (length < kWinCertificateHeaderSize) {
            AddDiagnostic(result, Code::certificate_length_invalid, cursor,
                          "WIN_CERTIFICATE.dwLength is smaller than 8");
            chain_complete = false;
            break;
        }
        if (revision != kWinCertificateRevision) {
            AddDiagnostic(result, Code::certificate_revision_unsupported,
                          cursor + 4U,
                          "WIN_CERTIFICATE.wRevision is not 0x0200");
        }
        if (type != kWinCertificateTypePkcsSignedData) {
            AddDiagnostic(result, Code::certificate_type_unsupported,
                          cursor + 6U,
                          "WIN_CERTIFICATE.wCertificateType is not 0x0002");
        }
        if (static_cast<std::uint64_t>(length) > remaining) {
            AddDiagnostic(result, Code::certificate_chain_bounds, cursor,
                          "WIN_CERTIFICATE.dwLength exceeds the certificate table");
            chain_complete = false;
            break;
        }

        const std::uint64_t aligned_length =
            (static_cast<std::uint64_t>(length) + 7U) & ~std::uint64_t{7U};
        const std::uint64_t next = cursor + aligned_length;
        if (next < cursor || next > certificate_end) {
            AddDiagnostic(result, Code::certificate_chain_bounds, cursor,
                          "aligned WIN_CERTIFICATE length exceeds the certificate table");
            chain_complete = false;
            break;
        }
        for (std::uint64_t padding = cursor + length; padding < next;
             ++padding) {
            if (reader.U8(padding) != 0U) {
                AddDiagnostic(result, Code::certificate_padding_nonzero, padding,
                              "non-zero bytes hide in WIN_CERTIFICATE alignment padding");
            }
        }

        result.certificates.push_back(CertificateInfo{
            cursor, length, revision, type});
        ++count;
        cursor = next;
    }

    if (chain_complete && cursor != certificate_end) {
        AddDiagnostic(result, Code::certificate_chain_bounds, cursor,
                      "WIN_CERTIFICATE chain does not consume DataDirectory[4]");
    }
    if (certificate_end != image.file_size) {
        AddDiagnostic(
            result, Code::certificate_overlay, certificate_end,
            "unauthenticated bytes exist between the certificate table and EOF");
    }
}

bool RelocationWidth(std::uint16_t type, std::uint32_t& width) noexcept {
    switch (type) {
        case 1U:
        case 2U:
        case 4U:
            width = 2U;
            return true;
        case 3U:
        case 5U:
        case 7U:
        case 9U:
            width = 4U;
            return true;
        case 10U:
            width = 8U;
            return true;
        default:
            return false;
    }
}

void AuditRelocations(const Reader& reader, const ParsedImage& image,
                      AuditResult& result) {
    const Directory* directory = DirectoryAt(
        image, static_cast<std::uint32_t>(kRelocationDirectoryIndex));
    if (directory == nullptr ||
        (directory->rva == 0U && directory->size == 0U)) {
        return;
    }
    if (directory->rva == 0U || directory->size == 0U) {
        AddDiagnostic(result, Code::relocation_directory_invalid,
                      image.data_directory_offset +
                          static_cast<std::uint64_t>(kRelocationDirectoryIndex) *
                              kDataDirectoryEntrySize,
                      "relocation directory RVA and size must both be non-zero");
        return;
    }

    const std::uint64_t directory_end =
        static_cast<std::uint64_t>(directory->rva) + directory->size;
    std::uint64_t file_offset = 0;
    if (directory_end > kU32ExclusiveEnd ||
        !MapRvaToFile(image, directory->rva, directory->size, file_offset)) {
        AddDiagnostic(result, Code::relocation_directory_out_of_bounds,
                      image.data_directory_offset +
                          static_cast<std::uint64_t>(kRelocationDirectoryIndex) *
                              kDataDirectoryEntrySize,
                      "relocation directory is not fully backed by a section");
        return;
    }
    if ((directory->rva % 4U) != 0U) {
        AddDiagnostic(result, Code::relocation_directory_unaligned,
                      file_offset,
                      "relocation directory RVA is not 4-byte aligned");
    }

    std::uint64_t cursor_rva = directory->rva;
    std::uint64_t cursor_file = file_offset;
    while (cursor_rva < directory_end) {
        const std::uint64_t remaining = directory_end - cursor_rva;
        if (remaining < 8U) {
            AddDiagnostic(result, Code::relocation_block_out_of_bounds,
                          cursor_file,
                          "relocation directory ends inside a block header");
            break;
        }

        const std::uint32_t block_rva = reader.U32(cursor_file);
        const std::uint32_t block_size = reader.U32(cursor_file + 4U);
        if (block_size < 8U) {
            AddDiagnostic(result, Code::relocation_block_size_invalid,
                          cursor_file + 4U,
                          "IMAGE_BASE_RELOCATION.SizeOfBlock is smaller than 8");
            break;
        }
        if ((block_size % 4U) != 0U) {
            AddDiagnostic(result, Code::relocation_block_alignment_invalid,
                          cursor_file + 4U,
                          "IMAGE_BASE_RELOCATION.SizeOfBlock is not 4-byte aligned");
        }
        if (static_cast<std::uint64_t>(block_size) > remaining) {
            AddDiagnostic(result, Code::relocation_block_out_of_bounds,
                          cursor_file + 4U,
                          "IMAGE_BASE_RELOCATION block exceeds the directory");
            break;
        }
        if ((block_rva % 4U) != 0U) {
            AddDiagnostic(result, Code::relocation_block_alignment_invalid,
                          cursor_file,
                          "IMAGE_BASE_RELOCATION.VirtualAddress is not 4-byte aligned");
        }

        ++result.relocations.block_count;
        const std::size_t entry_count =
            static_cast<std::size_t>((block_size - 8U) / 2U);
        std::size_t entry_index = 0;
        while (entry_index < entry_count) {
            const std::uint64_t entry_file_offset =
                cursor_file + 8U +
                static_cast<std::uint64_t>(entry_index) * 2U;
            const std::uint16_t entry = reader.U16(entry_file_offset);
            ++result.relocations.entry_count;

            const std::uint16_t type =
                static_cast<std::uint16_t>(entry >> 12U);
            const std::uint16_t offset =
                static_cast<std::uint16_t>(entry & 0x0FFFU);
            if (type != 0U) {
                ++result.relocations.applied_entry_count;
                std::uint32_t width = 0;
                if (!RelocationWidth(type, width)) {
                    AddDiagnostic(result, Code::relocation_type_unsupported,
                                  entry_file_offset,
                                  "unsupported IMAGE_REL_BASED_* relocation type");
                } else {
                    const std::uint64_t target =
                        static_cast<std::uint64_t>(block_rva) + offset;
                    const std::uint64_t target_end = target + width;
                    if (target_end > kU32ExclusiveEnd) {
                        AddDiagnostic(result, Code::relocation_target_overflow,
                                      entry_file_offset,
                                      "relocation patch wraps the 32-bit RVA space");
                    } else if (target < image.size_of_headers) {
                        AddDiagnostic(result, Code::relocation_target_in_headers,
                                      entry_file_offset,
                                      "relocation patch would modify PE headers");
                    } else {
                        const Section* section =
                            FindMappedSection(image, target);
                        if (section == nullptr ||
                            target_end > section->MappedEnd()) {
                            AddDiagnostic(
                                result, Code::relocation_target_out_of_bounds,
                                entry_file_offset,
                                "relocation patch is outside every mapped section");
                        }
                    }
                }
                if (type == 4U && entry_index + 1U >= entry_count) {
                    AddDiagnostic(
                        result, Code::relocation_block_out_of_bounds,
                        entry_file_offset,
                        "IMAGE_REL_BASED_HIGHADJ is missing its addend entry");
                }
            }

            if (type == 4U) {
                ++entry_index;
            }
            ++entry_index;
        }

        cursor_rva += block_size;
        cursor_file += block_size;
    }
}

bool ReadDllName(const Reader& reader, const ParsedImage& image,
                 std::uint32_t rva, std::string& name,
                 AuditResult& result) {
    const Section* section = FindFileBackedSection(image, rva, 1U);
    if (section == nullptr) {
        AddDiagnostic(result, Code::delay_load_field_out_of_bounds, rva,
                      "delay-load DLL name is not file-backed by a section");
        return false;
    }

    const std::uint64_t offset =
        static_cast<std::uint64_t>(section->raw_offset) +
        (static_cast<std::uint64_t>(rva) - section->virtual_address);
    const std::uint64_t section_end =
        std::min(image.file_size, section->RawEnd());
    std::uint64_t cursor = offset;
    while (cursor < section_end && reader.U8(cursor) != 0U) {
        if (name.size() >= kMaximumDllNameLength) {
            AddDiagnostic(result, Code::delay_load_name_invalid, rva,
                          "delay-load DLL name exceeds the safety limit");
            return false;
        }
        const std::uint8_t value = reader.U8(cursor);
        if (value < 0x20U || value == 0x7FU) {
            AddDiagnostic(result, Code::delay_load_name_invalid, cursor,
                          "delay-load DLL name contains a control character");
            return false;
        }
        name.push_back(static_cast<char>(value));
        ++cursor;
    }
    if (cursor >= section_end) {
        AddDiagnostic(result, Code::delay_load_name_invalid, rva,
                      "delay-load DLL name is not NUL-terminated inside its section");
        return false;
    }
    if (name.empty()) {
        AddDiagnostic(result, Code::delay_load_name_invalid, rva,
                      "delay-load DLL name is empty");
        return false;
    }

    bool traversal = name.find("..") != std::string::npos;
    traversal = traversal || name.find('/') != std::string::npos;
    traversal = traversal || name.find('\\') != std::string::npos;
    traversal = traversal || name.find(':') != std::string::npos;
    if (traversal) {
        AddDiagnostic(result, Code::delay_load_path_traversal, rva,
                      "delay-load DLL name contains a path or traversal character");
        return false;
    }
    return true;
}

void ValidateDelayLoadPointer(const ParsedImage& image, std::uint32_t rva,
                              const char* field_name, AuditResult& result) {
    if (rva == 0U) {
        AddDiagnostic(result, Code::delay_load_field_missing, 0,
                      std::string("delay-load ") + field_name +
                          " RVA is zero");
        return;
    }
    if (static_cast<std::uint64_t>(rva) < image.size_of_headers ||
        FindMappedSection(image, rva) == nullptr) {
        AddDiagnostic(result, Code::delay_load_field_out_of_bounds, rva,
                      std::string("delay-load ") + field_name +
                          " does not point into a mapped section");
    }
}

void AuditDelayLoad(const Reader& reader, const ParsedImage& image,
                    AuditResult& result) {
    const Directory* directory = DirectoryAt(
        image, static_cast<std::uint32_t>(kDelayLoadDirectoryIndex));
    if (directory == nullptr ||
        (directory->rva == 0U && directory->size == 0U)) {
        return;
    }
    if (directory->rva == 0U || directory->size == 0U) {
        AddDiagnostic(result, Code::delay_load_directory_invalid,
                      image.data_directory_offset +
                          static_cast<std::uint64_t>(kDelayLoadDirectoryIndex) *
                              kDataDirectoryEntrySize,
                      "delay-load directory RVA and size must both be non-zero");
        return;
    }
    if ((directory->size % kDelayLoadDescriptorSize) != 0U) {
        AddDiagnostic(result, Code::delay_load_directory_unaligned,
                      image.data_directory_offset +
                          static_cast<std::uint64_t>(kDelayLoadDirectoryIndex) *
                              kDataDirectoryEntrySize,
                      "delay-load directory size is not a multiple of 32");
        return;
    }
    if ((directory->rva % 4U) != 0U) {
        AddDiagnostic(result, Code::delay_load_directory_unaligned,
                      image.data_directory_offset +
                          static_cast<std::uint64_t>(kDelayLoadDirectoryIndex) *
                              kDataDirectoryEntrySize,
                      "delay-load directory RVA is not 4-byte aligned");
    }

    std::uint64_t file_offset = 0;
    if (!MapRvaToFile(image, directory->rva, directory->size, file_offset)) {
        AddDiagnostic(result, Code::delay_load_directory_out_of_bounds,
                      image.data_directory_offset +
                          static_cast<std::uint64_t>(kDelayLoadDirectoryIndex) *
                              kDataDirectoryEntrySize,
                      "delay-load directory is not fully backed by a section");
        return;
    }

    const std::size_t descriptor_count =
        static_cast<std::size_t>(directory->size / kDelayLoadDescriptorSize);
    if (descriptor_count > kMaximumDelayLoadCount) {
        AddDiagnostic(result, Code::delay_load_directory_invalid, file_offset,
                      "delay-load descriptor count exceeds the safety limit");
        return;
    }

    bool terminated = false;
    for (std::size_t index = 0; index < descriptor_count; ++index) {
        const std::uint64_t offset =
            file_offset +
            static_cast<std::uint64_t>(index) * kDelayLoadDescriptorSize;
        const std::uint32_t attributes = reader.U32(offset);
        const std::uint32_t dll_name_rva = reader.U32(offset + 4U);
        const std::uint32_t module_handle_rva = reader.U32(offset + 8U);
        const std::uint32_t iat_rva = reader.U32(offset + 12U);
        const std::uint32_t int_rva = reader.U32(offset + 16U);
        const std::uint32_t bound_iat_rva = reader.U32(offset + 20U);
        const std::uint32_t unload_iat_rva = reader.U32(offset + 24U);
        const std::uint32_t timestamp = reader.U32(offset + 28U);
        const bool all_zero =
            attributes == 0U && dll_name_rva == 0U &&
            module_handle_rva == 0U && iat_rva == 0U && int_rva == 0U &&
            bound_iat_rva == 0U && unload_iat_rva == 0U && timestamp == 0U;
        if (all_zero) {
            terminated = true;
            for (std::size_t rest = index + 1U; rest < descriptor_count;
                 ++rest) {
                const std::uint64_t rest_offset =
                    file_offset +
                    static_cast<std::uint64_t>(rest) *
                        kDelayLoadDescriptorSize;
                bool nonzero = false;
                for (std::size_t byte = 0; byte < kDelayLoadDescriptorSize;
                     ++byte) {
                    if (reader.U8(rest_offset + byte) != 0U) {
                        nonzero = true;
                        break;
                    }
                }
                if (nonzero) {
                    AddDiagnostic(
                        result, Code::delay_load_descriptor_after_terminator,
                        rest_offset,
                        "delay-load data follows the NULL terminator");
                    break;
                }
            }
            break;
        }

        if ((attributes & 1U) == 0U) {
            AddDiagnostic(result, Code::delay_load_non_rva_mode, offset,
                          "delay-load descriptor does not use RVA-based fields");
            continue;
        }
        if ((attributes & ~1U) != 0U) {
            AddDiagnostic(result, Code::delay_load_attributes_invalid,
                          offset,
                          "delay-load descriptor has unknown attribute bits");
        }

        ValidateDelayLoadPointer(image, dll_name_rva, "DLL name", result);
        ValidateDelayLoadPointer(image, module_handle_rva, "module handle",
                                 result);
        ValidateDelayLoadPointer(image, iat_rva, "IAT", result);
        ValidateDelayLoadPointer(image, int_rva, "INT", result);

        const Section* iat_section = FindMappedSection(image, iat_rva);
        if (iat_section != nullptr) {
            if ((iat_section->characteristics & kScnMemExecute) != 0U) {
                AddDiagnostic(result, Code::delay_load_iat_executable, iat_rva,
                              "delay-load IAT is placed in an executable section");
            } else if ((iat_section->characteristics & kScnMemWrite) == 0U) {
                AddDiagnostic(result, Code::delay_load_iat_not_writable, iat_rva,
                              "delay-load IAT is not in a writable section");
            }
        }

        std::string dll_name;
        if (dll_name_rva != 0U) {
            (void)ReadDllName(reader, image, dll_name_rva, dll_name, result);
        }
        result.delay_loads.push_back(DelayLoadInfo{
            attributes, dll_name_rva, module_handle_rva, iat_rva, int_rva,
            std::move(dll_name)});
    }

    if (!terminated) {
        AddDiagnostic(result, Code::delay_load_terminator_missing,
                      file_offset,
                      "delay-load descriptor array has no NULL terminator");
    }
}

void ComputeAuthenticodeDigest(const Reader& reader,
                               const ParsedImage& image,
                               AuditResult& result) {
    if (image.number_of_directories <= kCertificateDirectoryIndex) {
        return;
    }
    const Directory& certificate =
        image.directories[kCertificateDirectoryIndex];
    if (image.checksum_offset + 4U > image.certificate_directory_entry_offset ||
        image.certificate_directory_entry_offset + 8U > image.file_size) {
        AddDiagnostic(result, Code::authenticode_hash_range_invalid,
                      image.certificate_directory_entry_offset,
                      "Authenticode exclusion ranges are out of order");
        return;
    }

    const bool has_certificate =
        certificate.rva != 0U && certificate.size != 0U;
    const std::uint64_t certificate_offset = certificate.rva;
    const std::uint64_t certificate_size = certificate.size;
    const std::uint64_t certificate_end =
        certificate_offset + certificate_size;
    if (has_certificate &&
        (certificate_end < certificate_offset ||
         certificate_end > image.file_size ||
         certificate_offset < image.certificate_directory_entry_offset + 8U)) {
        AddDiagnostic(result, Code::authenticode_hash_range_invalid,
                      image.certificate_directory_entry_offset,
                      "certificate table cannot be excluded from the file hash");
        return;
    }

    Sha256 hash;
    bool ranges_ok = true;
    auto append_range = [&](std::uint64_t begin, std::uint64_t end) {
        if (end < begin || begin > image.file_size ||
            end > image.file_size) {
            ranges_ok = false;
            return;
        }
        if (end != begin) {
            hash.Update(reader.Data() + static_cast<std::size_t>(begin),
                        static_cast<std::size_t>(end - begin));
        }
    };

    append_range(0U, image.checksum_offset);
    append_range(image.checksum_offset + 4U,
                 image.certificate_directory_entry_offset);
    std::uint64_t cursor =
        image.certificate_directory_entry_offset + 8U;
    if (has_certificate) {
        append_range(cursor, certificate_offset);
        cursor = certificate_end;
    }
    append_range(cursor, image.file_size);

    if (!ranges_ok) {
        AddDiagnostic(result, Code::authenticode_hash_range_invalid, 0,
                      "Authenticode hash excludes overlap or leave the file");
        return;
    }

    const std::array<std::uint8_t, 32> digest = hash.Final();
    result.authenticode_sha256 = Digest{digest, ToHex(digest)};
}

}  // namespace

bool AuditResult::ok() const noexcept {
    return !has_error();
}

bool AuditResult::has(Code code) const noexcept {
    return first(code) != nullptr;
}

bool AuditResult::has_error() const noexcept {
    for (const Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.severity == Severity::error) {
            return true;
        }
    }
    return false;
}

const Diagnostic* AuditResult::first(Code code) const noexcept {
    for (const Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.code == code) {
            return &diagnostic;
        }
    }
    return nullptr;
}

AuditResult Audit(const std::uint8_t* data, std::size_t size,
                  const AuditOptions& options) {
    AuditResult result;
    if (data == nullptr && size != 0U) {
        AddDiagnostic(result, Code::null_input, 0,
                      "non-empty input has a null data pointer");
        return result;
    }
    if (size == 0U) {
        AddDiagnostic(result, Code::file_too_small, 0, "input file is empty");
        return result;
    }

    const Reader reader(data, size);
    ParsedImage image;
    if (!ParseHeaders(reader, result, image)) {
        return result;
    }

    result.sections.reserve(image.sections.size());
    for (const Section& section : image.sections) {
        result.sections.push_back(SectionInfo{
            section.name, section.virtual_address, section.virtual_size,
            section.raw_offset, section.raw_size, section.characteristics});
    }

    AuditCertificateTable(reader, image, options, result);
    AuditRelocations(reader, image, result);
    AuditDelayLoad(reader, image, result);
    ComputeAuthenticodeDigest(reader, image, result);
    return result;
}

bool VerifyAuthenticodeSha256(
    const AuditResult& result,
    const std::array<std::uint8_t, 32>& expected) noexcept {
    return result.authenticode_sha256.has_value() &&
           result.authenticode_sha256->bytes == expected;
}

}  // namespace pe_audit
