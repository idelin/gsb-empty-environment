#ifndef SSHV_POLICY_HPP
#define SSHV_POLICY_HPP

#include "sshv/namelist.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace sshv {

// A single weak-algorithm rule. Matching is case-sensitive because SSH
// algorithm identifiers are lowercase tokens.
struct WeakRule {
    enum class Match { Exact, Prefix, Suffix };

    std::string pattern;  // human-readable glob, e.g. "arcfour*" or "*-cbc"
    Match match;
    std::string target;   // literal used for the comparison
    std::string rationale;

    bool matches(std::string_view algorithm, std::string& matchedPattern) const;
};

struct AlgorithmViolation {
    std::size_t listIndex = 0;
    std::string listName;
    std::string algorithm;
    std::string rule;
    std::string rationale;
};

// Default policy blocks exactly the algorithm families mandated by the task:
//   diffie-hellman-group1-sha1, ssh-dss (incl. certificates),
//   arcfour*, *-cbc, hmac-md5*.
class AlgorithmPolicy {
public:
    AlgorithmPolicy();

    void addRule(WeakRule rule);

    // Return every weak algorithm found across all ten name-lists.
    std::vector<AlgorithmViolation> inspect(const AlgorithmLists& lists) const;

    // Convenience predicate; matchedRule receives the glob that fired.
    bool isWeak(std::string_view algorithm, std::string* matchedRule = nullptr) const;

    const std::vector<WeakRule>& rules() const { return rules_; }

private:
    std::vector<WeakRule> rules_;
};

// Evaluate strict-KEX / ext-info markers for both KEXINIT views.
struct Negotiation {
    bool clientStrictMarker = false;  // kex-strict-c-v00@openssh.com present
    bool serverStrictMarker = false;  // kex-strict-s-v00@openssh.com present
    bool clientStrictMarkerFirst = false;
    bool serverStrictMarkerFirst = false;
    bool clientExtInfo = false;       // ext-info-c advertised by client
    bool serverExtInfo = false;       // ext-info-s advertised by server

    // Strict KEX is jointly enabled when both role markers are present.
    bool strictEnabled() const { return clientStrictMarker && serverStrictMarker; }
    // Faithful OpenSSH behavior requires each marker to be the first kex name.
    bool strictMarkersFirst() const {
        return clientStrictMarkerFirst && serverStrictMarkerFirst;
    }
};

// Evaluate joint Strict KEX and RFC 8308 ext-info indicators from the two
// sides' kex_algorithms lists (list index 0 of each KEXINIT).
Negotiation evaluateNegotiation(const AlgorithmLists& clientLists,
                               const AlgorithmLists& serverLists);

}  // namespace sshv

#endif  // SSHV_POLICY_HPP
