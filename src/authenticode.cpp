#include "peauth/authenticode.hpp"

#include "internal.hpp"
#include "peauth/asn1.hpp"

#include <algorithm>
#include <cstring>

namespace peauth {

namespace {

constexpr std::uint16_t kWinCertRevision = 0x0200;
constexpr std::uint16_t kWinCertTypePkcs7 = 0x0002;
constexpr std::size_t kWinCertHeaderSize = 8;
constexpr std::size_t kAlignment = 8;

}  // namespace

Sha256::Digest computeAuthenticodeSha256(const std::uint8_t* data, std::size_t size,
                                         const PeInfo& pe) {
    Sha256 hasher;

    auto hash_range = [&](std::size_t offset, std::size_t length) {
        if (length != 0) {
            hasher.update(data + offset, length);
        }
    };

    // Segment 1: DOS header + PE signature + COFF header + Optional header up
    // to (but excluding) the 4-byte CheckSum field.
    hash_range(0, pe.checksum_offset);

    // Segment 2: from after CheckSum up to (but excluding) the 8-byte
    // IMAGE_DIRECTORY_ENTRY_SECURITY directory entry.
    const std::size_t after_checksum = pe.checksum_offset + 4u;
    hash_range(after_checksum, pe.security_directory_offset - after_checksum);

    // Segment 3: from after the Security directory entry up to SizeOfHeaders.
    const std::size_t after_security_directory = pe.security_directory_offset + 8u;
    hash_range(after_security_directory,
               pe.size_of_headers - after_security_directory);

    // Segment 4: non-empty section raw data ordered by ascending
    // PointerToRawData rather than section-table order.
    std::vector<std::size_t> ordered;
    ordered.reserve(pe.sections.size());
    for (std::size_t i = 0; i < pe.sections.size(); ++i) {
        ordered.push_back(i);
    }
    std::sort(ordered.begin(), ordered.end(), [&pe](std::size_t lhs, std::size_t rhs) {
        const SectionHeader& a = pe.sections[lhs];
        const SectionHeader& b = pe.sections[rhs];
        if (a.pointer_to_raw_data != b.pointer_to_raw_data) {
            return a.pointer_to_raw_data < b.pointer_to_raw_data;
        }
        return a.size_of_raw_data < b.size_of_raw_data;
    });

    for (std::size_t index : ordered) {
        const SectionHeader& section = pe.sections[index];
        if (section.size_of_raw_data != 0) {
            hasher.update(data + section.pointer_to_raw_data,
                          section.size_of_raw_data);
        }
    }

    // Segment 5: remaining legal bytes in [SizeOfHeaders, certificate start)
    // not covered by section raw ranges (alignment gaps and pre-cert overlay).
    // The attribute certificate table at/after security_cert_file_offset is
    // excluded entirely.
    const std::size_t remainder_end =
        (pe.security_cert_file_offset != 0) ? pe.security_cert_file_offset : size;
    std::size_t cursor = pe.size_of_headers;
    for (std::size_t index : ordered) {
        const SectionHeader& section = pe.sections[index];
        if (section.size_of_raw_data == 0) {
            continue;
        }
        const std::size_t section_start = section.pointer_to_raw_data;
        const std::size_t section_end =
            section_start + static_cast<std::size_t>(section.size_of_raw_data);
        if (section_start > cursor) {
            hash_range(cursor, section_start - cursor);
        }
        if (section_end > cursor) {
            cursor = section_end;
        }
    }
    if (cursor < remainder_end) {
        hash_range(cursor, remainder_end - cursor);
    }

    return hasher.finalize();
}

ErrorCode inspectAttributeCertificate(const std::uint8_t* data, std::size_t size,
                                      const PeInfo& pe,
                                      const VerifyOptions& options,
                                      AuthenticodeReport& report) {
    report.certificate_offset = pe.security_cert_file_offset;

    if (pe.security_cert_file_offset == 0) {
        report.signed_pe = false;
        return ErrorCode::NoSecurityDirectory;
    }
    report.signed_pe = true;

    const std::uint64_t directory_start = pe.security_cert_file_offset;
    const std::uint64_t directory_size = pe.security_cert_table_size;
    const std::uint64_t table_end64 = directory_start + directory_size;
    if (directory_start > static_cast<std::uint64_t>(size) ||
        table_end64 > static_cast<std::uint64_t>(size)) {
        return ErrorCode::CertificateTruncated;
    }
    report.certificate_table_length = static_cast<std::size_t>(directory_size);

    // The attribute certificate table is the physical tail of a signed PE.
    // Bytes after the directory-declared table are an unsigned overlay /
    // post-signature payload and must be rejected.
    if (table_end64 != static_cast<std::uint64_t>(size)) {
        return ErrorCode::CertificateNotAtEnd;
    }

    std::size_t cursor = static_cast<std::size_t>(directory_start);
    const std::size_t table_end = static_cast<std::size_t>(table_end64);
    bool digest_found = false;
    ErrorCode extraction_error = ErrorCode::SpcContentNotFound;

    while (cursor < table_end) {
        if (table_end - cursor < kWinCertHeaderSize) {
            return ErrorCode::BadCertificateHeader;
        }

        const std::uint8_t* cert_header = data + cursor;
        const std::uint32_t dw_length = readLeU32(cert_header + 0);
        const std::uint16_t revision = readLeU16(cert_header + 4);
        const std::uint16_t certificate_type = readLeU16(cert_header + 6);

        if (dw_length < kWinCertHeaderSize) {
            return ErrorCode::BadCertificateHeader;
        }
        const std::uint64_t record_end64 =
            static_cast<std::uint64_t>(cursor) + dw_length;
        if (record_end64 > static_cast<std::uint64_t>(table_end)) {
            return ErrorCode::CertificateTableSizeMismatch;
        }
        if (revision != kWinCertRevision) {
            return ErrorCode::CertificateRevisionMismatch;
        }
        if (certificate_type != kWinCertTypePkcs7) {
            return ErrorCode::CertificateTypeMismatch;
        }

        const std::size_t record_end = static_cast<std::size_t>(record_end64);
        const std::uint8_t* der = data + cursor + kWinCertHeaderSize;
        const std::size_t der_area_length =
            static_cast<std::size_t>(dw_length - kWinCertHeaderSize);

        // The certificate payload is the top-level DER TLV of a PKCS#7
        // ContentInfo (SEQUENCE).
        asn1::TlvView top_level;
        if (!asn1::parseTlv(der, der_area_length, 0, top_level) ||
            top_level.tag != 0x30) {
            return ErrorCode::BadDerEncoding;
        }
        const std::size_t der_total_length = top_level.total_length;
        const std::size_t padding_gap = der_area_length - der_total_length;
        report.pkcs7_der_length = der_total_length;
        report.cert_padding_bytes = padding_gap;

        if (options.enableCertPaddingCheck) {
            // CVE-2013-3900 length bound: header (8) + DER TLV + at most one
            // 8-byte alignment quantum. A larger dwLength hides smuggled bytes
            // in the certificate padding that the Authenticode hash excludes.
            const std::uint64_t maximum_dw_length =
                static_cast<std::uint64_t>(kWinCertHeaderSize) +
                der_total_length + kAlignment;
            if (static_cast<std::uint64_t>(dw_length) > maximum_dw_length) {
                return ErrorCode::CertPaddingTooLarge;
            }

            // Canonical EnableCertPaddingCheck rule: dwLength is exactly the
            // 8-byte-aligned size of (header + DER), and the alignment pad is
            // the minimal zero-filled padding.
            const std::uint64_t canonical_dw_length =
                (static_cast<std::uint64_t>(kWinCertHeaderSize) +
                 der_total_length + (kAlignment - 1u)) &
                ~static_cast<std::uint64_t>(kAlignment - 1u);
            const std::size_t canonical_padding =
                (kAlignment - (der_total_length % kAlignment)) % kAlignment;
            if (static_cast<std::uint64_t>(dw_length) != canonical_dw_length ||
                padding_gap != canonical_padding) {
                return ErrorCode::CertPaddingInvalid;
            }
            for (std::size_t i = 0; i < padding_gap; ++i) {
                if (der[der_total_length + i] != 0) {
                    return ErrorCode::CertPaddingInvalid;
                }
            }
        }

        Sha256::Digest declared{};
        std::string oid_dotted;
        ErrorCode extract_result =
            extractSpcSha256Digest(der, der_total_length, declared, oid_dotted);
        if (extract_result == ErrorCode::Ok) {
            report.declared_digest = declared;
            report.digest_algorithm_oid = oid_dotted;
            digest_found = true;
            extraction_error = ErrorCode::Ok;
        } else if (extract_result == ErrorCode::BadDerEncoding ||
                   extract_result == ErrorCode::DigestAlgorithmUnsupported ||
                   extract_result == ErrorCode::DigestLengthInvalid) {
            return extract_result;
        } else if (findSpcSha256DigestFallback(der, der_total_length, declared,
                                                 oid_dotted)) {
            report.declared_digest = declared;
            report.digest_algorithm_oid = oid_dotted;
            digest_found = true;
            extraction_error = ErrorCode::Ok;
        } else {
            extraction_error = extract_result;
        }

        cursor = record_end;
    }

    if (!digest_found) {
        return extraction_error;
    }
    return ErrorCode::Ok;
}

AuthenticodeReport verifyAuthenticode(const std::uint8_t* data, std::size_t size,
                                      const VerifyOptions& options) {
    AuthenticodeReport report;
    if (data == nullptr || size == 0) {
        report.error = ErrorCode::EmptyInput;
        return report;
    }

    ParsePeResult parse_result = parsePe(data, size);
    if (parse_result.error != ErrorCode::Ok) {
        report.error = parse_result.error;
        return report;
    }
    const PeInfo& pe = parse_result.pe;

    report.computed_digest = computeAuthenticodeSha256(data, size, pe);

    const ErrorCode cert_error =
        inspectAttributeCertificate(data, size, pe, options, report);
    if (cert_error != ErrorCode::Ok) {
        report.error = cert_error;
        return report;
    }

    if (!constantTimeEqual(report.computed_digest.data(),
                           report.declared_digest.data(),
                           Sha256::Digest().size())) {
        report.error = ErrorCode::DigestMismatch;
        report.digest_verified = false;
        return report;
    }

    report.digest_verified = true;
    report.error = ErrorCode::Ok;
    return report;
}

AuthenticodeReport verifyAuthenticode(const std::vector<std::uint8_t>& file,
                                      const VerifyOptions& options) {
    return verifyAuthenticode(file.empty() ? nullptr : file.data(), file.size(),
                             options);
}

}  // namespace peauth
