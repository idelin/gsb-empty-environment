#include "msixaudit/msix_audit.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const char* expression, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expression);
    }
}

#define CHECK(condition) check((condition), #condition, __LINE__)

void write_u16(Bytes& data, std::uint16_t value) {
    data.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    data.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
}

void write_u32(Bytes& data, std::uint32_t value) {
    data.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    data.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    data.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    data.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
}

void write_u64(Bytes& data, std::uint64_t value) {
    for (unsigned index = 0; index < 8U; ++index) {
        data.push_back(static_cast<std::uint8_t>((value >> (index * 8U)) & 0xFFU));
    }
}

void put_u32(Bytes& data, std::size_t offset, std::uint32_t value) {
    data[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    data[offset + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    data[offset + 2U] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    data[offset + 3U] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

std::uint32_t crc32(const Bytes& data) {
    std::uint32_t value = 0xFFFFFFFFU;
    for (std::uint8_t byte : data) {
        value ^= byte;
        for (unsigned bit = 0; bit < 8U; ++bit) {
            value = (value & 1U) != 0U
                        ? static_cast<std::uint32_t>(0xEDB88320U ^ (value >> 1U))
                        : static_cast<std::uint32_t>(value >> 1U);
        }
    }
    return value ^ 0xFFFFFFFFU;
}

Bytes deflate_stored(const Bytes& input) {
    Bytes output;
    std::size_t offset = 0;
    do {
        const std::size_t remaining = input.size() - offset;
        const std::size_t chunk = std::min<std::size_t>(remaining, 65535U);
        const bool final = offset + chunk == input.size();
        output.push_back(final ? 0x01U : 0x00U);
        write_u16(output, static_cast<std::uint16_t>(chunk));
        write_u16(output, static_cast<std::uint16_t>(~static_cast<std::uint16_t>(chunk)));
        output.insert(output.end(), input.begin() + static_cast<std::ptrdiff_t>(offset),
                      input.begin() + static_cast<std::ptrdiff_t>(offset + chunk));
        offset += chunk;
    } while (offset < input.size());
    return output;
}

Bytes der_length(std::size_t length) {
    Bytes output;
    if (length < 128U) {
        output.push_back(static_cast<std::uint8_t>(length));
        return output;
    }
    Bytes bytes;
    std::size_t value = length;
    while (value != 0U) {
        bytes.push_back(static_cast<std::uint8_t>(value & 0xFFU));
        value >>= 8U;
    }
    std::reverse(bytes.begin(), bytes.end());
    output.push_back(static_cast<std::uint8_t>(0x80U | bytes.size()));
    output.insert(output.end(), bytes.begin(), bytes.end());
    return output;
}

Bytes der(std::uint8_t tag, const Bytes& content) {
    Bytes output;
    output.push_back(tag);
    const Bytes length = der_length(content.size());
    output.insert(output.end(), length.begin(), length.end());
    output.insert(output.end(), content.begin(), content.end());
    return output;
}

Bytes der_join(std::uint8_t tag, const std::vector<Bytes>& children) {
    Bytes content;
    for (const Bytes& child : children) {
        content.insert(content.end(), child.begin(), child.end());
    }
    return der(tag, content);
}

Bytes der_sequence(const std::vector<Bytes>& children) {
    return der_join(0x30U, children);
}

Bytes der_set(const std::vector<Bytes>& children) {
    return der_join(0x31U, children);
}

Bytes der_context(std::uint8_t number, const Bytes& content) {
    return der(static_cast<std::uint8_t>(0xA0U + number), content);
}

Bytes der_integer(unsigned value) {
    Bytes content;
    content.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    return der(0x02U, content);
}

Bytes der_null() {
    return der(0x05U, {});
}

Bytes der_octet(const Bytes& content) {
    return der(0x04U, content);
}

Bytes der_utf8(const std::string& value) {
    return der(0x0CU, Bytes(value.begin(), value.end()));
}

Bytes der_base128(std::uint64_t value) {
    Bytes reversed;
    do {
        reversed.push_back(static_cast<std::uint8_t>(value & 0x7FU));
        value >>= 7U;
    } while (value != 0U);
    Bytes output;
    for (std::size_t index = reversed.size(); index > 0U; --index) {
        std::uint8_t byte = reversed[index - 1U];
        if (index != 1U) {
            byte = static_cast<std::uint8_t>(byte | 0x80U);
        }
        output.push_back(byte);
    }
    return output;
}

Bytes der_oid(const std::vector<std::uint64_t>& arcs) {
    Bytes content = der_base128(arcs[0] * 40U + arcs[1]);
    for (std::size_t index = 2U; index < arcs.size(); ++index) {
        const Bytes part = der_base128(arcs[index]);
        content.insert(content.end(), part.begin(), part.end());
    }
    return der(0x06U, content);
}

Bytes sha256_of(const Bytes& value) {
    return msixaudit::sha256(msixaudit::ByteView(value));
}

std::string hex_of(const Bytes& value) {
    static const char digits[] = "0123456789abcdef";
    std::string output;
    output.reserve(value.size() * 2U);
    for (std::uint8_t byte : value) {
        output.push_back(digits[(byte >> 4U) & 0x0FU]);
        output.push_back(digits[byte & 0x0FU]);
    }
    return output;
}

std::string base64_of(const Bytes& value) {
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output;
    for (std::size_t index = 0; index < value.size(); index += 3U) {
        const std::size_t remaining = value.size() - index;
        const std::uint32_t b0 = value[index];
        const std::uint32_t b1 = remaining > 1U ? value[index + 1U] : 0U;
        const std::uint32_t b2 = remaining > 2U ? value[index + 2U] : 0U;
        const std::uint32_t packed = (b0 << 16U) | (b1 << 8U) | b2;
        output.push_back(alphabet[(packed >> 18U) & 0x3FU]);
        output.push_back(alphabet[(packed >> 12U) & 0x3FU]);
        output.push_back(remaining > 1U ? alphabet[(packed >> 6U) & 0x3FU] : '=');
        output.push_back(remaining > 2U ? alphabet[packed & 0x3FU] : '=');
    }
    return output;
}

Bytes digest_info(const Bytes& digest) {
    return der_sequence({
        der_sequence({
            der_oid({2U, 16U, 840U, 1U, 101U, 3U, 4U, 2U, 1U}),
            der_null(),
        }),
        der_octet(digest),
    });
}

Bytes sip_entry(const std::string& label, const Bytes& digest) {
    return der_sequence({der_utf8(label), digest_info(digest)});
}

Bytes make_p7x(const Bytes& axpc, const Bytes& axcd, const Bytes& axct,
               const Bytes& axbm) {
    const Bytes spc = der_sequence({
        der_sequence({
            der_oid({1U, 3U, 6U, 1U, 4U, 1U, 311U, 2U, 1U, 30U}),
            der_context(0U, der_sequence({
                                   der_integer(0U),
                                   der_sequence({
                                       sip_entry("AXPC", axpc),
                                       sip_entry("AXCD", axcd),
                                       sip_entry("AXCT", axct),
                                       sip_entry("AXBM", axbm),
                                   }),
                               })),
        }),
        digest_info(sha256_of(Bytes{'s', 'p', 'c'})),
    });

    const Bytes certificate =
        der_sequence({der_sequence({
            der_integer(1U),
            der_sequence({
                der_oid({2U, 5U, 4U, 3U}),
                der_utf8("CN=MSIX Test Signer"),
            }),
        })});
    const Bytes issuer_and_serial = der_sequence({
        der_sequence({
            der_oid({2U, 5U, 4U, 3U}),
            der_utf8("CN=MSIX Test Signer"),
        }),
        der_integer(1U),
    });
    const Bytes signature_value(256U, 0x5AU);
    const Bytes signer_info = der_sequence({
        der_integer(1U),
        issuer_and_serial,
        der_sequence({
            der_oid({2U, 16U, 840U, 1U, 101U, 3U, 4U, 2U, 1U}),
            der_null(),
        }),
        der_sequence({
            der_oid({1U, 2U, 840U, 113549U, 1U, 1U, 1U}),
            der_null(),
        }),
        der_octet(signature_value),
    });

    const Bytes signed_data = der_sequence({
        der_integer(1U),
        der_set({
            der_sequence({
                der_oid({2U, 16U, 840U, 1U, 101U, 3U, 4U, 2U, 1U}),
                der_null(),
            }),
        }),
        der_sequence({
            der_oid({1U, 3U, 6U, 1U, 4U, 1U, 311U, 2U, 1U, 4U}),
            der_context(0U, der_octet(spc)),
        }),
        der_context(0U, certificate),
        der_set({signer_info}),
    });
    const Bytes content_info = der_sequence({
        der_oid({1U, 2U, 840U, 113549U, 1U, 7U, 2U}),
        der_context(0U, signed_data),
    });

    Bytes output = {'P', 'K', 'C', 'X'};
    output.insert(output.end(), content_info.begin(), content_info.end());
    return output;
}

std::string xml_escape(const std::string& value) {
    std::string output;
    for (char character : value) {
        if (character == '&') {
            output += "&amp;";
        } else if (character == '<') {
            output += "&lt;";
        } else if (character == '>') {
            output += "&gt;";
        } else if (character == '"') {
            output += "&quot;";
        } else {
            output.push_back(character);
        }
    }
    return output;
}

struct FileSpec {
    std::string name;
    Bytes data;
    std::uint16_t method = 0;
};

struct EntryLocation {
    std::string name;
    std::size_t local_offset = 0;
    std::size_t local_size = 0;
    std::size_t data_offset = 0;
    std::size_t data_size = 0;
    std::size_t cd_offset = 0;
    std::size_t cd_size = 0;
    std::uint16_t method = 0;
};

struct BuiltPackage {
    Bytes bytes;
    std::vector<EntryLocation> entries;
    std::size_t signature_index = 0;
};

Bytes make_block_map(const std::vector<FileSpec>& files) {
    std::string xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<BlockMap xmlns=\"http://schemas.microsoft.com/appx/2010/blockmap\" "
        "HashMethod=\"http://www.w3.org/2001/04/xmlenc#sha256\">\n";
    for (const FileSpec& file : files) {
        const std::size_t lfh_size = 30U + file.name.size();
        xml += "  <File Name=\"" + xml_escape(file.name) + "\" Size=\"" +
               std::to_string(file.data.size()) + "\" LfhSize=\"" +
               std::to_string(lfh_size) + "\">\n";
        for (std::size_t offset = 0; offset < file.data.size(); offset += 65536U) {
            const std::size_t count =
                std::min<std::size_t>(65536U, file.data.size() - offset);
            const Bytes block(file.data.begin() + static_cast<std::ptrdiff_t>(offset),
                              file.data.begin() +
                                  static_cast<std::ptrdiff_t>(offset + count));
            xml += "    <Block Hash=\"" + base64_of(sha256_of(block)) + "\" Size=\"" +
                   std::to_string(count) + "\"/>\n";
        }
        xml += "  </File>\n";
    }
    xml += "</BlockMap>\n";
    return Bytes(xml.begin(), xml.end());
}

BuiltPackage build_package(bool zip64, const std::vector<FileSpec>& extras,
                           bool inject_doctype = false) {
    std::vector<FileSpec> payloads;
    const std::string manifest_text =
        "<Package><Identity Name=\"Contoso.Test\"/></Package>";
    payloads.push_back(FileSpec{
        "AppxManifest.xml", Bytes(manifest_text.begin(), manifest_text.end()), 0U});

    Bytes readme(4096U);
    for (std::size_t index = 0; index < readme.size(); ++index) {
        readme[index] = static_cast<std::uint8_t>((index * 17U + 3U) & 0xFFU);
    }
    payloads.push_back(FileSpec{"VFS/readme.txt", readme, 8U});

    Bytes payload(70000U);
    for (std::size_t index = 0; index < payload.size(); ++index) {
        payload[index] = static_cast<std::uint8_t>((index * 31U + 7U) & 0xFFU);
    }
    payloads.push_back(FileSpec{"bin/Payload.dll", payload, 0U});

    Bytes block_map = make_block_map(payloads);
    if (inject_doctype) {
        const std::string prefix = "<!DOCTYPE BlockMap [<!ENTITY x \"y\">]>\n";
        block_map.insert(block_map.begin(), prefix.begin(), prefix.end());
    }
    const std::string content_types_text =
        "<?xml version=\"1.0\"?><Types xmlns=\"http://schemas.openxmlformats.org/"
        "package/2006/content-types\"><Default Extension=\"xml\" "
        "ContentType=\"application/xml\"/></Types>";
    const Bytes content_types(content_types_text.begin(), content_types_text.end());

    const Bytes zero(32U, 0U);
    const Bytes placeholder = make_p7x(zero, zero, zero, zero);

    std::vector<FileSpec> files = payloads;
    for (const FileSpec& extra : extras) {
        files.push_back(extra);
    }
    files.push_back(FileSpec{"[Content_Types].xml", content_types, 0U});
    files.push_back(FileSpec{"AppxBlockMap.xml", block_map, 0U});
    files.push_back(FileSpec{"AppxSignature.p7x", placeholder, 0U});
    const std::size_t signature_index = files.size() - 1U;

    BuiltPackage built;
    std::vector<Bytes> compressed(files.size());
    for (std::size_t index = 0; index < files.size(); ++index) {
        compressed[index] = files[index].method == 8U
                                ? deflate_stored(files[index].data)
                                : files[index].data;
    }

    for (std::size_t index = 0; index < files.size(); ++index) {
        EntryLocation location;
        location.name = files[index].name;
        location.local_offset = built.bytes.size();
        location.local_size = 30U + files[index].name.size();
        location.data_offset = location.local_offset + location.local_size;
        location.data_size = compressed[index].size();
        location.method = files[index].method;

        write_u32(built.bytes, 0x04034b50U);
        write_u16(built.bytes, 20U);
        write_u16(built.bytes, 0U);
        write_u16(built.bytes, files[index].method);
        write_u16(built.bytes, 0U);
        write_u16(built.bytes, 0U);
        write_u32(built.bytes, crc32(files[index].data));
        write_u32(built.bytes, static_cast<std::uint32_t>(compressed[index].size()));
        write_u32(built.bytes, static_cast<std::uint32_t>(files[index].data.size()));
        write_u16(built.bytes, static_cast<std::uint16_t>(files[index].name.size()));
        write_u16(built.bytes, 0U);
        built.bytes.insert(built.bytes.end(), files[index].name.begin(),
                           files[index].name.end());
        built.bytes.insert(built.bytes.end(), compressed[index].begin(),
                           compressed[index].end());
        built.entries.push_back(location);
    }

    const std::size_t cd_offset = built.bytes.size();
    for (std::size_t index = 0; index < files.size(); ++index) {
        built.entries[index].cd_offset = built.bytes.size();
        write_u32(built.bytes, 0x02014b50U);
        write_u16(built.bytes, 45U);
        write_u16(built.bytes, 20U);
        write_u16(built.bytes, 0U);
        write_u16(built.bytes, files[index].method);
        write_u16(built.bytes, 0U);
        write_u16(built.bytes, 0U);
        write_u32(built.bytes, crc32(files[index].data));
        write_u32(built.bytes, static_cast<std::uint32_t>(compressed[index].size()));
        write_u32(built.bytes, static_cast<std::uint32_t>(files[index].data.size()));
        write_u16(built.bytes, static_cast<std::uint16_t>(files[index].name.size()));
        write_u16(built.bytes, 0U);
        write_u16(built.bytes, 0U);
        write_u16(built.bytes, 0U);
        write_u16(built.bytes, 0U);
        write_u32(built.bytes, 0U);
        write_u32(built.bytes,
                  static_cast<std::uint32_t>(built.entries[index].local_offset));
        built.bytes.insert(built.bytes.end(), files[index].name.begin(),
                           files[index].name.end());
        built.entries[index].cd_size =
            built.bytes.size() - built.entries[index].cd_offset;
    }
    const std::size_t cd_size = built.bytes.size() - cd_offset;

    if (zip64) {
        const std::size_t zip64_record_offset = built.bytes.size();
        write_u32(built.bytes, 0x06064b50U);
        write_u64(built.bytes, 44U);
        write_u16(built.bytes, 45U);
        write_u16(built.bytes, 45U);
        write_u32(built.bytes, 0U);
        write_u32(built.bytes, 0U);
        write_u64(built.bytes, files.size());
        write_u64(built.bytes, files.size());
        write_u64(built.bytes, cd_size);
        write_u64(built.bytes, cd_offset);
        write_u32(built.bytes, 0x07064b50U);
        write_u32(built.bytes, 0U);
        write_u64(built.bytes, zip64_record_offset);
        write_u32(built.bytes, 1U);
        write_u32(built.bytes, 0x06054b50U);
        write_u16(built.bytes, 0U);
        write_u16(built.bytes, 0U);
        write_u16(built.bytes, 0xFFFFU);
        write_u16(built.bytes, 0xFFFFU);
        write_u32(built.bytes, 0xFFFFFFFFU);
        write_u32(built.bytes, 0xFFFFFFFFU);
        write_u16(built.bytes, 0U);
    } else {
        write_u32(built.bytes, 0x06054b50U);
        write_u16(built.bytes, 0U);
        write_u16(built.bytes, 0U);
        write_u16(built.bytes, static_cast<std::uint16_t>(files.size()));
        write_u16(built.bytes, static_cast<std::uint16_t>(files.size()));
        write_u32(built.bytes, static_cast<std::uint32_t>(cd_size));
        write_u32(built.bytes, static_cast<std::uint32_t>(cd_offset));
        write_u16(built.bytes, 0U);
    }

    Bytes axpc_bytes;
    for (std::size_t index = 0; index < built.entries.size(); ++index) {
        if (index == signature_index) {
            continue;
        }
        const EntryLocation& location = built.entries[index];
        axpc_bytes.insert(
            axpc_bytes.end(),
            built.bytes.begin() + static_cast<std::ptrdiff_t>(location.local_offset),
            built.bytes.begin() +
                static_cast<std::ptrdiff_t>(location.data_offset + location.data_size));
    }
    Bytes axcd_bytes;
    for (std::size_t index = 0; index < built.entries.size(); ++index) {
        if (index == signature_index) {
            continue;
        }
        const EntryLocation& location = built.entries[index];
        axcd_bytes.insert(
            axcd_bytes.end(),
            built.bytes.begin() + static_cast<std::ptrdiff_t>(location.cd_offset),
            built.bytes.begin() +
                static_cast<std::ptrdiff_t>(location.cd_offset + location.cd_size));
    }

    const Bytes final_p7x =
        make_p7x(sha256_of(axpc_bytes), sha256_of(axcd_bytes),
                 sha256_of(content_types), sha256_of(block_map));
    if (final_p7x.size() != placeholder.size()) {
        std::fprintf(stderr, "fixture error: p7x length changed\n");
        return built;
    }
    EntryLocation& signature = built.entries[signature_index];
    std::copy(final_p7x.begin(), final_p7x.end(),
              built.bytes.begin() + static_cast<std::ptrdiff_t>(signature.data_offset));
    const std::uint32_t signature_crc = crc32(final_p7x);
    put_u32(built.bytes, signature.local_offset + 14U, signature_crc);
    put_u32(built.bytes, signature.cd_offset + 16U, signature_crc);
    built.signature_index = signature_index;
    return built;
}

const EntryLocation* find_location(const BuiltPackage& package, const std::string& name) {
    for (const EntryLocation& entry : package.entries) {
        if (entry.name == name) {
            return &entry;
        }
    }
    return nullptr;
}

void refresh_crc(BuiltPackage& package, const std::string& name) {
    const EntryLocation* entry = find_location(package, name);
    if (entry == nullptr || entry->method != 0U) {
        return;
    }
    const Bytes data(
        package.bytes.begin() + static_cast<std::ptrdiff_t>(entry->data_offset),
        package.bytes.begin() +
            static_cast<std::ptrdiff_t>(entry->data_offset + entry->data_size));
    const std::uint32_t value = crc32(data);
    put_u32(package.bytes, entry->local_offset + 14U, value);
    put_u32(package.bytes, entry->cd_offset + 16U, value);
}

bool has_issue(const msixaudit::AuditReport& report, const std::string& code) {
    for (const msixaudit::Issue& issue : report.errors) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

bool issue_detail_contains(const msixaudit::AuditReport& report,
                           const std::string& code, const std::string& fragment) {
    for (const msixaudit::Issue& issue : report.errors) {
        if (issue.code == code &&
            issue.detail.find(fragment) != std::string::npos) {
            return true;
        }
    }
    return false;
}

bool accept_signature(const msixaudit::SignatureView& signature, std::string& reason) {
    if (signature.p7x.size < 4U || signature.signed_content_der.empty() ||
        signature.signature_value.empty()) {
        reason = "synthetic signer: missing signed data";
        return false;
    }
    return true;
}

msixaudit::AuditOptions default_options() {
    msixaudit::AuditOptions options;
    options.verify_signature = accept_signature;
    return options;
}

void test_hashes_and_inflate() {
    const Bytes abc = {'a', 'b', 'c'};
    CHECK(hex_of(msixaudit::sha256(msixaudit::ByteView(abc))) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(hex_of(msixaudit::sha384(msixaudit::ByteView(abc))) ==
          "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed"
          "8086072ba1e7cc2358baeca134c825a7");
    CHECK(hex_of(msixaudit::sha512(msixaudit::ByteView(abc))) ==
          "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
          "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");

    const std::array<std::uint8_t, 12> fixed_stream = {
        0xcbU, 0x48U, 0xcdU, 0xc9U, 0xc9U, 0x57U,
        0xc8U, 0xc0U, 0x4eU, 0x72U, 0x01U, 0x00U,
    };
    const std::string fixed_expected = "hello hello hello hello hello\n";
    const Bytes fixed = msixaudit::inflate_raw(
        msixaudit::ByteView(fixed_stream.data(), fixed_stream.size()), 1024U);
    CHECK(std::string(fixed.begin(), fixed.end()) == fixed_expected);

    const std::array<std::uint8_t, 86> dynamic_stream = {
        0xedU, 0xc1U, 0x31U, 0x01U, 0x00U, 0x00U, 0x00U, 0xc2U, 0xa0U, 0x6cU,
        0xebU, 0x5fU, 0xcaU, 0x12U, 0x9eU, 0x40U, 0x01U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U,
        0x6fU, 0x03U,
    };
    const Bytes dynamic = msixaudit::inflate_raw(
        msixaudit::ByteView(dynamic_stream.data(), dynamic_stream.size()), 100000U);
    CHECK(dynamic.size() == 70000U);
    CHECK(std::all_of(dynamic.begin(), dynamic.end(),
                      [](std::uint8_t byte) { return byte == 0x41U; }));
}

void test_valid_package() {
    const BuiltPackage package = build_package(false, {});
    int calls = 0;
    msixaudit::AuditOptions options;
    options.verify_signature =
        [&calls](const msixaudit::SignatureView& signature, std::string& reason) {
            ++calls;
            return accept_signature(signature, reason);
        };
    const msixaudit::AuditReport report =
        msixaudit::audit_package(package.bytes, options);
    if (!report.ok()) {
        for (const msixaudit::Issue& issue : report.errors) {
            std::fprintf(stderr, "  valid fixture error %s: %s\n", issue.code.c_str(),
                         issue.detail.c_str());
        }
    }
    CHECK(report.ok());
    CHECK(report.signature_verified);
    CHECK(calls == 1);
    CHECK(report.zip_entry_count == 6U);
    CHECK(report.block_map_file_count == 3U);
    CHECK(report.block_count == 4U);
    CHECK(report.block_map_hash_method == "http://www.w3.org/2001/04/xmlenc#sha256");
}

void test_zip64_package() {
    const BuiltPackage package = build_package(true, {});
    const msixaudit::AuditReport report =
        msixaudit::audit_package(package.bytes, default_options());
    if (!report.ok()) {
        for (const msixaudit::Issue& issue : report.errors) {
            std::fprintf(stderr, "  zip64 error %s: %s\n", issue.code.c_str(),
                         issue.detail.c_str());
        }
    }
    CHECK(report.ok());
    CHECK(report.signature_verified);
}

void test_case_slash_shadow() {
    const BuiltPackage package =
        build_package(false, {FileSpec{"vfs\\README.TXT", Bytes{1U, 2U, 3U}, 0U}});
    const msixaudit::AuditReport report =
        msixaudit::audit_package(package.bytes, default_options());
    CHECK(!report.ok());
    CHECK(has_issue(report, "zip.duplicate_normalized_path"));
}

void test_lfh_cd_mismatch() {
    BuiltPackage package = build_package(false, {});
    const EntryLocation* payload = find_location(package, "bin/Payload.dll");
    CHECK(payload != nullptr);
    if (payload != nullptr) {
        put_u32(package.bytes, payload->local_offset + 22U, 70001U);
    }
    const msixaudit::AuditReport report =
        msixaudit::audit_package(package.bytes, default_options());
    CHECK(!report.ok());
    CHECK(has_issue(report, "zip.lfh_size_mismatch"));
}

void test_traversal_and_directory_names() {
    {
        const BuiltPackage package =
            build_package(false, {FileSpec{"../evil.dll", Bytes{1U}, 0U}});
        const msixaudit::AuditReport report =
            msixaudit::audit_package(package.bytes, default_options());
        CHECK(!report.ok());
        CHECK(has_issue(report, "zip.unsafe_path"));
    }
    {
        const BuiltPackage package =
            build_package(false, {FileSpec{"C:\\evil.dll", Bytes{1U}, 0U}});
        const msixaudit::AuditReport report =
            msixaudit::audit_package(package.bytes, default_options());
        CHECK(!report.ok());
        CHECK(has_issue(report, "zip.unsafe_path"));
    }
    {
        const BuiltPackage package =
            build_package(false, {FileSpec{"empty/", Bytes{}, 0U}});
        const msixaudit::AuditReport report =
            msixaudit::audit_package(package.bytes, default_options());
        CHECK(!report.ok());
        CHECK(has_issue(report, "zip.unsafe_path"));
    }
}

void test_trailing_data() {
    BuiltPackage package = build_package(false, {});
    package.bytes.push_back(0x41U);
    const msixaudit::AuditReport report =
        msixaudit::audit_package(package.bytes, default_options());
    CHECK(!report.ok());
    CHECK(has_issue(report, "zip.eocd_not_at_end"));
}

void test_block_hash_tamper() {
    BuiltPackage package = build_package(false, {});
    const EntryLocation* payload = find_location(package, "bin/Payload.dll");
    CHECK(payload != nullptr);
    if (payload != nullptr) {
        package.bytes[payload->data_offset + 65536U + 10U] ^= 0x01U;
        refresh_crc(package, "bin/Payload.dll");
    }
    const msixaudit::AuditReport report =
        msixaudit::audit_package(package.bytes, default_options());
    CHECK(!report.ok());
    CHECK(has_issue(report, "blockmap.hash_mismatch"));
    CHECK(issue_detail_contains(report, "blockmap.hash_mismatch", "offset 65536"));

    BuiltPackage without_crc_fix = build_package(false, {});
    const EntryLocation* raw_payload =
        find_location(without_crc_fix, "bin/Payload.dll");
    CHECK(raw_payload != nullptr);
    if (raw_payload != nullptr) {
        without_crc_fix.bytes[raw_payload->data_offset + 65536U + 10U] ^= 0x01U;
    }
    const msixaudit::AuditReport raw_report =
        msixaudit::audit_package(without_crc_fix.bytes, default_options());
    CHECK(!raw_report.ok());
    CHECK(has_issue(raw_report, "zip.crc_mismatch"));
    CHECK(has_issue(raw_report, "blockmap.hash_mismatch"));
}

void test_ghost_file() {
    const BuiltPackage package =
        build_package(false, {FileSpec{"bin/evil.dll", Bytes{0x4DU, 0x5AU}, 0U}});
    const msixaudit::AuditReport report =
        msixaudit::audit_package(package.bytes, default_options());
    CHECK(!report.ok());
    CHECK(has_issue(report, "blockmap.ghost_file"));
}

void test_block_map_tamper_axbm() {
    BuiltPackage package = build_package(false, {});
    const EntryLocation* block_map = find_location(package, "AppxBlockMap.xml");
    CHECK(block_map != nullptr);
    if (block_map != nullptr) {
        std::string xml(
            package.bytes.begin() + static_cast<std::ptrdiff_t>(block_map->data_offset),
            package.bytes.begin() + static_cast<std::ptrdiff_t>(
                                        block_map->data_offset + block_map->data_size));
        const std::size_t position = xml.find("appx/2010/blockmap");
        CHECK(position != std::string::npos);
        if (position != std::string::npos) {
            xml[position + 5U] = '1';
            xml[position + 6U] = '1';
            std::copy(xml.begin(), xml.end(),
                      package.bytes.begin() +
                          static_cast<std::ptrdiff_t>(block_map->data_offset));
            refresh_crc(package, "AppxBlockMap.xml");
        }
    }
    const msixaudit::AuditReport report =
        msixaudit::audit_package(package.bytes, default_options());
    CHECK(!report.ok());
    CHECK(has_issue(report, "signature.axbm_mismatch"));
}

void test_bad_magic() {
    BuiltPackage package = build_package(false, {});
    const EntryLocation* signature = find_location(package, "AppxSignature.p7x");
    CHECK(signature != nullptr);
    if (signature != nullptr) {
        package.bytes[signature->data_offset] = 'X';
        refresh_crc(package, "AppxSignature.p7x");
    }
    const msixaudit::AuditReport report =
        msixaudit::audit_package(package.bytes, default_options());
    CHECK(!report.ok());
    CHECK(has_issue(report, "signature.parse"));
}

void test_verifier_policy() {
    const BuiltPackage package = build_package(false, {});
    msixaudit::AuditOptions options;
    options.verify_signature =
        [](const msixaudit::SignatureView&, std::string& reason) {
            reason = "untrusted signer";
            return false;
        };
    const msixaudit::AuditReport rejected =
        msixaudit::audit_package(package.bytes, options);
    CHECK(!rejected.ok());
    CHECK(has_issue(rejected, "signature.invalid"));
    CHECK(!rejected.signature_verified);

    msixaudit::AuditOptions missing;
    const msixaudit::AuditReport unverified =
        msixaudit::audit_package(package.bytes, missing);
    CHECK(!unverified.ok());
    CHECK(has_issue(unverified, "signature.verifier_missing"));
}

void test_doctype_rejected() {
    const BuiltPackage package = build_package(false, {}, true);
    const msixaudit::AuditReport report =
        msixaudit::audit_package(package.bytes, default_options());
    CHECK(!report.ok());
    CHECK(has_issue(report, "blockmap.parse"));
    CHECK(issue_detail_contains(report, "blockmap.parse", "DTD"));
}

}  // namespace

int main() {
    test_hashes_and_inflate();
    test_valid_package();
    test_zip64_package();
    test_case_slash_shadow();
    test_lfh_cd_mismatch();
    test_traversal_and_directory_names();
    test_trailing_data();
    test_block_hash_tamper();
    test_ghost_file();
    test_block_map_tamper_axbm();
    test_bad_magic();
    test_verifier_policy();
    test_doctype_rejected();

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
