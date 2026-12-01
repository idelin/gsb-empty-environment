#pragma once

#include "der_builder.hpp"

#include "peauth/pe.hpp"

#include <array>
#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace peauth::testutil {

constexpr std::uint32_t kFileAlignment = 0x200u;
constexpr std::uint32_t kSectionAlignment = 0x1000u;
constexpr std::uint32_t kElfanew = 0x00000080u;

inline void putLe16(ByteVec& buffer, std::size_t offset, std::uint16_t value) {
    buffer[offset + 0] = static_cast<std::uint8_t>(value & 0xffu);
    buffer[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
}

inline void putLe32(ByteVec& buffer, std::size_t offset, std::uint32_t value) {
    buffer[offset + 0] = static_cast<std::uint8_t>(value & 0xffu);
    buffer[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
    buffer[offset + 2] = static_cast<std::uint8_t>((value >> 16) & 0xffu);
    buffer[offset + 3] = static_cast<std::uint8_t>((value >> 24) & 0xffu);
}

inline void putLe64(ByteVec& buffer, std::size_t offset, std::uint64_t value) {
    for (unsigned int i = 0; i < 8; ++i) {
        buffer[offset + i] =
            static_cast<std::uint8_t>((value >> (static_cast<unsigned>(i) * 8u)) &
                                      0xffu);
    }
}

inline void pushLe32(ByteVec& buffer, std::uint32_t value) {
    for (unsigned int i = 0; i < 4; ++i) {
        buffer.push_back(static_cast<std::uint8_t>(
            (value >> (static_cast<unsigned>(i) * 8u)) & 0xffu));
    }
}

inline void pushLe16(ByteVec& buffer, std::uint16_t value) {
    buffer.push_back(static_cast<std::uint8_t>(value & 0xffu));
    buffer.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
}

inline std::uint32_t alignUp32(std::uint32_t value, std::uint32_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

struct SectionSpec {
    std::string name = ".text";
    ByteVec raw;
    std::uint32_t characteristics = 0x60000020u;  // CNT_CODE | MEM_EXECUTE | MEM_READ
};

struct FixtureOptions {
    bool pe32_plus = false;
    std::vector<SectionSpec> sections;
    // Permutation of physical section indices giving the order in which the
    // 40-byte section headers are emitted. Empty means identity order.
    std::vector<std::size_t> header_order;
    // Bytes placed between the last section raw data and the certificate table
    // (a legitimate, Authenticode-covered pre-cert overlay).
    ByteVec pre_cert_overlay;
    // CVE-2013-3900: inflate WIN_CERTIFICATE.dwLength and hide payload after DER.
    bool padding_smuggle = false;
    ByteVec smuggle_bytes;
    // Bytes appended after the certificate table (unsigned trailing overlay).
    ByteVec post_cert_overlay;
    bool omit_security_directory = false;
    std::uint32_t checksum_value = 0x12345678u;
};

struct Fixture {
    ByteVec image;
    Sha256::Digest sorted_digest{};       // spec order: sections by PointerToRawData
    Sha256::Digest table_order_digest{};   // naive section-table order
    std::size_t checksum_offset = 0;
    std::size_t security_directory_offset = 0;
    std::size_t certificate_offset = 0;
    std::size_t der_length = 0;
    std::uint32_t size_of_headers = 0;
};

using RawRange = std::pair<std::uint32_t, std::uint32_t>;  // (PointerToRawData, SizeOfRawData)

// Independent reference implementation of the Authenticode segmentation:
// concatenate the exact hashed ranges into one stream and hash it once with
// the primitive SHA-256. The traversal order of section ranges is supplied by
// the caller so both sorted and table-order variants can be compared.
inline Sha256::Digest referenceAuthenticodeHash(
    const ByteVec& pre_cert, std::size_t checksum_offset,
    std::size_t security_directory_offset, std::uint32_t size_of_headers,
    std::size_t certificate_offset, const std::vector<RawRange>& section_ranges) {
    ByteVec stream;
    auto append_range = [&](std::size_t offset, std::size_t length) {
        stream.insert(stream.end(), pre_cert.begin() + static_cast<long>(offset),
                      pre_cert.begin() +
                          static_cast<std::ptrdiff_t>(offset + length));
    };

    append_range(0, checksum_offset);
    append_range(checksum_offset + 4u,
                 security_directory_offset - (checksum_offset + 4u));
    append_range(security_directory_offset + 8u,
                 size_of_headers - (security_directory_offset + 8u));

    for (const RawRange& range : section_ranges) {
        if (range.second != 0) {
            append_range(range.first, range.second);
        }
    }

    std::vector<RawRange> sorted_ranges = section_ranges;
    std::sort(sorted_ranges.begin(), sorted_ranges.end(),
              [](const RawRange& a, const RawRange& b) {
                  return a.first < b.first;
              });
    std::size_t cursor = size_of_headers;
    for (const RawRange& range : sorted_ranges) {
        if (range.second == 0) {
            continue;
        }
        const std::size_t start = range.first;
        const std::size_t end = start + range.second;
        if (start > cursor) {
            append_range(cursor, start - cursor);
        }
        if (end > cursor) {
            cursor = end;
        }
    }
    if (cursor < certificate_offset) {
        append_range(cursor, certificate_offset - cursor);
    }

    return Sha256::hash(stream);
}

inline ByteVec defaultSmugglePayload() {
    ByteVec payload(32);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<std::uint8_t>('A' + (i % 26u));
    }
    return payload;
}

inline Fixture buildFixture(const FixtureOptions& options) {
    Fixture fixture;
    const bool pe32_plus = options.pe32_plus;
    const std::uint16_t optional_magic = pe32_plus ? 0x020bu : 0x010bu;
    const std::uint16_t optional_header_size = pe32_plus ? 0x00f0u : 0x00e0u;
    const std::size_t section_count = options.sections.size();

    const std::size_t optional_offset = kElfanew + 4u + 20u;
    const std::size_t section_table_offset =
        optional_offset + static_cast<std::size_t>(optional_header_size);
    const std::size_t headers_content_end =
        section_table_offset + section_count * 40u;
    const std::uint32_t size_of_headers =
        alignUp32(static_cast<std::uint32_t>(headers_content_end), kFileAlignment);
    fixture.size_of_headers = size_of_headers;

    ByteVec headers(size_of_headers, 0x00u);

    // DOS header.
    headers[0] = 'M';
    headers[1] = 'Z';
    putLe32(headers, 0x3cu, kElfanew);
    for (std::size_t i = 0x40u; i < kElfanew; ++i) {
        headers[i] = static_cast<std::uint8_t>(0x40u + (i % 26u));
    }

    // PE signature.
    headers[kElfanew + 0] = 'P';
    headers[kElfanew + 1] = 'E';
    headers[kElfanew + 2] = 0x00u;
    headers[kElfanew + 3] = 0x00u;

    // COFF File Header.
    const std::size_t coff_offset = kElfanew + 4u;
    putLe16(headers, coff_offset + 0, pe32_plus ? 0x8664u : 0x014cu);
    putLe16(headers, coff_offset + 2, static_cast<std::uint16_t>(section_count));
    putLe32(headers, coff_offset + 4, 0x50000000u);
    putLe32(headers, coff_offset + 8, 0);
    putLe32(headers, coff_offset + 12, 0);
    putLe16(headers, coff_offset + 16, optional_header_size);
    putLe16(headers, coff_offset + 18, pe32_plus ? 0x0022u : 0x0102u);

    // Optional Header.
    putLe16(headers, optional_offset + 0, optional_magic);
    headers[optional_offset + 2] = 14;  // MajorLinkerVersion
    headers[optional_offset + 3] = 0;   // MinorLinkerVersion
    putLe32(headers, optional_offset + 16, 0x00001000u);  // AddressOfEntryPoint
    putLe32(headers, optional_offset + 20, 0x00001000u);   // BaseOfCode
    if (!pe32_plus) {
        putLe32(headers, optional_offset + 24, 0x00002000u);  // BaseOfData
        putLe32(headers, optional_offset + 28, 0x00400000u);   // ImageBase
    } else {
        putLe64(headers, optional_offset + 24, 0x0000000140000000ULL);  // ImageBase
    }
    putLe32(headers, optional_offset + 32, kSectionAlignment);  // SectionAlignment
    putLe32(headers, optional_offset + 36, kFileAlignment);     // FileAlignment
    putLe16(headers, optional_offset + 40, 6);  // MajorOperatingSystemVersion
    putLe16(headers, optional_offset + 42, 0);
    putLe16(headers, optional_offset + 48, 6);  // MajorSubsystemVersion
    putLe16(headers, optional_offset + 50, 0);
    putLe32(headers, optional_offset + 56,
            alignUp32(0x1000u + static_cast<std::uint32_t>(section_count) * 0x1000u,
                      kSectionAlignment));  // SizeOfImage
    putLe32(headers, optional_offset + 60, size_of_headers);
    putLe32(headers, optional_offset + 64, options.checksum_value);  // CheckSum
    fixture.checksum_offset = optional_offset + 64u;
    putLe16(headers, optional_offset + 68, 3);  // Subsystem: IMAGE_SUBSYSTEM_WINDOWS_CUI

    if (!pe32_plus) {
        putLe32(headers, optional_offset + 72, 0x00100000u);  // SizeOfStackReserve
        putLe32(headers, optional_offset + 76, 0x00001000u);  // SizeOfStackCommit
        putLe32(headers, optional_offset + 80, 0x00100000u);  // SizeOfHeapReserve
        putLe32(headers, optional_offset + 84, 0x00001000u);  // SizeOfHeapCommit
        putLe32(headers, optional_offset + 88, 0);          // LoaderFlags
        putLe32(headers, optional_offset + 92, 16);          // NumberOfRvaAndSizes
    } else {
        putLe64(headers, optional_offset + 72, 0x00100000ULL);
        putLe64(headers, optional_offset + 80, 0x00001000ULL);
        putLe64(headers, optional_offset + 88, 0x00100000ULL);
        putLe64(headers, optional_offset + 96, 0x00001000ULL);
        putLe32(headers, optional_offset + 104, 0);
        putLe32(headers, optional_offset + 108, 16);
    }

    const std::size_t data_directory_start =
        optional_offset + (pe32_plus ? 112u : 96u);
    fixture.security_directory_offset = data_directory_start + 4u * 8u;

    // Assign raw layout in physical section order.
    std::vector<std::uint32_t> raw_pointers(section_count, 0);
    std::vector<std::uint32_t> raw_sizes(section_count, 0);
    std::uint32_t raw_cursor = size_of_headers;
    std::uint32_t total_raw_size = 0;
    for (std::size_t i = 0; i < section_count; ++i) {
        const SectionSpec& section = options.sections[i];
        if (section.raw.empty()) {
            continue;
        }
        raw_pointers[i] = raw_cursor;
        raw_sizes[i] = alignUp32(static_cast<std::uint32_t>(section.raw.size()),
                                kFileAlignment);
        raw_cursor += raw_sizes[i];
        total_raw_size += raw_sizes[i];
    }
    putLe32(headers, optional_offset + 4, total_raw_size);  // SizeOfCode
    putLe32(headers, optional_offset + 8, total_raw_size);  // SizeOfInitializedData

    const std::size_t certificate_offset =
        static_cast<std::size_t>(raw_cursor) + options.pre_cert_overlay.size();
    fixture.certificate_offset = certificate_offset;

    // Emit section headers in the requested (possibly shuffled) table order.
    std::vector<std::size_t> header_order;
    if (options.header_order.empty()) {
        header_order.resize(section_count);
        for (std::size_t i = 0; i < section_count; ++i) {
            header_order[i] = i;
        }
    } else {
        header_order = options.header_order;
    }
    for (std::size_t header_index = 0; header_index < header_order.size();
         ++header_index) {
        const std::size_t section_index = header_order[header_index];
        const SectionSpec& section = options.sections[section_index];
        const std::size_t header_offset =
            section_table_offset + header_index * 40u;
        std::array<char, 8> name{};
        for (std::size_t i = 0; i < 8u && i < section.name.size(); ++i) {
            name[i] = section.name[i];
        }
        std::memcpy(headers.data() + header_offset, name.data(), 8);
        putLe32(headers, header_offset + 8,
                static_cast<std::uint32_t>(section.raw.size()));
        putLe32(headers, header_offset + 12,
                0x00001000u + static_cast<std::uint32_t>(section_index) * 0x1000u);
        putLe32(headers, header_offset + 16, raw_sizes[section_index]);
        putLe32(headers, header_offset + 20, raw_pointers[section_index]);
        putLe32(headers, header_offset + 24, 0);
        putLe32(headers, header_offset + 28, 0);
        putLe16(headers, header_offset + 32, 0);
        putLe16(headers, header_offset + 34, 0);
        putLe32(headers, header_offset + 36, section.characteristics);
    }

    // Assemble the pre-certificate image: headers + padded section raw data +
    // optional pre-cert overlay.
    ByteVec pre_cert = headers;
    for (std::size_t i = 0; i < section_count; ++i) {
        const SectionSpec& section = options.sections[i];
        if (section.raw.empty()) {
            continue;
        }
        pre_cert.insert(pre_cert.end(), section.raw.begin(), section.raw.end());
        const std::size_t padding =
            raw_sizes[i] - static_cast<std::uint32_t>(section.raw.size());
        pre_cert.insert(pre_cert.end(), padding, 0x00u);
    }
    pre_cert.insert(pre_cert.end(), options.pre_cert_overlay.begin(),
                    options.pre_cert_overlay.end());

    const ByteVec dummy_der = buildPkcs7SignedDataDer(Sha256::Digest{});
    fixture.der_length = dummy_der.size();
    const std::uint32_t canonical_dw_length =
        alignUp32(8u + static_cast<std::uint32_t>(dummy_der.size()), 8u);

    if (!options.omit_security_directory) {
        putLe32(pre_cert, fixture.security_directory_offset + 0,
                static_cast<std::uint32_t>(certificate_offset));
        putLe32(pre_cert, fixture.security_directory_offset + 4,
                canonical_dw_length);
    }

    // Independent reference digests.
    std::vector<RawRange> sorted_ranges;
    std::vector<RawRange> table_order_ranges;
    for (std::size_t i = 0; i < section_count; ++i) {
        sorted_ranges.emplace_back(raw_pointers[i], raw_sizes[i]);
    }
    for (std::size_t header_index = 0; header_index < header_order.size();
         ++header_index) {
        const std::size_t section_index = header_order[header_index];
        table_order_ranges.emplace_back(raw_pointers[section_index],
                                        raw_sizes[section_index]);
    }
    fixture.sorted_digest = referenceAuthenticodeHash(
        pre_cert, fixture.checksum_offset, fixture.security_directory_offset,
        size_of_headers, certificate_offset, sorted_ranges);
    fixture.table_order_digest = referenceAuthenticodeHash(
        pre_cert, fixture.checksum_offset, fixture.security_directory_offset,
        size_of_headers, certificate_offset, table_order_ranges);

    ByteVec image = pre_cert;

    if (!options.omit_security_directory) {
        const ByteVec der = buildPkcs7SignedDataDer(fixture.sorted_digest);
        ByteVec win_certificate;
        std::uint32_t dw_length = canonical_dw_length;

        if (options.padding_smuggle) {
            const ByteVec& payload = options.smuggle_bytes.empty()
                                         ? defaultSmugglePayload()
                                         : options.smuggle_bytes;
            dw_length = alignUp32(
                8u + static_cast<std::uint32_t>(der.size()) +
                    static_cast<std::uint32_t>(payload.size()),
                8u);
            putLe32(image, fixture.security_directory_offset + 4, dw_length);
            pushLe32(win_certificate, dw_length);
            pushLe16(win_certificate, 0x0200u);
            pushLe16(win_certificate, 0x0002u);
            win_certificate.insert(win_certificate.end(), der.begin(), der.end());
            win_certificate.insert(win_certificate.end(), payload.begin(),
                                   payload.end());
            while (win_certificate.size() < dw_length) {
                win_certificate.push_back(0x00u);
            }
        } else {
            pushLe32(win_certificate, dw_length);
            pushLe16(win_certificate, 0x0200u);
            pushLe16(win_certificate, 0x0002u);
            win_certificate.insert(win_certificate.end(), der.begin(), der.end());
            while (win_certificate.size() < dw_length) {
                win_certificate.push_back(0x00u);
            }
        }

        image.insert(image.end(), win_certificate.begin(),
                     win_certificate.end());
        image.insert(image.end(), options.post_cert_overlay.begin(),
                     options.post_cert_overlay.end());
    }

    fixture.image = std::move(image);
    return fixture;
}

}  // namespace peauth::testutil
