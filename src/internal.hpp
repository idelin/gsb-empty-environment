#ifndef EBPF_VERIFY_INTERNAL_HPP
#define EBPF_VERIFY_INTERNAL_HPP

#include "ebpf_verify/verifier.hpp"

namespace ebpf_verify {

ValidationResult validate_map_impl(const MapDefinition& map,
                                   const ValidationConfig& config,
                                   bool program_requests_write);

ValidationResult validate_layout_impl(const MapDefinition& map,
                                      const ValueLayout& layout,
                                      const ValidationConfig& config);

ValidationResult validate_access_impl(const MapDefinition& map,
                                      const ValueLayout& layout,
                                      const MapAccessIntent& access);

ValidationResult validate_tail_calls_impl(
    const std::vector<MapDefinition>& maps,
    const std::vector<ProgramInfo>& programs,
    const std::vector<TailCallEdge>& edges);

}  // namespace ebpf_verify

#endif  // EBPF_VERIFY_INTERNAL_HPP
