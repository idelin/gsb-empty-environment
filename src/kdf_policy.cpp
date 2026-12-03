#include "eap_aka_prime/kdf_policy.hpp"

#include <algorithm>
#include <set>

namespace eapaka {

bool kdf_is_supported(std::uint16_t kdf, const std::vector<std::uint16_t>& supported) {
    return std::find(supported.begin(), supported.end(), kdf) != supported.end();
}

Status verify_network_name(ByteView received_name, const std::string& expected_name) {
    const Bytes expected = as_bytes(expected_name);
    if (received_name.size != expected.size() ||
        !constant_time_equal(received_name.data, expected.data(), expected.size())) {
        return Status::failure(Error::InvalidKdfInput,
                               "AT_KDF_INPUT does not match the authorized service network");
    }
    return Status::success();
}

namespace {

bool has_duplicate(const std::vector<std::uint16_t>& values) {
    std::set<std::uint16_t> seen;
    for (std::uint16_t value : values) {
        if (!seen.insert(value).second) {
            return true;
        }
    }
    return false;
}

bool is_ordered_subsequence(const std::vector<std::uint16_t>& offered,
                           const std::vector<std::uint16_t>& canonical) {
    std::size_t canonical_index = 0;
    for (std::uint16_t value : offered) {
        bool found = false;
        while (canonical_index < canonical.size()) {
            if (canonical[canonical_index++] == value) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

}  // namespace

Status evaluate_kdf_bid(const std::vector<std::uint16_t>& offered,
                         const KdfPolicy& policy, KdfSelection& selection) {
    selection = KdfSelection{};
    selection.offered = offered;

    if (offered.empty()) {
        return Status::failure(Error::KdfBidMismatch, "AT_KDF proposal list is empty");
    }
    if (has_duplicate(offered)) {
        return Status::failure(Error::DuplicateKdf, "duplicate KDF values in proposal list");
    }
    for (std::uint16_t kdf : offered) {
        if (!kdf_is_supported(kdf, policy.supported_kdfs)) {
            return Status::failure(Error::UnsupportedKdf, "KDF is not supported by this gateway");
        }
    }

    const bool exact = offered == policy.canonical_bid;
    if (policy.enforce_exact_order && !exact) {
        if (offered.size() < policy.canonical_bid.size() &&
            is_ordered_subsequence(offered, policy.canonical_bid)) {
            return Status::failure(Error::KdfDowngrade,
                                   "AT_KDF proposal was shortened to induce downgrade");
        }
        return Status::failure(Error::KdfBidMismatch,
                               "AT_KDF proposal was reordered, added, or altered");
    }

    if (policy.selection_mode == KdfSelectionMode::HighestNumericVersion) {
        selection.selected = *std::max_element(offered.begin(), offered.end());
    } else {
        selection.selected = offered.front();
    }

    if (policy.required_selected_kdf != 0 &&
        selection.selected != policy.required_selected_kdf) {
        return Status::failure(Error::KdfDowngrade,
                               "selected KDF is below the policy-required version");
    }
    return Status::success();
}

Status validate_challenge_binding(const ParsedFrame& frame, const KdfPolicy& policy,
                                  Bytes& network_name, KdfSelection& selection) {
    const Attribute* kdf_input = frame.kdf_input();
    if (kdf_input == nullptr) {
        return Status::failure(Error::MissingAttribute, "AT_KDF_INPUT is required");
    }
    Status input_status = parse_kdf_input(ByteView{kdf_input->value}, network_name);
    if (!input_status.ok()) {
        return input_status;
    }
    Status network_status = verify_network_name(ByteView{network_name},
                                                policy.expected_network_name);
    if (!network_status.ok()) {
        return network_status;
    }

    std::vector<std::uint16_t> offered;
    Status kdf_status = parse_kdf_attributes(frame, offered);
    if (!kdf_status.ok()) {
        return kdf_status;
    }
    return evaluate_kdf_bid(offered, policy, selection);
}

}  // namespace eapaka
