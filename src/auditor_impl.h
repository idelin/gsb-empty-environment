#pragma once

#include "cmaf_audit/cmaf_audit.h"
#include "detail.h"

#include <array>
#include <map>
#include <optional>
#include <vector>

namespace cmaf_audit {

struct FullHeader {
    uint8_t version = 0;
    uint32_t flags = 0;
};

struct Auditor::Impl {
    AuditResult result;
    bool fatal = false;
    uint64_t stream_offset = 0;
    const uint8_t* data = nullptr;
    uint64_t data_base = 0;
    std::optional<uint32_t> last_sequence;

    struct TencInfo {
        std::array<uint8_t, 16> kid{};
        uint8_t per_sample_iv_size = 8;
    };

    struct IvKey {
        uint32_t track_id = 0;
        std::array<uint8_t, 16> kid{};
        bool operator<(const IvKey& other) const {
            if (track_id != other.track_id) {
                return track_id < other.track_id;
            }
            return kid < other.kid;
        }
    };

    struct IvRecord {
        std::vector<uint8_t> iv;
        uint64_t high64 = 0;
        uint64_t counter_begin = 0;
        uint64_t counter_end = 0;
    };

    struct GeometrySample {
        uint64_t offset = 0;
        uint64_t size = 0;
        uint32_t trun_index = 0;
        uint32_t index_in_trun = 0;
    };

    std::optional<TencInfo> global_tenc;
    std::map<IvKey, std::vector<IvRecord>> iv_history;

    detail::ByteReader reader(const detail::Box& box, uint64_t begin);
    FullHeader readFull(const detail::Box& box);
    TencInfo parseTenc(const detail::Box& box);
    void cacheMoovTenc(const detail::Box& moov);
    void processMoof(const detail::Box& moof,
                     const std::vector<const detail::Box*>& mdats);
    TrafAudit processTraf(const detail::Box& traf,
                          const detail::Box& moof,
                          const std::vector<const detail::Box*>& mdats);
    void auditCenc(const detail::Box& traf, TrafAudit& out,
                   const std::vector<GeometrySample>& geometry,
                   const std::vector<const detail::Box*>& mdats);
    void trackIv(const IvKey& key, const std::vector<uint8_t>& iv,
                 uint64_t protected_bytes, uint64_t offending_offset);
};

}  // namespace cmaf_audit
