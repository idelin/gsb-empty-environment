#pragma once

#include "eap_aka_prime/common.hpp"
#include "eap_aka_prime/frame.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace eapaka {

enum class KdfSelectionMode {
    HighestNumericVersion,
    FirstOrderedPreference,
};

struct KdfPolicy {
    std::string expected_network_name = "WLAN";
    std::vector<std::uint16_t> canonical_bid = {1, 2};
    std::vector<std::uint16_t> supported_kdfs = {1, 2};
    std::uint16_t required_selected_kdf = 2;
    KdfSelectionMode selection_mode = KdfSelectionMode::HighestNumericVersion;
    bool enforce_exact_order = true;
};

struct KdfSelection {
    std::vector<std::uint16_t> offered;
    std::uint16_t selected = 0;
};

Status verify_network_name(ByteView received_name, const std::string& expected_name);

Status evaluate_kdf_bid(const std::vector<std::uint16_t>& offered,
                       const KdfPolicy& policy, KdfSelection& selection);

Status validate_challenge_binding(const ParsedFrame& frame, const KdfPolicy& policy,
                                  Bytes& network_name, KdfSelection& selection);

bool kdf_is_supported(std::uint16_t kdf, const std::vector<std::uint16_t>& supported);

}  // namespace eapaka
