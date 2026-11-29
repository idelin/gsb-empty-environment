#ifndef AUDIT_GUARD_INTERNAL_H
#define AUDIT_GUARD_INTERNAL_H

#include "audit_guard/audit_guard.h"

namespace audit_guard {

// 语义合规阶段：运算符、过滤表兼容性、重复/冲突、架构强制。
void run_semantic_checks(const std::vector<Rule>& rules,
                         std::vector<Violation>& violations);

// 基线旁路阶段：EXCLUDE 屏蔽、NEVER 遮蔽、覆盖盲区、root 豁免。
void run_policy_analysis(const std::vector<Rule>& rules,
                         const Baseline& baseline,
                         std::vector<Violation>& violations);

} // namespace audit_guard

#endif // AUDIT_GUARD_INTERNAL_H
