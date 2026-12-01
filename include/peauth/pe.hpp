#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace peauth {

// Stable, machine-readable failure codes. `Ok` means the structure parsed and
// (for verification) the digest chain matched.
enum class ErrorCode : int {
    Ok = 0,
    EmptyInput,
    TruncatedFile,
    BadDosMagic,
    BadElfanew,
    BadPeSignature,
    TruncatedPeHeader,
    UnsupportedOptionalMagic,
    BadOptionalHeaderSize,
    BadSectionTable,
    SizeOfHeadersOutOfBounds,
    SectionRawOutOfBounds,
    SectionOverlap,
    CertificateTruncated,
    CertificateOverlapsSection,
    NoSecurityDirectory,
    BadCertificateHeader,
    CertificateRevisionMismatch,
    CertificateTypeMismatch,
    CertificateNotAtEnd,
    CertificateTableSizeMismatch,
    CertPaddingTooLarge,
    CertPaddingInvalid,
    BadDerEncoding,
    SpcContentNotFound,
    DigestAlgorithmUnsupported,
    DigestLengthInvalid,
    DigestMismatch,
    InvalidArgument,
};

const char* errorCodeToString(ErrorCode code) noexcept;

// IMAGE_OPTIONAL_HEADER.Magic values supported by this library.
enum class PeMagic : std::uint16_t {
    Pe32 = 0x010b,
    Pe32Plus = 0x020b,
};

struct SectionHeader {
    std::string name;  // NUL-trimmed 8-byte IMAGE_SECTION_HEADER.Name
    std::uint32_t virtual_size = 0;
    std::uint32_t virtual_address = 0;
    std::uint32_t size_of_raw_data = 0;
    std::uint32_t pointer_to_raw_data = 0;
    std::uint32_t pointer_to_relocations = 0;
    std::uint32_t pointer_to_linenumbers = 0;
    std::uint16_t number_of_relocations = 0;
    std::uint16_t number_of_linenumbers = 0;
    std::uint32_t characteristics = 0;
    std::size_t header_offset = 0;  // file offset of this 40-byte header
};

// Parsed layout of a PE32/PE32+ image. All offsets are absolute file offsets
// into the original byte stream.
struct PeInfo {
    std::size_t file_size = 0;

    // DOS header / PE signature / COFF header
    std::uint32_t e_lfanew = 0;
    std::size_t pe_signature_offset = 0;
    std::size_t coff_header_offset = 0;
    std::uint16_t machine = 0;
    std::uint16_t number_of_sections = 0;
    std::uint16_t size_of_optional_header = 0;
    std::uint32_t coff_characteristics = 0;

    // Optional header
    PeMagic magic = PeMagic::Pe32;
    std::size_t optional_header_offset = 0;
    std::uint32_t size_of_headers = 0;
    std::uint32_t checksum = 0;
    std::size_t checksum_offset = 0;               // offset of CheckSum field (4 bytes)
    std::size_t security_directory_offset = 0;     // offset of IMAGE_DIRECTORY_ENTRY_SECURITY (8 bytes)
    std::uint32_t security_cert_file_offset = 0;    // directory.VirtualAddress (a *file* offset here)
    std::uint32_t security_cert_table_size = 0;    // directory.Size

    std::size_t section_table_offset = 0;
    std::vector<SectionHeader> sections;  // in physical section-table order
};

struct ParsePeResult {
    ErrorCode error = ErrorCode::Ok;
    PeInfo pe;
};

// Strictly parse and validate the PE structure. The returned PeInfo references
// only values copied out of `data`; the caller keeps the byte stream alive.
ParsePeResult parsePe(const std::uint8_t* data, std::size_t size);
ParsePeResult parsePe(const std::vector<std::uint8_t>& bytes);

// Little-endian readers for the on-disk PE/WIN_CERTIFICATE structures.
std::uint16_t readLeU16(const std::uint8_t* pointer) noexcept;
std::uint32_t readLeU32(const std::uint8_t* pointer) noexcept;
std::uint64_t readLeU64(const std::uint8_t* pointer) noexcept;

}  // namespace peauth
