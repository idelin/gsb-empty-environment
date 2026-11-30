#ifndef NFTV_NFTV_H
#define NFTV_NFTV_H

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace nftv {

enum class ErrorCode : std::uint16_t {
    none = 0,
    truncated_netlink_header,
    invalid_netlink_length,
    netlink_length_overflow,
    missing_nfgenmsg,
    truncated_attribute,
    invalid_attribute_length,
    attribute_length_overflow,
    nesting_too_deep,
    too_many_messages,
    too_many_attributes,
    too_many_expressions,
    missing_attribute,
    duplicate_attribute,
    invalid_attribute_value,
    invalid_string,
    unsupported_expression,
    unsupported_meta_key,
    unsupported_register,
    register_out_of_bounds,
    uninitialized_register_read,
    verdict_as_data,
    data_as_verdict,
    payload_out_of_bounds,
    unverified_transport_offset,
    bitwise_length_mismatch,
    invalid_verdict,
    unauthorized_table,
    unauthorized_chain,
    unauthorized_set,
    chain_loop,
    missing_rule_context,
    budget_exceeded,
    internal_error
};

const char* error_code_name(ErrorCode code) noexcept;

struct Error {
    ErrorCode code{ErrorCode::none};
    std::size_t offset{0};
    std::string chain;
    std::string detail;
};

struct Limits {
    std::size_t max_messages{4096};
    std::size_t max_attributes{65536};
    std::size_t max_expressions{65536};
    std::size_t max_nesting{16};
    std::size_t max_rules{16384};
    std::size_t max_payload_length{64};
};

struct SetPolicy {
    std::uint16_t key_len{4};
    std::uint16_t data_len{4};
    bool verdict_result{false};
};

struct Policy {
    std::set<std::string> allowed_tables;
    std::set<std::string> allowed_chains;
    std::set<std::string> allowed_sets;

    std::map<std::string, std::set<std::string>> allowed_jumps;
    std::map<std::string, SetPolicy> sets;

    bool allow_cross_table_jumps{false};
    bool require_transport_protocol{true};
    bool forbid_chain_cycles{true};
    bool require_declared_jump_targets{false};

    std::uint32_t link_header_limit{128};
    std::uint32_t network_header_limit{60};
    std::uint32_t transport_header_limit{60};

    Limits limits;
};

struct Statistics {
    std::size_t messages{0};
    std::size_t nft_messages{0};
    std::size_t rules{0};
    std::size_t attributes{0};
    std::size_t expressions{0};
    std::size_t jump_edges{0};
};

struct ValidationResult {
    std::vector<Error> errors;
    Statistics statistics;

    [[nodiscard]] bool ok() const noexcept { return errors.empty(); }
    explicit operator bool() const noexcept { return ok(); }
};

ValidationResult validate(const std::uint8_t* data, std::size_t size,
                          const Policy& policy = Policy{});

ValidationResult validate(const std::vector<std::uint8_t>& data,
                          const Policy& policy = Policy{});

}

#endif
