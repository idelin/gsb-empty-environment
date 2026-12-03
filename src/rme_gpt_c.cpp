// C ABI implementation for rme_gpt.

#include "rme_gpt/rme_gpt_c.h"

#include "rme_gpt/rme_gpt.hpp"

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

void copy_string(char* dst, std::size_t dst_size, const std::string& src) {
    if (dst_size == 0) return;
    const std::size_t copy_len =
        src.size() < dst_size - 1 ? src.size() : dst_size - 1;
    std::memcpy(dst, src.data(), copy_len);
    dst[copy_len] = '\0';
}

int to_c_pas(rme_gpt::Pas pas) {
    return static_cast<int>(pas);
}

}  // namespace

// Definition of the opaque handle declared in rme_gpt_c.h.
struct rme_gpt_verifier {
    rme_gpt::Geometry geometry;
    rme_gpt::Policy policy;
};

extern "C" {

const char* rme_gpt_version_string(void) {
    return RME_GPT_VERSION_STRING;
}

rme_gpt_verifier_t* rme_gpt_verifier_create(uint64_t granule_bytes,
                                           uint64_t l0_region_bytes,
                                           uint64_t protected_bytes) {
    rme_gpt::GranuleSize granule{};
    rme_gpt::L0RegionSize l0_region{};
    if (!rme_gpt::parse_granule_size(std::to_string(granule_bytes), granule) &&
        granule_bytes != 0x1000ULL && granule_bytes != 0x4000ULL &&
        granule_bytes != 0x10000ULL) {
        return nullptr;
    }
    if (granule_bytes == 0x1000ULL) granule = rme_gpt::GranuleSize::KB4;
    if (granule_bytes == 0x4000ULL) granule = rme_gpt::GranuleSize::KB16;
    if (granule_bytes == 0x10000ULL) granule = rme_gpt::GranuleSize::KB64;

    if (!rme_gpt::parse_l0_region_size(std::to_string(l0_region_bytes),
                                       l0_region) &&
        l0_region_bytes != (1ULL << 30) &&
        l0_region_bytes != (1ULL << 34) &&
        l0_region_bytes != (1ULL << 36) &&
        l0_region_bytes != (1ULL << 39)) {
        return nullptr;
    }
    if (l0_region_bytes == (1ULL << 30))
        l0_region = rme_gpt::L0RegionSize::GiB1;
    if (l0_region_bytes == (1ULL << 34))
        l0_region = rme_gpt::L0RegionSize::GiB16;
    if (l0_region_bytes == (1ULL << 36))
        l0_region = rme_gpt::L0RegionSize::GiB64;
    if (l0_region_bytes == (1ULL << 39))
        l0_region = rme_gpt::L0RegionSize::GiB512;

    if (protected_bytes == 0 || l0_region_bytes > protected_bytes) {
        return nullptr;
    }

    rme_gpt_verifier* verifier =
        static_cast<rme_gpt_verifier*>(std::calloc(1, sizeof(rme_gpt_verifier)));
    if (verifier == nullptr) return nullptr;
    verifier->geometry.granule = granule;
    verifier->geometry.l0_region = l0_region;
    verifier->geometry.protected_bytes = protected_bytes;
    verifier->policy = rme_gpt::Policy::rme_default();
    return verifier;
}

void rme_gpt_verifier_destroy(rme_gpt_verifier_t* verifier) {
    std::free(verifier);
}

rme_gpt_status_t rme_gpt_verify_mappings(const rme_gpt_verifier_t* verifier,
                                         const rme_gpt_mapping_t* mappings,
                                         size_t count,
                                         rme_gpt_report_t* report) {
    if (verifier == nullptr || report == nullptr) {
        return RME_GPT_STATUS_EINVAL;
    }
    if (count != 0 && mappings == nullptr) {
        return RME_GPT_STATUS_EINVAL;
    }

    rme_gpt::Plan plan(verifier->geometry);
    for (size_t i = 0; i < count; ++i) {
        const rme_gpt_mapping_t& src = mappings[i];
        rme_gpt::Region region;
        region.base = src.base;
        region.size = src.size;
        if (src.pas < 0 || src.pas > RME_GPT_PAS_REALM) {
            return RME_GPT_STATUS_EINVAL;
        }
        region.pas = static_cast<rme_gpt::Pas>(src.pas);
        switch (src.level) {
            case RME_GPT_LEVEL_L0_BLOCK:
                region.level = rme_gpt::MappingLevel::L0Block;
                break;
            case RME_GPT_LEVEL_L1_PAGE:
                region.level = rme_gpt::MappingLevel::L1Page;
                break;
            case RME_GPT_LEVEL_AUTO:
            default:
                region.level = rme_gpt::MappingLevel::Auto;
                break;
        }
        region.attrs.memory = src.memory_type == RME_GPT_MEM_DEVICE
                                  ? rme_gpt::MemoryType::Device
                                  : rme_gpt::MemoryType::Normal;
        region.attrs.access = src.access == RME_GPT_ACCESS_READ_ONLY
                                  ? rme_gpt::AccessMode::ReadOnly
                                  : rme_gpt::AccessMode::ReadWrite;
        region.attrs.executable = src.executable != 0;
        region.attrs.shareable = src.shareable != 0;
        if (src.origin != nullptr) region.origin = src.origin;
        plan.add_region(std::move(region));
    }

    rme_gpt::Verifier engine(verifier->policy);
    const rme_gpt::Report cpp_report = engine.verify(plan);

    report->ok = cpp_report.ok() ? 1 : 0;
    report->issue_count = cpp_report.issues.size();
    report->issues = nullptr;

    if (!cpp_report.issues.empty()) {
        report->issues = static_cast<rme_gpt_issue_t*>(
            std::calloc(cpp_report.issues.size(), sizeof(rme_gpt_issue_t)));
        if (report->issues == nullptr) {
            report->issue_count = 0;
            return RME_GPT_STATUS_ENOMEM;
        }
        for (size_t i = 0; i < cpp_report.issues.size(); ++i) {
            const rme_gpt::Issue& src = cpp_report.issues[i];
            rme_gpt_issue_t& dst = report->issues[i];
            dst.code = static_cast<int>(src.code);
            dst.severity = static_cast<int>(src.severity);
            dst.address = src.address;
            dst.end = src.end;
            dst.pas_a = to_c_pas(src.pas_a);
            dst.pas_b = to_c_pas(src.pas_b);
            dst.has_pas_pair = src.has_pas_pair ? 1 : 0;
            copy_string(dst.where_a, sizeof(dst.where_a), src.where_a);
            copy_string(dst.where_b, sizeof(dst.where_b), src.where_b);
            copy_string(dst.message, sizeof(dst.message), src.message);
        }
    }
    return RME_GPT_STATUS_OK;
}

void rme_gpt_report_free(rme_gpt_report_t* report) {
    if (report == nullptr) return;
    std::free(report->issues);
    report->issues = nullptr;
    report->issue_count = 0;
    report->ok = 0;
}

const char* rme_gpt_code_name(int code) {
    return rme_gpt::issue_code_name(static_cast<rme_gpt::IssueCode>(code));
}

const char* rme_gpt_pas_name(int pas) {
    if (pas < 0 || pas > RME_GPT_PAS_REALM) return "unknown";
    return rme_gpt::pas_name(static_cast<rme_gpt::Pas>(pas));
}

int rme_gpt_gpi_encoding(int pas) {
    if (pas < 0 || pas > RME_GPT_PAS_REALM) return -1;
    return static_cast<int>(
        rme_gpt::gpi_encoding(static_cast<rme_gpt::Pas>(pas)));
}

}  // extern "C"
