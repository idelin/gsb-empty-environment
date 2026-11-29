#include "internal.hpp"

#include <algorithm>
#include <exception>

namespace msixaudit {
namespace detail {

namespace {

const std::vector<std::string>& reserved_package_names() {
    static const std::vector<std::string> names = {
        "appxblockmap.xml",
        "appxsignature.p7x",
        "[content_types].xml",
        "appxmetadata/codeintegrity.cat",
    };
    return names;
}

bool is_reserved(const std::string& name) {
    const std::vector<std::string>& names = reserved_package_names();
    return std::find(names.begin(), names.end(), name) != names.end();
}

const ZipEntry* find_entry(const ZipArchive& archive, const std::string& name) {
    for (const ZipEntry& entry : archive.entries) {
        if (entry.normalized_name == name) {
            return &entry;
        }
    }
    return nullptr;
}

struct DigestCandidates {
    std::vector<std::vector<std::uint8_t>> values;
    std::vector<const char*> labels;

    void add(std::vector<std::uint8_t> value, const char* label) {
        values.push_back(std::move(value));
        labels.push_back(label);
    }
};

void add_entry_bytes(std::vector<std::uint8_t>& output, const ZipEntry& entry,
                     ByteView archive, bool include_payload) {
    const ByteView header = entry.lfh(archive);
    output.insert(output.end(), header.begin(), header.end());
    if (include_payload) {
        const ByteView payload = entry.data(archive);
        output.insert(output.end(), payload.begin(), payload.end());
    }
}

std::vector<std::uint8_t> hash_concatenated_entries(
    ByteView package, const std::vector<const ZipEntry*>& entries,
    bool include_payload) {
    std::vector<std::uint8_t> bytes;
    for (const ZipEntry* entry : entries) {
        add_entry_bytes(bytes, *entry, package, include_payload);
    }
    return sha256(ByteView(bytes));
}

std::vector<std::uint8_t> hash_entry_payloads(
    ByteView package, const std::vector<const ZipEntry*>& entries) {
    std::vector<std::uint8_t> bytes;
    for (const ZipEntry* entry : entries) {
        const ByteView payload = entry->data(package);
        bytes.insert(bytes.end(), payload.begin(), payload.end());
    }
    return sha256(ByteView(bytes));
}

std::vector<std::uint8_t> hash_cd_without_signature(
    const ZipArchive& archive, ByteView package, const ZipEntry* signature_entry) {
    std::vector<std::uint8_t> bytes;
    for (const ZipEntry& entry : archive.entries) {
        if (&entry == signature_entry) {
            continue;
        }
        const ByteView record = entry.cd_record(package);
        bytes.insert(bytes.end(), record.begin(), record.end());
    }
    return sha256(ByteView(bytes));
}

std::string hex(const std::vector<std::uint8_t>& value) {
    static const char digits[] = "0123456789abcdef";
    std::string output;
    output.reserve(value.size() * 2U);
    for (std::uint8_t byte : value) {
        output.push_back(digits[(byte >> 4U) & 0x0FU]);
        output.push_back(digits[byte & 0x0FU]);
    }
    return output;
}

bool matches_any(const std::vector<std::uint8_t>& actual,
                 const DigestCandidates& candidates) {
    for (const std::vector<std::uint8_t>& candidate : candidates.values) {
        if (constant_time_equal(ByteView(actual), ByteView(candidate))) {
            return true;
        }
    }
    return false;
}

void audit_block_map(const ZipArchive& archive, BlockMap& block_map,
                     AuditReport& report, Collector& collector) {
    report.block_map_file_count = block_map.files.size();
    report.block_map_hash_method = block_map.hash_method;

    std::map<std::string, const ZipEntry*> package_files;
    for (const ZipEntry& entry : archive.entries) {
        if (!is_reserved(entry.normalized_name)) {
            package_files.emplace(entry.normalized_name, &entry);
        }
    }
    std::map<std::string, const BlockMapFile*> mapped_files;
    for (const BlockMapFile& file : block_map.files) {
        mapped_files.emplace(file.normalized_name, &file);
        if (is_reserved(file.normalized_name)) {
            continue;
        }
        if (package_files.find(file.normalized_name) == package_files.end()) {
            collector.error("blockmap.file_missing",
                            "BlockMap declares a file absent from the ZIP: " +
                                file.raw_name);
        }
    }
    for (const auto& pair : package_files) {
        if (mapped_files.find(pair.first) == mapped_files.end()) {
            collector.error("blockmap.ghost_file",
                            "ZIP file is not registered in AppxBlockMap.xml: " +
                                pair.second->raw_name);
        }
    }

    for (const BlockMapFile& file : block_map.files) {
        const ZipEntry* entry = find_entry(archive, file.normalized_name);
        if (entry == nullptr) {
            continue;
        }
        if (file.size != entry->uncompressed_size) {
            collector.error("blockmap.size_mismatch",
                            "BlockMap Size differs from ZIP uncompressed size: " +
                                file.raw_name);
        }
        if (file.lfh_size != entry->local_header_size) {
            collector.error("blockmap.lfh_size_mismatch",
                            "BlockMap LfhSize differs from actual LFH size: " +
                                file.raw_name);
        }
        if (file.size != entry->uncompressed.size()) {
            collector.error("blockmap.inflated_size_mismatch",
                            "BlockMap Size differs from inflated byte count: " +
                                file.raw_name);
            continue;
        }

        std::size_t offset = 0;
        for (std::size_t block_index = 0; block_index < file.blocks.size();
             ++block_index) {
            const BlockMapBlock& block = file.blocks[block_index];
            if (block.size > entry->uncompressed.size() - offset) {
                collector.error("blockmap.block_bounds",
                                "BlockMap block crosses the inflated file: " +
                                    file.raw_name);
                break;
            }
            const ByteView block_view(entry->uncompressed.data() + offset,
                                      static_cast<std::size_t>(block.size));
            const std::vector<std::uint8_t> digest =
                hash_bytes(block_map.algorithm, block_view);
            ++report.block_count;
            if (!constant_time_equal(ByteView(digest), ByteView(block.digest))) {
                collector.error(
                    "blockmap.hash_mismatch",
                    "64KB block hash mismatch in " + file.raw_name + " at offset " +
                        std::to_string(offset));
            }
            offset += static_cast<std::size_t>(block.size);
        }
    }
}

void audit_signature(const ZipArchive& archive, ByteView package,
                     const ZipEntry* block_map_entry,
                     const ZipEntry* content_types_entry,
                     const ZipEntry* signature_entry, const AuditOptions& options,
                     AuditReport& report, Collector& collector) {
    if (signature_entry == nullptr) {
        if (options.require_signature) {
            collector.error("signature.missing", "AppxSignature.p7x is missing");
        }
        return;
    }
    if (block_map_entry == nullptr) {
        collector.error("signature.blockmap_missing",
                        "cannot verify AXBM binding without AppxBlockMap.xml");
    }
    if (content_types_entry == nullptr) {
        collector.error("signature.content_types_missing",
                        "cannot verify AXCT binding without [Content_Types].xml");
    }

    P7xInfo p7x;
    std::string parse_error;
    if (!parse_p7x(ByteView(signature_entry->uncompressed), p7x, parse_error)) {
        collector.error("signature.parse", parse_error);
        return;
    }

    const std::vector<std::uint8_t> axct =
        content_types_entry == nullptr
            ? std::vector<std::uint8_t>{}
            : sha256(ByteView(content_types_entry->uncompressed));
    const std::vector<std::uint8_t> axbm =
        block_map_entry == nullptr
            ? std::vector<std::uint8_t>{}
            : sha256(ByteView(block_map_entry->uncompressed));

    std::vector<const ZipEntry*> local_entries;
    for (const ZipEntry& entry : archive.entries) {
        if (&entry != signature_entry) {
            local_entries.push_back(&entry);
        }
    }
    std::sort(local_entries.begin(), local_entries.end(),
              [](const ZipEntry* left, const ZipEntry* right) {
                  return left->local_header_offset < right->local_header_offset;
              });
    std::vector<const ZipEntry*> all_local_entries;
    for (const ZipEntry& entry : archive.entries) {
        all_local_entries.push_back(&entry);
    }
    std::sort(all_local_entries.begin(), all_local_entries.end(),
              [](const ZipEntry* left, const ZipEntry* right) {
                  return left->local_header_offset < right->local_header_offset;
              });

    DigestCandidates axpc;
    axpc.add(hash_concatenated_entries(package, local_entries, true),
             "local entries including payload, excluding signature");
    axpc.add(hash_concatenated_entries(package, local_entries, false),
             "local headers only, excluding signature");
    axpc.add(hash_concatenated_entries(package, all_local_entries, false),
             "local headers only, including signature");
    axpc.add(hash_entry_payloads(package, local_entries),
             "payload bytes only, excluding signature");

    DigestCandidates axcd;
    axcd.add(hash_cd_without_signature(archive, package, signature_entry),
             "central directory excluding signature record");
    const ByteView cd_region(package.data + archive.cd_offset, archive.cd_size);
    axcd.add(sha256(cd_region), "full central directory");

    if (content_types_entry != nullptr &&
        !constant_time_equal(ByteView(axct),
                             ByteView(p7x.axct.value.data(), p7x.axct.value.size()))) {
        collector.error("signature.axct_mismatch",
                        "[Content_Types].xml SHA-256 does not match AXCT");
    }
    if (block_map_entry != nullptr &&
        !constant_time_equal(ByteView(axbm),
                             ByteView(p7x.axbm.value.data(), p7x.axbm.value.size()))) {
        collector.error("signature.axbm_mismatch",
                        "AppxBlockMap.xml SHA-256 does not match AXBM");
    }
    if (!matches_any(axpc.values[0], axpc)) {
        collector.error("signature.axpc_mismatch",
                        "ZIP local metadata SHA-256 does not match AXPC (expected " +
                            hex(axpc.values[0]) + ")");
    }
    if (!matches_any(axcd.values[0], axcd)) {
        collector.error("signature.axcd_mismatch",
                        "Central directory SHA-256 does not match AXCD (expected " +
                            hex(axcd.values[0]) + ")");
    }

    if (!options.require_signature) {
        return;
    }
    if (!options.verify_signature) {
        collector.error("signature.verifier_missing",
                        "no cryptographic signature verifier was injected");
        return;
    }
    std::string reason;
    bool verified = false;
    try {
        verified = options.verify_signature(p7x.view, reason);
    } catch (const std::exception& exception) {
        reason = std::string("verifier threw: ") + exception.what();
    } catch (...) {
        reason = "verifier threw an unknown exception";
    }
    if (!verified) {
        collector.error("signature.invalid",
                        reason.empty() ? "PKCS#7 signature verification failed" : reason);
    } else {
        report.signature_verified = true;
    }
}

}  // namespace
}  // namespace detail

AuditReport audit_package(ByteView package, const AuditOptions& options) {
    AuditReport report;
    detail::Collector collector{report};
    detail::ZipArchive archive;
    if (!detail::parse_zip(package, archive, collector)) {
        return report;
    }
    report.zip_entry_count = archive.entries.size();

    std::size_t total_inflated = 0;
    for (detail::ZipEntry& entry : archive.entries) {
        if (entry.uncompressed_size > options.max_inflated_entry_bytes) {
            collector.error("zip.entry_too_large",
                            "declared uncompressed size exceeds limit: " +
                                entry.raw_name);
            continue;
        }
        const std::size_t remaining_total =
            total_inflated >= options.max_total_inflated_bytes
                ? 0U
                : options.max_total_inflated_bytes - total_inflated;
        if (entry.uncompressed_size > remaining_total) {
            collector.error("zip.total_too_large",
                            "total inflated size limit exceeded at: " + entry.raw_name);
            continue;
        }
        const std::size_t max_output =
            std::min(options.max_inflated_entry_bytes, remaining_total);

        if (entry.method == 0U) {
            if (entry.compressed_size != entry.uncompressed_size) {
                collector.error("zip.stored_size_mismatch",
                                "stored entry sizes differ: " + entry.raw_name);
                continue;
            }
            const ByteView data = entry.data(package);
            entry.uncompressed.assign(data.begin(), data.end());
        } else {
            std::string inflate_error;
            if (!detail::inflate_raw_checked(entry.data(package), max_output,
                                             entry.uncompressed, inflate_error)) {
                collector.error("zip.inflate_failed",
                                entry.raw_name + ": " + inflate_error);
                continue;
            }
        }
        if (entry.uncompressed.size() != entry.uncompressed_size) {
            collector.error("zip.inflated_size_mismatch",
                            "inflated size differs from declared size: " +
                                entry.raw_name);
            continue;
        }
        if (detail::crc32(ByteView(entry.uncompressed)) != entry.crc) {
            collector.error("zip.crc_mismatch",
                            "CRC-32 mismatch for ZIP entry: " + entry.raw_name);
        }
        total_inflated += entry.uncompressed.size();
    }
    const detail::ZipEntry* block_map_entry =
        detail::find_entry(archive, "appxblockmap.xml");
    const detail::ZipEntry* signature_entry =
        detail::find_entry(archive, "appxsignature.p7x");
    const detail::ZipEntry* content_types_entry =
        detail::find_entry(archive, "[content_types].xml");

    if (block_map_entry == nullptr) {
        if (options.require_block_map) {
            collector.error("blockmap.missing", "AppxBlockMap.xml is missing");
        }
    } else {
        detail::BlockMap block_map;
        std::string block_map_error;
        if (!detail::parse_block_map(ByteView(block_map_entry->uncompressed),
                                     block_map, block_map_error)) {
            collector.error("blockmap.parse", block_map_error);
        } else {
            detail::audit_block_map(archive, block_map, report, collector);
        }
    }

    if (content_types_entry == nullptr) {
        collector.error("package.content_types_missing",
                        "[Content_Types].xml is missing");
    }
    detail::audit_signature(archive, package, block_map_entry, content_types_entry,
                            signature_entry, options, report, collector);
    return report;
}

}  // namespace msixaudit
