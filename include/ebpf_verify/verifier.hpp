#ifndef EBPF_VERIFY_VERIFIER_HPP
#define EBPF_VERIFY_VERIFIER_HPP

#include <vector>

#include "ebpf_verify/result.hpp"
#include "ebpf_verify/types.hpp"

namespace ebpf_verify {

// Pure, allocation-free-on-success helpers used by the validators. They are
// exposed so control planes can reuse the exact kernel-style overflow rules.
bool mul_overflow_u64(std::uint64_t lhs, std::uint64_t rhs,
                      std::uint64_t& product) noexcept;
bool add_overflow_u64(std::uint64_t lhs, std::uint64_t rhs,
                      std::uint64_t& sum) noexcept;
bool is_power_of_two_u64(std::uint64_t value) noexcept;
bool ranges_overlap(std::uint64_t begin_a, std::uint64_t end_a,
                    std::uint64_t begin_b, std::uint64_t end_b) noexcept;

// Embeddable, zero-dependency verifier. All entry points are deterministic and
// never throw on malformed input: failures are reported through ValidationResult.
class Verifier {
public:
    explicit Verifier(ValidationConfig config = ValidationConfig{});

    // map_create() style parameter validation for a single map.
    // `program_requests_write` mirrors a BPF program write (update/delete)
    // intent and is checked against BPF_F_RDONLY_PROG.
    ValidationResult validate_map(const MapDefinition& map,
                                  bool program_requests_write = false) const;

    // Value structure layout validation, including special kernel fields.
    ValidationResult validate_layout(const MapDefinition& map,
                                     const ValueLayout& layout) const;

    // Single program access interval [offset, offset + size) validation.
    ValidationResult validate_access(const MapDefinition& map,
                                     const ValueLayout& layout,
                                     const MapAccessIntent& access) const;

    // Batch variant of validate_access for every instruction descriptor.
    ValidationResult validate_accesses(
        const MapDefinition& map, const ValueLayout& layout,
        const std::vector<MapAccessIntent>& accesses) const;

    // PROG_ARRAY tenant isolation, privilege and static tail-call graph checks.
    ValidationResult validate_tail_calls(
        const std::vector<MapDefinition>& maps,
        const std::vector<ProgramInfo>& programs,
        const std::vector<TailCallEdge>& edges) const;

    // One-shot whole-policy validation used before maps/programs are committed.
    ValidationResult validate_all(
        const std::vector<MapDefinition>& maps,
        const std::vector<ValueLayout>& layouts,
        const std::vector<MapAccessIntent>& accesses,
        const std::vector<ProgramInfo>& programs,
        const std::vector<TailCallEdge>& edges) const;

    [[nodiscard]] const ValidationConfig& config() const noexcept {
        return config_;
    }

private:
    ValidationConfig config_;
};

}  // namespace ebpf_verify

#endif  // EBPF_VERIFY_VERIFIER_HPP
