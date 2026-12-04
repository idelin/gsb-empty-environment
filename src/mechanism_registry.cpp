#include "gs2/mechanism_registry.hpp"

namespace gs2 {

namespace {

std::string normalizeName(std::string_view saslName) {
    static constexpr std::string_view plusSuffix = "-PLUS";
    std::string normalized(saslName);
    if (normalized.size() >= plusSuffix.size() &&
        normalized.compare(normalized.size() - plusSuffix.size(),
                           plusSuffix.size(), plusSuffix) == 0) {
        normalized.resize(normalized.size() - plusSuffix.size());
    }
    return normalized;
}

}  // namespace

Gs2Error MechanismRegistry::registerMechanism(std::string_view saslName,
                                              std::string_view dottedOid) {
    if (saslName.empty()) {
        return Gs2Error::UnknownMechanism;
    }
    Oid oid;
    Gs2Error error = Oid::fromDotted(dottedOid, oid);
    if (error != Gs2Error::Ok) {
        return error;
    }
    entries_.insert_or_assign(normalizeName(saslName), std::move(oid));
    return Gs2Error::Ok;
}

Gs2Error MechanismRegistry::lookup(std::string_view saslName,
                                   const Oid*& oid) const {
    const auto it = entries_.find(normalizeName(saslName));
    if (it == entries_.end()) {
        return Gs2Error::UnknownMechanism;
    }
    oid = &it->second;
    return Gs2Error::Ok;
}

MechanismRegistry MechanismRegistry::createDefault() {
    MechanismRegistry registry;

    // RFC 1964 Kerberos V5, grandfathered GS2 names per RFC 5801 section 15.
    registry.registerMechanism("GS2-KRB5", "1.2.840.113554.1.2.2");

    // RFC 4178 SPNEGO.
    registry.registerMechanism("GSS-SPNEGO", "1.3.6.1.5.5.2");

    // RFC 5802 SCRAM-SHA-1 and RFC 7677 SCRAM-SHA-256 GSS-API OIDs.
    registry.registerMechanism("SCRAM-SHA-1", "1.3.6.1.5.5.14");
    registry.registerMechanism("SCRAM-SHA-256", "1.3.6.1.5.5.18");

    return registry;
}

}  // namespace gs2
