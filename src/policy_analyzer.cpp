#include "audit_guard_internal.h"

#include <algorithm>

namespace audit_guard {

namespace {

bool mask_has_syscall(const Rule& rule, uint32_t syscall) noexcept {
  if (syscall >= AUDIT_BITMAP_BITS) {
    return false;
  }
  uint32_t word = syscall / 32U;
  uint32_t bit = syscall % 32U;
  return (rule.mask[word] & (1U << bit)) != 0U;
}

// 单字段条件对具体事件属性求值
bool condition_matches(const FieldCondition& cond, uint32_t arch,
                       uint32_t uid) {
  switch (cond.field) {
  case AUDIT_ARCH:
    if (cond.op != AUDIT_EQUAL && cond.op != AUDIT_NOT_EQUAL) {
      return false;
    }
    return cond.op == AUDIT_EQUAL ? cond.value == arch
                                  : cond.value != arch;
  case AUDIT_UID:
  case AUDIT_EUID:
    switch (cond.op) {
    case AUDIT_EQUAL:
      return uid == cond.value;
    case AUDIT_NOT_EQUAL:
      return uid != cond.value;
    case AUDIT_GREATER_THAN:
      return uid > cond.value;
    case AUDIT_LESS_THAN:
      return uid < cond.value;
    case AUDIT_GREATER_THAN_OR_EQUAL:
      return uid >= cond.value;
    case AUDIT_LESS_THAN_OR_EQUAL:
      return uid <= cond.value;
    default:
      return false;
    }
  default:
    // 与 (arch, syscall, uid) 三元组无关的附加约束：无法证明命中，
    // 视为不收窄匹配域（由其它专项检查覆盖其语义）。
    return true;
  }
}

// 一条 EXIT 规则是否会作用于给定事件（arch/syscall/uid）
bool exit_rule_matches(const Rule& rule, uint32_t arch, uint32_t syscall,
                       uint32_t uid) {
  if (rule.flags != AUDIT_FILTER_EXIT) {
    return false;
  }
  if (!mask_has_syscall(rule, syscall)) {
    return false;
  }
  for (const FieldCondition& cond : rule.fields) {
    if (!condition_matches(cond, arch, uid)) {
      return false;
    }
  }
  return true;
}

bool exclude_matches_event(const Rule& rule, uint32_t event_type) {
  if (rule.flags != AUDIT_FILTER_EXCLUDE) {
    return false;
  }
  for (const FieldCondition& cond : rule.fields) {
    if (cond.field != AUDIT_MSGTYPE) {
      continue;
    }
    if (cond.op == AUDIT_EQUAL && cond.value == event_type) {
      return true;
    }
    if ((cond.op == AUDIT_BIT_MASK || cond.op == AUDIT_BIT_TEST) &&
        (cond.value & event_type) != 0U) {
      return true;
    }
  }
  return false;
}

bool rule_exempts_root(const Rule& rule) {
  if (rule.action != AUDIT_NEVER) {
    return false;
  }
  if (rule.flags != AUDIT_FILTER_EXIT &&
      rule.flags != AUDIT_FILTER_TASK) {
    return false;
  }
  for (const FieldCondition& cond : rule.fields) {
    if ((cond.field == AUDIT_UID || cond.field == AUDIT_EUID) &&
        cond.op == AUDIT_EQUAL && cond.value == 0U) {
      return true;
    }
  }
  return false;
}

bool path_covered(const std::vector<Rule>& rules,
                  const std::string& required_path) {
  for (const Rule& rule : rules) {
    if (rule.flags != AUDIT_FILTER_EXIT ||
        rule.action != AUDIT_ALWAYS) {
      continue;
    }
    for (const FieldCondition& cond : rule.fields) {
      if (cond.field != AUDIT_DIR && cond.field != AUDIT_WATCH &&
          cond.field != AUDIT_EXE) {
        continue;
      }
      std::string watched = cond.text;
      if (!watched.empty() && watched.back() == '\0') {
        watched.pop_back();
      }
      if (watched == required_path ||
          (watched.size() < required_path.size() &&
           required_path.compare(0, watched.size(), watched) == 0 &&
           required_path[watched.size()] == '/')) {
        return true;
      }
    }
  }
  return false;
}

} // namespace

void run_policy_analysis(const std::vector<Rule>& rules,
                         const Baseline& baseline,
                         std::vector<Violation>& violations) {
  // (a) EXCLUDE 表优先于 EXIT 过滤事件类型：屏蔽强制保留事件即违规
  for (std::size_t r = 0; r < rules.size(); ++r) {
    const Rule& rule = rules[r];
    for (uint32_t event_type : baseline.mandatory_event_types) {
      if (exclude_matches_event(rule, event_type)) {
        violations.push_back(
            Violation{ViolationCode::MANDATORY_EVENT_EXCLUDED, r,
                      "EXCLUDE rule drops mandatory event type " +
                          std::to_string(event_type)});
      }
    }
  }

  // 禁止 NEVER 规则豁免 uid==0 特权主体
  if (baseline.forbid_root_exemption) {
    for (std::size_t r = 0; r < rules.size(); ++r) {
      if (rule_exempts_root(rules[r])) {
        violations.push_back(
            Violation{ViolationCode::ROOT_EXEMPTION_FORBIDDEN, r,
                      "NEVER rule exempts privileged uid==0 subject"});
      }
    }
  }

  // (b)/(c) 同过滤表内首条匹配生效：按规则顺序模拟每个强制目标
  for (const Baseline::SyscallTarget& target :
       baseline.mandatory_syscalls) {
    bool shadowed = false;
    for (std::size_t r = 0; r < rules.size(); ++r) {
      const Rule& rule = rules[r];
      if (!exit_rule_matches(rule, target.arch, target.syscall, 0U)) {
        continue;
      }
      if (rule.action == AUDIT_NEVER) {
        violations.push_back(
            Violation{ViolationCode::NEVER_RULE_SHADOWS_ALWAYS, r,
                      "first-match NEVER at rule " + std::to_string(r) +
                          " short-circuits mandatory audit for arch=" +
                          std::to_string(target.arch) + " syscall=" +
                          std::to_string(target.syscall)});
        shadowed = true;
        break;
      }
      if (rule.action == AUDIT_ALWAYS) {
        break; // 首条 ALWAYS 生效，目标已覆盖
      }
    }
    if (!shadowed) {
      bool covered = false;
      for (const Rule& rule : rules) {
        if (rule.action == AUDIT_ALWAYS &&
            exit_rule_matches(rule, target.arch, target.syscall, 0U)) {
          covered = true;
          break;
        }
      }
      if (!covered) {
        violations.push_back(
            Violation{ViolationCode::BASELINE_SYSCALL_UNCOVERED, 0,
                      "no effective AUDIT_ALWAYS covers arch=" +
                          std::to_string(target.arch) + " syscall=" +
                          std::to_string(target.syscall)});
      }
    }
  }

  // 特权路径覆盖盲区
  for (const std::string& required_path : baseline.mandatory_paths) {
    if (!path_covered(rules, required_path)) {
      violations.push_back(
          Violation{ViolationCode::BASELINE_SYSCALL_UNCOVERED, 0,
                    "mandatory privileged path '" + required_path +
                        "' is not covered by any AUDIT_ALWAYS path rule"});
    }
  }
}

} // namespace audit_guard
