#include "internal.hpp"

namespace dotnet_audit {

bool AuditReport::ok() const {
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::Error) {
            return false;
        }
    }
    return true;
}

bool has_finding(const AuditReport& report, const std::string& code) {
    for (const Finding& finding : report.findings) {
        if (finding.code == code) {
            return true;
        }
    }
    return false;
}

AuditReport audit_assembly(const uint8_t* data, std::size_t size,
                           const AuditPolicy& policy) {
    AuditReport report;
    if (data == nullptr || size == 0) {
        detail::add_error(&report, finding_code::kPeTruncated,
                          "empty input image");
        return report;
    }

    detail::ByteReader reader(data, size);
    detail::PeContext pe;
    detail::MetadataContext md;
    std::vector<uint8_t> public_key_blob;

    bool pe_ok = detail::parse_pe(reader, &report, &pe);
    if (pe_ok) {
        pe_ok = detail::parse_metadata(reader, pe, &report, &md);
    }
    bool tables_ok = false;
    if (pe_ok) {
        tables_ok =
            detail::audit_tables(reader, pe, &md, &report,
                                 &public_key_blob);
    }

    // Strong-name / policy checks rely only on PE-level mappings and run even
    // if metadata table content had heap-index errors, so every attack class
    // is reported in a single pass.
    if (pe_ok) {
        detail::audit_strong_name_and_policy(reader, pe, md, policy,
                                             public_key_blob, &report);
    }

    AssemblyInfo& info = report.info;
    info.pe32_plus = pe.pe32_plus;
    info.cor20_cb = pe.cor20_cb;
    info.cor20_flags = pe.cor20_flags;
    info.entry_point = pe.entry_point;
    info.metadata_rva = pe.metadata_rva;
    info.metadata_size = pe.metadata_size;
    info.strong_name_rva = pe.strong_name_rva;
    info.strong_name_size = pe.strong_name_size;
    info.stream_count = static_cast<uint32_t>(md.streams.size());
    for (uint32_t i = 0; i < 64u; ++i) {
        info.table_row_counts[i] =
            i < detail::kTableCount ? md.row_counts[i] : 0u;
    }
    info.has_assembly_table = md.row_counts[detail::kTableAssembly] == 1u;
    if (tables_ok && !public_key_blob.empty()) {
        info.has_public_key = true;
        info.public_key_sha256 =
            sha256(public_key_blob.data(), public_key_blob.size());
    }

    return report;
}

AuditReport audit_assembly(const std::vector<uint8_t>& data,
                           const AuditPolicy& policy) {
    return audit_assembly(data.data(), data.size(), policy);
}

}  // namespace dotnet_audit
