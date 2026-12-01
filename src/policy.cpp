#include "sshv/policy.hpp"

namespace sshv {

namespace {

bool startsWith(std::string_view value, std::string_view prefix) {
    return value.size() >= prefix.size() &&
           value.compare(0, prefix.size(), prefix) == 0;
}

bool endsWith(std::string_view value, std::string_view suffix) {
    return value.size() >= suffix.size() &&
           value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

}  // namespace

bool WeakRule::matches(std::string_view algorithm, std::string& matchedPattern) const {
    bool hit = false;
    switch (match) {
        case Match::Exact:
            hit = (algorithm == target);
            break;
        case Match::Prefix:
            hit = startsWith(algorithm, target);
            break;
        case Match::Suffix:
            hit = endsWith(algorithm, target);
            break;
    }
    if (hit) {
        matchedPattern = pattern;
    }
    return hit;
}

AlgorithmPolicy::AlgorithmPolicy() {
    rules_.push_back(WeakRule{
        "diffie-hellman-group1-sha1", WeakRule::Match::Exact,
        "diffie-hellman-group1-sha1",
        "Merkle-Damgard SHA-1 group1 key exchange is broken (Logjam-era)"});
    // Prefix match covers the bare ssh-dss host key and its certificate
    // variants such as ssh-dss-cert-v01@openssh.com.
    rules_.push_back(WeakRule{
        "ssh-dss*", WeakRule::Match::Prefix,
        "ssh-dss",
        "DSS/SHA-1 host key algorithm is weak and deprecated"});
    rules_.push_back(WeakRule{
        "arcfour*", WeakRule::Match::Prefix,
        "arcfour",
        "ARC4 stream cipher is biased and trivially weak"});
    rules_.push_back(WeakRule{
        "*-cbc", WeakRule::Match::Suffix,
        "-cbc",
        "CBC-mode SSH ciphers are vulnerable to padding-oracle / Terrapin-class issues"});
    rules_.push_back(WeakRule{
        "hmac-md5*", WeakRule::Match::Prefix,
        "hmac-md5",
        "HMAC-MD5 MAC is deprecated and below modern integrity requirements"});
}

void AlgorithmPolicy::addRule(WeakRule rule) {
    rules_.push_back(std::move(rule));
}

bool AlgorithmPolicy::isWeak(std::string_view algorithm, std::string* matchedRule) const {
    for (const WeakRule& rule : rules_) {
        std::string matched;
        if (rule.matches(algorithm, matched)) {
            if (matchedRule != nullptr) {
                *matchedRule = std::move(matched);
            }
            return true;
        }
    }
    return false;
}

std::vector<AlgorithmViolation> AlgorithmPolicy::inspect(const AlgorithmLists& lists) const {
    std::vector<AlgorithmViolation> violations;
    for (std::size_t listIndex = 0; listIndex < AlgorithmLists::kListCount; ++listIndex) {
        const std::vector<std::string>& names = lists.listAt(listIndex);
        for (const std::string& algorithm : names) {
            for (const WeakRule& rule : rules_) {
                std::string matched;
                if (rule.matches(algorithm, matched)) {
                    AlgorithmViolation violation;
                    violation.listIndex = listIndex;
                    violation.listName = AlgorithmLists::listName(listIndex);
                    violation.algorithm = algorithm;
                    violation.rule = std::move(matched);
                    violation.rationale = rule.rationale;
                    violations.push_back(std::move(violation));
                    // One rule firing per algorithm is enough; avoid duplicate
                    // reports when several globs overlap.
                    break;
                }
            }
        }
    }
    return violations;
}

Negotiation evaluateNegotiation(const AlgorithmLists& clientLists,
                               const AlgorithmLists& serverLists) {
    Negotiation negotiation;

    const MarkerInfo clientStrict = findMarker(clientLists.kex, kStrictClientMarker);
    negotiation.clientStrictMarker = clientStrict.present;
    negotiation.clientStrictMarkerFirst = clientStrict.first;

    const MarkerInfo serverStrict = findMarker(serverLists.kex, kStrictServerMarker);
    negotiation.serverStrictMarker = serverStrict.present;
    negotiation.serverStrictMarkerFirst = serverStrict.first;

    negotiation.clientExtInfo = containsName(clientLists.kex, kExtInfoClientIndicator);
    negotiation.serverExtInfo = containsName(serverLists.kex, kExtInfoServerIndicator);
    return negotiation;
}

}  // namespace sshv
