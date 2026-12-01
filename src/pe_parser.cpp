#include "peauth/pe.hpp"

#include <algorithm>
#include <cstring>

namespace peauth {

namespace {

constexpr std::size_t kDosHeaderSize = 64;          // sizeof(IMAGE_DOS_HEADER)
constexpr std::size_t kElfanewFieldOffset = 0x3c;  // e_lfanew inside DOS header
constexpr std::size_t kPeSignatureSize = 4;         // "PE\0\0"
constexpr std::size_t kCoffHeaderSize = 20;         // sizeof(IMAGE_FILE_HEADER)
constexpr std::size_t kOptionalMagicOffset = 0;
constexpr std::size_t kOptionalSizeOfHeadersOffset = 60;
constexpr std::size_t kOptionalCheckSumOffset = 64;
constexpr std::size_t kDataDirectoryStartPe32 = 96;    // after the 96-byte fixed part
constexpr std::size_t kDataDirectoryStartPe32Plus = 112;
constexpr std::size_t kNumberOfDataDirectories = 16;
constexpr std::size_t kSecurityDirectoryIndex = 4;     // IMAGE_DIRECTORY_ENTRY_SECURITY
constexpr std::size_t kDataDirectoryEntrySize = 8;
constexpr std::size_t kOptionalHeaderMinSizePe32 =
    kDataDirectoryStartPe32 + kNumberOfDataDirectories * kDataDirectoryEntrySize;  // 224
constexpr std::size_t kOptionalHeaderMinSizePe32Plus =
    kDataDirectoryStartPe32Plus + kNumberOfDataDirectories * kDataDirectoryEntrySize;  // 240
constexpr std::size_t kSectionHeaderSize = 40;  // sizeof(IMAGE_SECTION_HEADER)

constexpr std::uint16_t kOptionalMagicPe32 = 0x010b;
constexpr std::uint16_t kOptionalMagicPe32Plus = 0x020b;

bool rangesOverlap(std::uint64_t start_a, std::uint64_t end_a,
                   std::uint64_t start_b, std::uint64_t end_b) noexcept {
    return start_a < end_b && start_b < end_a;
}

}  // namespace

const char* errorCodeToString(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok:
            return "ok";
        case ErrorCode::EmptyInput:
            return "empty input";
        case ErrorCode::TruncatedFile:
            return "file truncated before required PE structures";
        case ErrorCode::BadDosMagic:
            return "missing MZ DOS signature";
        case ErrorCode::BadElfanew:
            return "invalid e_lfanew (out of bounds or misaligned)";
        case ErrorCode::BadPeSignature:
            return "missing PE\\0\\0 signature at e_lfanew";
        case ErrorCode::TruncatedPeHeader:
            return "PE/Optional header extends past end of file";
        case ErrorCode::UnsupportedOptionalMagic:
            return "optional header magic is neither 0x10b (PE32) nor 0x20b (PE32+)";
        case ErrorCode::BadOptionalHeaderSize:
            return "SizeOfOptionalHeader inconsistent with PE32/PE32+ layout";
        case ErrorCode::BadSectionTable:
            return "section table extends past SizeOfHeaders";
        case ErrorCode::SizeOfHeadersOutOfBounds:
            return "SizeOfHeaders is zero or exceeds file size";
        case ErrorCode::SectionRawOutOfBounds:
            return "section raw data range is outside the file or overlaps headers";
        case ErrorCode::SectionOverlap:
            return "section file raw ranges overlap";
        case ErrorCode::CertificateTruncated:
            return "attribute certificate table extends past end of file";
        case ErrorCode::CertificateOverlapsSection:
            return "attribute certificate table overlaps section raw data";
        case ErrorCode::NoSecurityDirectory:
            return "IMAGE_DIRECTORY_ENTRY_SECURITY is empty (PE is not Authenticode signed)";
        case ErrorCode::BadCertificateHeader:
            return "malformed WIN_CERTIFICATE header";
        case ErrorCode::CertificateRevisionMismatch:
            return "WIN_CERTIFICATE wRevision is not 0x0200";
        case ErrorCode::CertificateTypeMismatch:
            return "WIN_CERTIFICATE wCertificateType is not 0x0002 (PKCS#7)";
        case ErrorCode::CertificateNotAtEnd:
            return "attribute certificate table is not at the physical end of file (trailing overlay)";
        case ErrorCode::CertificateTableSizeMismatch:
            return "WIN_CERTIFICATE chain does not match security directory size";
        case ErrorCode::CertPaddingTooLarge:
            return "WIN_CERTIFICATE dwLength exceeds DER length plus 8-byte alignment padding (CVE-2013-3900)";
        case ErrorCode::CertPaddingInvalid:
            return "WIN_CERTIFICATE alignment padding is non-canonical or contains data";
        case ErrorCode::BadDerEncoding:
            return "malformed ASN.1 DER in PKCS#7 certificate";
        case ErrorCode::SpcContentNotFound:
            return "SpcIndirectDataContent/DigestInfo not found in PKCS#7";
        case ErrorCode::DigestAlgorithmUnsupported:
            return "certificate digest algorithm is not SHA-256";
        case ErrorCode::DigestLengthInvalid:
            return "declared digest length is not 32 bytes";
        case ErrorCode::DigestMismatch:
            return "recomputed PE SHA-256 does not match certificate digest";
        case ErrorCode::InvalidArgument:
            return "invalid argument";
    }
    return "unknown error";
}

std::uint16_t readLeU16(const std::uint8_t* pointer) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(pointer[0]) |
        (static_cast<std::uint16_t>(pointer[1]) << 8));
}

std::uint32_t readLeU32(const std::uint8_t* pointer) noexcept {
    return static_cast<std::uint32_t>(pointer[0]) |
           (static_cast<std::uint32_t>(pointer[1]) << 8) |
           (static_cast<std::uint32_t>(pointer[2]) << 16) |
           (static_cast<std::uint32_t>(pointer[3]) << 24);
}

std::uint64_t readLeU64(const std::uint8_t* pointer) noexcept {
    return static_cast<std::uint64_t>(readLeU32(pointer)) |
           (static_cast<std::uint64_t>(readLeU32(pointer + 4)) << 32);
}

ParsePeResult parsePe(const std::uint8_t* data, std::size_t size) {
    ParsePeResult result;
    PeInfo& pe = result.pe;
    pe.file_size = size;

    if (data == nullptr || size == 0) {
        result.error = ErrorCode::EmptyInput;
        return result;
    }
    if (size < kDosHeaderSize) {
        result.error = ErrorCode::TruncatedFile;
        return result;
    }
    if (data[0] != 'M' || data[1] != 'Z') {
        result.error = ErrorCode::BadDosMagic;
        return result;
    }

    const std::uint32_t e_lfanew = readLeU32(data + kElfanewFieldOffset);
    pe.e_lfanew = e_lfanew;

    // e_lfanew must point at or after the 64-byte DOS header and leave room
    // for the PE signature, COFF header and optional-header Magic field.
    const std::uint64_t min_bytes_after_elfanew =
        static_cast<std::uint64_t>(kPeSignatureSize) + kCoffHeaderSize + 2u;
    if (e_lfanew < kDosHeaderSize ||
        static_cast<std::uint64_t>(e_lfanew) + min_bytes_after_elfanew > size) {
        result.error = ErrorCode::BadElfanew;
        return result;
    }

    const std::size_t pe_offset = static_cast<std::size_t>(e_lfanew);
    pe.pe_signature_offset = pe_offset;
    if (data[pe_offset + 0] != 'P' || data[pe_offset + 1] != 'E' ||
        data[pe_offset + 2] != 0 || data[pe_offset + 3] != 0) {
        result.error = ErrorCode::BadPeSignature;
        return result;
    }

    const std::size_t coff_offset = pe_offset + kPeSignatureSize;
    pe.coff_header_offset = coff_offset;
    pe.machine = readLeU16(data + coff_offset + 0);
    pe.number_of_sections = readLeU16(data + coff_offset + 2);
    pe.size_of_optional_header = readLeU16(data + coff_offset + 16);
    pe.coff_characteristics = readLeU16(data + coff_offset + 18);

    const std::size_t optional_offset = coff_offset + kCoffHeaderSize;
    pe.optional_header_offset = optional_offset;

    const std::uint16_t optional_magic =
        readLeU16(data + optional_offset + kOptionalMagicOffset);
    if (optional_magic == kOptionalMagicPe32) {
        pe.magic = PeMagic::Pe32;
    } else if (optional_magic == kOptionalMagicPe32Plus) {
        pe.magic = PeMagic::Pe32Plus;
    } else {
        result.error = ErrorCode::UnsupportedOptionalMagic;
        return result;
    }

    const std::size_t data_directory_start =
        (pe.magic == PeMagic::Pe32) ? kDataDirectoryStartPe32
                                    : kDataDirectoryStartPe32Plus;
    const std::size_t optional_header_min_size =
        (pe.magic == PeMagic::Pe32) ? kOptionalHeaderMinSizePe32
                                    : kOptionalHeaderMinSizePe32Plus;

    if (pe.size_of_optional_header < optional_header_min_size) {
        result.error = ErrorCode::BadOptionalHeaderSize;
        return result;
    }
    if (static_cast<std::uint64_t>(optional_offset) + pe.size_of_optional_header >
        size) {
        result.error = ErrorCode::TruncatedPeHeader;
        return result;
    }

    pe.size_of_headers = readLeU32(data + optional_offset + kOptionalSizeOfHeadersOffset);
    pe.checksum = readLeU32(data + optional_offset + kOptionalCheckSumOffset);
    pe.checksum_offset = optional_offset + kOptionalCheckSumOffset;

    const std::size_t security_directory_within_optional =
        data_directory_start + kSecurityDirectoryIndex * kDataDirectoryEntrySize;
    pe.security_directory_offset =
        optional_offset + security_directory_within_optional;

    if (security_directory_within_optional + kDataDirectoryEntrySize >
        pe.size_of_optional_header) {
        result.error = ErrorCode::BadOptionalHeaderSize;
        return result;
    }

    pe.security_cert_file_offset =
        readLeU32(data + pe.security_directory_offset + 0);
    pe.security_cert_table_size =
        readLeU32(data + pe.security_directory_offset + 4);

    // SizeOfHeaders must cover the DOS stub, PE/COFF/Optional headers and the
    // full section table, and must itself reside inside the file.
    if (pe.size_of_headers == 0 ||
        static_cast<std::uint64_t>(pe.size_of_headers) > size) {
        result.error = ErrorCode::SizeOfHeadersOutOfBounds;
        return result;
    }

    const std::size_t section_table_offset =
        optional_offset + pe.size_of_optional_header;
    pe.section_table_offset = section_table_offset;
    const std::uint64_t section_table_end =
        static_cast<std::uint64_t>(section_table_offset) +
        static_cast<std::uint64_t>(pe.number_of_sections) * kSectionHeaderSize;

    if (section_table_end > static_cast<std::uint64_t>(pe.size_of_headers)) {
        result.error = ErrorCode::BadSectionTable;
        return result;
    }
    if (section_table_end > size) {
        result.error = ErrorCode::TruncatedPeHeader;
        return result;
    }

    pe.sections.reserve(static_cast<std::size_t>(pe.number_of_sections));
    for (std::uint16_t index = 0; index < pe.number_of_sections; ++index) {
        const std::size_t header_offset =
            section_table_offset + static_cast<std::size_t>(index) * kSectionHeaderSize;
        SectionHeader section;
        section.header_offset = header_offset;

        char name_buffer[9] = {};
        std::memcpy(name_buffer, data + header_offset, 8);
        name_buffer[8] = '\0';
        section.name = name_buffer;  // std::string stops at the embedded NUL

        section.virtual_size = readLeU32(data + header_offset + 8);
        section.virtual_address = readLeU32(data + header_offset + 12);
        section.size_of_raw_data = readLeU32(data + header_offset + 16);
        section.pointer_to_raw_data = readLeU32(data + header_offset + 20);
        section.pointer_to_relocations = readLeU32(data + header_offset + 24);
        section.pointer_to_linenumbers = readLeU32(data + header_offset + 28);
        section.number_of_relocations = readLeU16(data + header_offset + 32);
        section.number_of_linenumbers = readLeU16(data + header_offset + 34);
        section.characteristics = readLeU32(data + header_offset + 36);

        pe.sections.push_back(std::move(section));
    }

    // Validate every non-empty raw section range: raw data must live after the
    // header region and fully inside the file (u32 + u32 cannot overflow u64).
    for (const SectionHeader& section : pe.sections) {
        if (section.size_of_raw_data == 0) {
            continue;
        }
        const std::uint64_t raw_start = section.pointer_to_raw_data;
        const std::uint64_t raw_end =
            raw_start + static_cast<std::uint64_t>(section.size_of_raw_data);
        if (raw_start < pe.size_of_headers || raw_end > size) {
            result.error = ErrorCode::SectionRawOutOfBounds;
            return result;
        }
    }

    // Reject overlapping section file ranges (section-table confusion attack).
    std::vector<std::size_t> ordered_indices;
    ordered_indices.reserve(pe.sections.size());
    for (std::size_t i = 0; i < pe.sections.size(); ++i) {
        ordered_indices.push_back(i);
    }
    std::sort(ordered_indices.begin(), ordered_indices.end(),
              [&pe](std::size_t lhs, std::size_t rhs) {
                  const SectionHeader& a = pe.sections[lhs];
                  const SectionHeader& b = pe.sections[rhs];
                  if (a.pointer_to_raw_data != b.pointer_to_raw_data) {
                      return a.pointer_to_raw_data < b.pointer_to_raw_data;
                  }
                  return a.size_of_raw_data < b.size_of_raw_data;
              });

    for (std::size_t i = 1; i < ordered_indices.size(); ++i) {
        const SectionHeader& previous = pe.sections[ordered_indices[i - 1]];
        const SectionHeader& current = pe.sections[ordered_indices[i]];
        if (previous.size_of_raw_data == 0 || current.size_of_raw_data == 0) {
            continue;
        }
        const std::uint64_t previous_end =
            static_cast<std::uint64_t>(previous.pointer_to_raw_data) +
            previous.size_of_raw_data;
        const std::uint64_t current_start = current.pointer_to_raw_data;
        if (current_start < previous_end) {
            result.error = ErrorCode::SectionOverlap;
            return result;
        }
    }

    // The security directory uses a *file offset* (not an RVA) for the
    // attribute certificate table. Validate its declared extent and make sure
    // it does not collide with section raw data.
    if (pe.security_cert_file_offset != 0) {
        const std::uint64_t cert_start = pe.security_cert_file_offset;
        const std::uint64_t cert_end =
            cert_start + static_cast<std::uint64_t>(pe.security_cert_table_size);
        if (cert_end > size || cert_start > size) {
            result.error = ErrorCode::CertificateTruncated;
            return result;
        }
        for (const SectionHeader& section : pe.sections) {
            if (section.size_of_raw_data == 0) {
                continue;
            }
            const std::uint64_t section_start = section.pointer_to_raw_data;
            const std::uint64_t section_end =
                section_start + static_cast<std::uint64_t>(section.size_of_raw_data);
            if (rangesOverlap(cert_start, cert_end, section_start, section_end)) {
                result.error = ErrorCode::CertificateOverlapsSection;
                return result;
            }
        }
    }

    result.error = ErrorCode::Ok;
    return result;
}

ParsePeResult parsePe(const std::vector<std::uint8_t>& bytes) {
    return parsePe(bytes.empty() ? nullptr : bytes.data(), bytes.size());
}

}  // namespace peauth
