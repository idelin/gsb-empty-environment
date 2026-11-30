#include "dnssec/verify.hpp"

#include "dnssec/nsec3_hash.hpp"

namespace dnssec {
namespace {

using RecordRef = const Nsec3Record*;

struct ZoneParameters {
    std::uint16_t iterations = 0;
    std::vector<std::uint8_t> salt;
};

Result<ZoneParameters> extract_parameters(
    const std::vector<Nsec3Record>& records) {
    if (records.empty()) {
        return Result<ZoneParameters>::failure(ErrorCode::kNoNsec3Records);
    }

    ZoneParameters params;
    params.iterations = records.front().rdata.iterations();
    params.salt = records.front().rdata.salt();

    for (const Nsec3Record& record : records) {
        if (record.rdata.hash_algorithm() != 1U ||
            record.rdata.iterations() != params.iterations ||
            record.rdata.salt() != params.salt) {
            return Result<ZoneParameters>::failure(ErrorCode::kParameterMismatch);
        }
    }
    return Result<ZoneParameters>::success(std::move(params));
}

Result<Nsec3Hash> hash_name(const ZoneParameters& params, const WireName& name) {
    return nsec3_hash(name, params.iterations, params.salt);
}

RecordRef find_owner(const std::vector<Nsec3Record>& records,
                     const Nsec3Hash& hash) {
    for (const Nsec3Record& record : records) {
        if (record.owner == hash) {
            return &record;
        }
    }
    return nullptr;
}

RecordRef find_covering(const std::vector<Nsec3Record>& records,
                        const Nsec3Hash& hash) {
    for (const Nsec3Record& record : records) {
        if (nsec3_record_covers(record, hash)) {
            return &record;
        }
    }
    return nullptr;
}

// Drop the left-most label, returning a name one level closer to the root.
WireName drop_leftmost_label(const WireName& name) {
    return name.parent();
}

ProofResult bogus(ErrorCode code) {
    return ProofResult{ProofStatus::kBogus, ProofKind::kNone, code};
}

}  // namespace

Result<std::vector<std::uint8_t>> validate_nsec3_parameters(
    const std::vector<Nsec3Record>& records) {
    Result<ZoneParameters> params = extract_parameters(records);
    if (!params) {
        return Result<std::vector<std::uint8_t>>::failure(params.error());
    }
    return Result<std::vector<std::uint8_t>>::success(params.value().salt);
}

ProofResult verify_nxdomain(const std::vector<Nsec3Record>& records,
                            const WireName& qname) {
    Result<ZoneParameters> params = extract_parameters(records);
    if (!params) {
        return bogus(params.error());
    }

    // Walk from the apex toward the root (dropping left-most labels) until an
    // existing NSEC3 owner is found; that owner is the closest encloser.
    WireName candidate = qname;
    RecordRef closest_encloser = nullptr;
    while (true) {
        Result<Nsec3Hash> candidate_hash = hash_name(params.value(), candidate);
        if (!candidate_hash) {
            return bogus(candidate_hash.error());
        }
        closest_encloser = find_owner(records, candidate_hash.value());
        if (closest_encloser != nullptr) {
            break;
        }
        if (candidate.is_root()) {
            return bogus(ErrorCode::kClosestEncloserMissing);
        }
        candidate = drop_leftmost_label(candidate);
    }

    // The next closer name is the first non-existent step below the encloser.
    // Reconstruct it by prepending the removed labels back onto the encloser.
    WireName next_closer = candidate;
    {
        WireName rebuild = qname;
        std::vector<WireName> chain;
        while (!rebuild.equals(candidate)) {
            chain.push_back(rebuild);
            rebuild = drop_leftmost_label(rebuild);
        }
        if (!chain.empty()) {
            next_closer = chain.back();
        }
    }

    Result<Nsec3Hash> next_closer_hash =
        hash_name(params.value(), next_closer);
    if (!next_closer_hash) {
        return bogus(next_closer_hash.error());
    }
    RecordRef next_closer_record =
        find_covering(records, next_closer_hash.value());
    if (next_closer_record == nullptr) {
        return bogus(ErrorCode::kNextCloserNotCovered);
    }
    if (next_closer_record->rdata.opt_out()) {
        return ProofResult{ProofStatus::kInsecureDelegation,
                           ProofKind::kUnsignedDelegation,
                           ErrorCode::kOk};
    }

    const WireName wildcard = candidate.wildcard_child();
    Result<Nsec3Hash> wildcard_hash = hash_name(params.value(), wildcard);
    if (!wildcard_hash) {
        return bogus(wildcard_hash.error());
    }
    RecordRef wildcard_record = find_covering(records, wildcard_hash.value());
    if (wildcard_record == nullptr) {
        return bogus(ErrorCode::kWildcardNotCovered);
    }
    if (wildcard_record->rdata.opt_out()) {
        return ProofResult{ProofStatus::kInsecureDelegation,
                           ProofKind::kUnsignedDelegation,
                           ErrorCode::kOk};
    }

    return ProofResult{ProofStatus::kSecure, ProofKind::kNxdomain,
                       ErrorCode::kOk};
}

ProofResult verify_nodata(const std::vector<Nsec3Record>& records,
                          const WireName& qname,
                          std::uint16_t qtype) {
    Result<ZoneParameters> params = extract_parameters(records);
    if (!params) {
        return bogus(params.error());
    }

    Result<Nsec3Hash> qname_hash = hash_name(params.value(), qname);
    if (!qname_hash) {
        return bogus(qname_hash.error());
    }

    // Exact-match NODATA: an NSEC3 owner equals H(QNAME).
    if (RecordRef exact = find_owner(records, qname_hash.value())) {
        if (exact->rdata.has_type(qtype)) {
            return bogus(ErrorCode::kQtypePresent);
        }
        if (exact->rdata.has_type(5)) {  // CNAME
            return bogus(ErrorCode::kCnamePresent);
        }

        // An empty non-terminal only carries NSEC3 and its RRSIG.
        const bool is_ent =
            exact->rdata.has_type(47) &&  // NSEC3
            exact->rdata.has_type(46) &&  // RRSIG (NSEC3's own signature)
            exact->rdata.types().size() == 2;
        if (is_ent) {
            return ProofResult{ProofStatus::kSecure,
                               ProofKind::kNodataEmptyNonTerminal,
                               ErrorCode::kOk};
        }
        return ProofResult{ProofStatus::kSecure, ProofKind::kNodata,
                           ErrorCode::kOk};
    }

    // No exact owner: the name must be covered by some NSEC3.
    RecordRef covering = find_covering(records, qname_hash.value());
    if (covering == nullptr) {
        return bogus(ErrorCode::kQnameNotCovered);
    }
    if (covering->rdata.opt_out()) {
        return ProofResult{ProofStatus::kInsecureDelegation,
                           ProofKind::kUnsignedDelegation,
                           ErrorCode::kOk};
    }

    // Wildcard NODATA: locate the closest encloser and require that a
    // wildcard beneath it both exists and omits QTYPE/CNAME.
    WireName candidate = qname;
    RecordRef closest_encloser = nullptr;
    while (true) {
        Result<Nsec3Hash> candidate_hash = hash_name(params.value(), candidate);
        if (!candidate_hash) {
            return bogus(candidate_hash.error());
        }
        closest_encloser = find_owner(records, candidate_hash.value());
        if (closest_encloser != nullptr) {
            break;
        }
        if (candidate.is_root()) {
            return bogus(ErrorCode::kClosestEncloserMissing);
        }
        candidate = drop_leftmost_label(candidate);
    }

    const WireName wildcard = candidate.wildcard_child();
    Result<Nsec3Hash> wildcard_hash = hash_name(params.value(), wildcard);
    if (!wildcard_hash) {
        return bogus(wildcard_hash.error());
    }
    RecordRef wildcard_record = find_owner(records, wildcard_hash.value());
    if (wildcard_record == nullptr) {
        return bogus(ErrorCode::kWildcardDoesNotExist);
    }
    if (wildcard_record->rdata.has_type(qtype) ||
        wildcard_record->rdata.has_type(5)) {
        return bogus(wildcard_record->rdata.has_type(qtype)
                         ? ErrorCode::kQtypePresent
                         : ErrorCode::kCnamePresent);
    }

    return ProofResult{ProofStatus::kSecure, ProofKind::kNodataWildcard,
                       ErrorCode::kOk};
}

ProofResult verify_unsigned_delegation(
    const std::vector<Nsec3Record>& records,
    const WireName& qname) {
    Result<ZoneParameters> params = extract_parameters(records);
    if (!params) {
        return bogus(params.error());
    }

    Result<Nsec3Hash> qname_hash = hash_name(params.value(), qname);
    if (!qname_hash) {
        return bogus(qname_hash.error());
    }

    RecordRef record = find_covering(records, qname_hash.value());
    if (record == nullptr) {
        return bogus(ErrorCode::kQnameNotCovered);
    }
    if (!record->rdata.opt_out()) {
        return bogus(ErrorCode::kNoProof);
    }

    return ProofResult{ProofStatus::kInsecureDelegation,
                       ProofKind::kUnsignedDelegation, ErrorCode::kOk};
}

ProofResult verify_wildcard_expansion(
    const std::vector<Nsec3Record>& records,
    const WireName& qname) {
    Result<ZoneParameters> params = extract_parameters(records);
    if (!params) {
        return bogus(params.error());
    }

    // Closest encloser must exist.
    WireName candidate = qname;
    RecordRef closest_encloser = nullptr;
    while (true) {
        Result<Nsec3Hash> candidate_hash = hash_name(params.value(), candidate);
        if (!candidate_hash) {
            return bogus(candidate_hash.error());
        }
        closest_encloser = find_owner(records, candidate_hash.value());
        if (closest_encloser != nullptr) {
            break;
        }
        if (candidate.is_root()) {
            return bogus(ErrorCode::kClosestEncloserMissing);
        }
        candidate = drop_leftmost_label(candidate);
    }

    // Reconstruct the next closer name (the step below the encloser).
    WireName next_closer = candidate;
    {
        WireName rebuild = qname;
        std::vector<WireName> chain;
        while (!rebuild.equals(candidate)) {
            chain.push_back(rebuild);
            rebuild = drop_leftmost_label(rebuild);
        }
        if (!chain.empty()) {
            next_closer = chain.back();
        }
    }

    Result<Nsec3Hash> next_closer_hash =
        hash_name(params.value(), next_closer);
    if (!next_closer_hash) {
        return bogus(next_closer_hash.error());
    }
    RecordRef next_closer_record =
        find_covering(records, next_closer_hash.value());
    if (next_closer_record == nullptr) {
        return bogus(ErrorCode::kNextCloserNotCovered);
    }
    if (next_closer_record->rdata.opt_out()) {
        return ProofResult{ProofStatus::kInsecureDelegation,
                           ProofKind::kUnsignedDelegation,
                           ErrorCode::kOk};
    }

    // The source wildcard "*.<encloser>" must exist as an NSEC3 owner.
    const WireName wildcard = candidate.wildcard_child();
    Result<Nsec3Hash> wildcard_hash = hash_name(params.value(), wildcard);
    if (!wildcard_hash) {
        return bogus(wildcard_hash.error());
    }
    if (find_owner(records, wildcard_hash.value()) == nullptr) {
        return bogus(ErrorCode::kWildcardDoesNotExist);
    }

    return ProofResult{ProofStatus::kSecure, ProofKind::kWildcardExpansion,
                       ErrorCode::kOk};
}

}  // namespace dnssec
