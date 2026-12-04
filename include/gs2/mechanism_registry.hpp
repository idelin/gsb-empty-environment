#ifndef GS2_MECHANISM_REGISTRY_HPP
#define GS2_MECHANISM_REGISTRY_HPP

#include <string>
#include <string_view>
#include <unordered_map>

#include "gs2/gs2_error.hpp"
#include "gs2/oid.hpp"

namespace gs2 {

// Maps negotiated SASL mechanism names (SCRAM-SHA-256, GS2-KRB5, ...) to the
// GSS-API mechanism OID carried inside the InitialContextToken.
class MechanismRegistry {
public:
    MechanismRegistry() = default;

    // Registry pre-populated with the RFC 5801/5802/7677 and RFC 1964
    // mechanisms, including their channel-binding "-PLUS" variants.
    static MechanismRegistry createDefault();

    Gs2Error registerMechanism(std::string_view saslName,
                               std::string_view dottedOid);

    // Looks up the OID registered for `saslName`. A trailing "-PLUS" is
    // transparently stripped because it names the same GSS-API mechanism.
    Gs2Error lookup(std::string_view saslName, const Oid*& oid) const;

    std::size_t size() const noexcept { return entries_.size(); }

private:
    std::unordered_map<std::string, Oid> entries_;
};

}  // namespace gs2

#endif  // GS2_MECHANISM_REGISTRY_HPP
