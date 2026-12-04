#pragma once

#include "gsb/java_serialization.hpp"
#include "model.hpp"

#include <vector>

namespace gsb::jser::detail {

std::vector<Finding> detect_class_security(const StreamModel& model, const AuditConfig& config);
std::vector<Finding> detect_handle_integrity(const StreamModel& model, const AuditConfig& config);
std::vector<Finding> detect_resource_amplification(const StreamModel& model,
                                                    const AuditConfig& config);
std::vector<Finding> detect_reset_smuggling(const StreamModel& model, const AuditConfig& config);

DagMetrics analyze_dag(const StreamModel& model, const AuditConfig& config);

std::vector<Finding> run_detectors_parallel(const StreamModel& model, const AuditConfig& config);

} // namespace gsb::jser::detail
