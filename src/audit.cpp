#include "cgbpf/audit.hpp"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <unordered_map>

namespace cgbpf {
namespace {

constexpr std::size_t attach_index(AttachType type) noexcept {
  return static_cast<std::size_t>(
      static_cast<std::underlying_type_t<AttachType>>(type));
}

constexpr AttachType attach_at(std::size_t index) noexcept {
  return static_cast<AttachType>(index);
}

bool flag_has_unknown_bits(std::uint32_t flags) noexcept {
  return (flags & ~(BPF_F_ALLOW_OVERRIDE | BPF_F_ALLOW_MULTI)) != 0U;
}

bool flag_has_both_modes(std::uint32_t flags) noexcept {
  return (flags & BPF_F_ALLOW_OVERRIDE) != 0U &&
         (flags & BPF_F_ALLOW_MULTI) != 0U;
}

void add_finding(AuditResult& result, AuditCode code, std::uint32_t node_id,
                 AttachType type, std::uint32_t prog_id,
                 const std::string& detail) {
  AuditFinding finding;
  finding.code = code;
  finding.cgroup_id = node_id;
  finding.attach_type = type;
  finding.prog_id = prog_id;
  finding.detail = detail;
  result.findings.push_back(std::move(finding));
}

// Parses "a.b.c.d/prefix" into a host-order IPv4 address and prefix length.
bool parse_cidr(const std::string& text, std::uint32_t& address,
                std::uint8_t& prefix, std::string& error) {
  std::uint32_t octets[4] = {0U, 0U, 0U, 0U};
  std::size_t cursor = 0U;
  for (std::size_t octet_index = 0U; octet_index < 4U; ++octet_index) {
    if (cursor >= text.size() ||
        !std::isdigit(static_cast<unsigned char>(text[cursor]))) {
      error = "expected IPv4 octet in '" + text + "'";
      return false;
    }
    std::uint32_t value = 0U;
    std::size_t digits = 0U;
    while (cursor < text.size() &&
           std::isdigit(static_cast<unsigned char>(text[cursor]))) {
      value = value * 10U +
              static_cast<std::uint32_t>(text[cursor] - '0');
      ++digits;
      ++cursor;
      if (digits > 3U || value > 255U) {
        error = "IPv4 octet out of range in '" + text + "'";
        return false;
      }
    }
    octets[octet_index] = value;
    if (octet_index < 3U) {
      if (cursor >= text.size() || text[cursor] != '.') {
        error = "expected '.' separator in '" + text + "'";
        return false;
      }
      ++cursor;
    }
  }
  if (cursor >= text.size() || text[cursor] != '/') {
    error = "expected '/prefix' suffix in '" + text + "'";
    return false;
  }
  ++cursor;
  if (cursor >= text.size() ||
      !std::isdigit(static_cast<unsigned char>(text[cursor]))) {
    error = "missing prefix length in '" + text + "'";
    return false;
  }
  std::uint32_t parsed_prefix = 0U;
  while (cursor < text.size() &&
         std::isdigit(static_cast<unsigned char>(text[cursor]))) {
    parsed_prefix = parsed_prefix * 10U +
                    static_cast<std::uint32_t>(text[cursor] - '0');
    ++cursor;
    if (parsed_prefix > 32U) {
      error = "CIDR prefix exceeds 32 in '" + text + "'";
      return false;
    }
  }
  if (cursor != text.size()) {
    error = "trailing garbage after CIDR '" + text + "'";
    return false;
  }
  address = (octets[0] << 24) | (octets[1] << 16) | (octets[2] << 8) |
            octets[3];
  prefix = static_cast<std::uint8_t>(parsed_prefix);
  return true;
}

bool cidr_contains(std::uint32_t network, std::uint8_t prefix,
                   std::uint32_t target) noexcept {
  if (prefix == 0U) {
    return true;
  }
  const std::uint32_t shift = 32U - static_cast<std::uint32_t>(prefix);
  return ((network ^ target) >> shift) == 0U;
}

std::string device_descriptor(const SensitiveDevice& device) {
  std::ostringstream stream;
  stream << (device.type == DeviceType::BLOCK ? "block" : "char")
         << " major=" << device.major << " minor=" << device.minor;
  return stream.str();
}

bool device_numbers_match(std::int32_t rule_value,
                          std::int32_t requested) noexcept {
  return rule_value == kAnyDeviceNumber || rule_value == requested;
}

bool device_rule_matches(const DeviceRule& rule,
                         const SensitiveDevice& device,
                         std::uint32_t access) noexcept {
  return rule.type == device.type &&
         device_numbers_match(rule.major, device.major) &&
         device_numbers_match(rule.minor, device.minor) &&
         (rule.access_mask & access) != 0U;
}

bool device_prog_allows(const DeviceProgramRules& program,
                        const SensitiveDevice& device,
                        std::uint32_t access) noexcept {
  for (const DeviceRule& rule : program.rules) {
    if (device_rule_matches(rule, device, access)) {
      return rule.allow;
    }
  }
  return program.default_allow;
}

struct ParsedNetRule {
  std::uint32_t address = 0U;
  std::uint8_t prefix = 0U;
  std::int32_t port = kAnyPort;
  bool allow = false;
};

struct ParsedNetProgram {
  std::uint32_t prog_id = 0U;
  std::vector<ParsedNetRule> rules;
  bool default_allow = false;
};

bool net_rule_matches(const ParsedNetRule& rule, std::uint32_t address,
                      std::int32_t port) noexcept {
  return cidr_contains(rule.address, rule.prefix, address) &&
         (rule.port == kAnyPort || rule.port == port);
}

bool net_prog_allows(const ParsedNetProgram& program,
                     std::uint32_t address, std::int32_t port) noexcept {
  for (const ParsedNetRule& rule : program.rules) {
    if (net_rule_matches(rule, address, port)) {
      return rule.allow;
    }
  }
  return program.default_allow;
}

}  // namespace

struct Auditor::Topology {
  std::unordered_map<std::uint32_t, std::size_t> index_by_id;
  std::vector<std::vector<std::size_t>> children;
  std::vector<std::uint32_t> depth;
  std::vector<std::size_t> bfs_order;
  std::size_t root_index = 0U;
  bool single_root = false;
  bool acyclic = false;
};

AuditResult Auditor::audit(const std::vector<CgroupNode>& nodes,
                           const AuditConfig& config) const {
  AuditResult result;
  result.effective.resize(nodes.size());
  result.effective_node_ids.resize(nodes.size());
  for (std::size_t i = 0U; i < nodes.size(); ++i) {
    result.effective_node_ids[i] = nodes[i].cgroup_id;
  }

  if (nodes.empty()) {
    add_finding(result, AuditCode::EMPTY_TREE, 0U, AttachType::DEVICE, 0U,
                "cgroup tree contains no nodes");
    return result;
  }

  Topology topo;
  topo.children.resize(nodes.size());
  topo.depth.assign(nodes.size(), 0U);

  // Phase 1a: duplicate identifiers and id -> position index.
  for (std::size_t i = 0U; i < nodes.size(); ++i) {
    const auto inserted = topo.index_by_id.emplace(nodes[i].cgroup_id, i);
    if (!inserted.second) {
      add_finding(result, AuditCode::DUPLICATE_CGROUP_ID,
                  nodes[i].cgroup_id, AttachType::DEVICE, 0U,
                  "duplicate cgroup_id " +
                      std::to_string(nodes[i].cgroup_id));
    }
  }

  // Phase 1b: root/parent resolution, orphans and multiple roots.
  std::size_t root_count = 0U;
  for (std::size_t i = 0U; i < nodes.size(); ++i) {
    const CgroupNode& node = nodes[i];
    if (node.parent_id == node.cgroup_id) {
      topo.root_index = i;
      ++root_count;
      continue;
    }
    const auto parent = topo.index_by_id.find(node.parent_id);
    if (parent == topo.index_by_id.end()) {
      add_finding(result, AuditCode::ORPHAN_NODE, node.cgroup_id,
                  AttachType::DEVICE, 0U,
                  "node " + std::to_string(node.cgroup_id) +
                      " references unknown parent " +
                      std::to_string(node.parent_id));
    } else {
      topo.children[parent->second].push_back(i);
    }
  }
  if (root_count == 0U) {
    add_finding(result, AuditCode::MULTIPLE_ROOTS, 0U, AttachType::DEVICE,
                0U, "tree has no root node (parent_id == cgroup_id)");
  } else if (root_count > 1U) {
    add_finding(result, AuditCode::MULTIPLE_ROOTS, 0U, AttachType::DEVICE,
                0U,
                "tree has " + std::to_string(root_count) + " root nodes");
  }
  topo.single_root = root_count == 1U;

  // Phase 1c: tri-color iterative DFS cycle detection from the root.
  if (topo.single_root) {
    enum class Color : std::uint8_t { WHITE = 0, GRAY = 1, BLACK = 2 };
    std::vector<Color> color(nodes.size(), Color::WHITE);
    std::vector<std::pair<std::size_t, std::size_t>> stack;
    stack.emplace_back(topo.root_index, 0U);
    color[topo.root_index] = Color::GRAY;
    while (!stack.empty()) {
      const std::size_t current = stack.back().first;
      std::size_t& cursor = stack.back().second;
      if (cursor < topo.children[current].size()) {
        const std::size_t child = topo.children[current][cursor];
        ++cursor;
        if (color[child] == Color::GRAY) {
          add_finding(result, AuditCode::CYCLE_DETECTED,
                      nodes[child].cgroup_id, AttachType::DEVICE, 0U,
                      "back edge to " +
                          std::to_string(nodes[child].cgroup_id) +
                          " forms a cycle");
        } else if (color[child] == Color::WHITE) {
          color[child] = Color::GRAY;
          stack.emplace_back(child, 0U);
        }
      } else {
        color[current] = Color::BLACK;
        stack.pop_back();
      }
    }
    bool all_reachable = true;
    for (std::size_t i = 0U; i < nodes.size(); ++i) {
      if (color[i] != Color::BLACK) {
        all_reachable = false;
        add_finding(result, AuditCode::CYCLE_DETECTED, nodes[i].cgroup_id,
                    AttachType::DEVICE, 0U,
                    "node " + std::to_string(nodes[i].cgroup_id) +
                        " is unreachable from the root (cycle)");
        break;
      }
    }
    topo.acyclic = all_reachable;
  }

  // Phase 1d: BFS depth/order and the configurable depth ceiling.
  bool depth_ok = true;
  if (topo.single_root && topo.acyclic) {
    std::vector<std::size_t> queue;
    queue.reserve(nodes.size());
    queue.push_back(topo.root_index);
    for (std::size_t head = 0U; head < queue.size(); ++head) {
      const std::size_t current = queue[head];
      topo.bfs_order.push_back(current);
      if (topo.depth[current] > config.max_depth) {
        depth_ok = false;
        add_finding(result, AuditCode::TREE_DEPTH_EXCEEDED,
                    nodes[current].cgroup_id, AttachType::DEVICE, 0U,
                    "depth " + std::to_string(topo.depth[current]) +
                        " exceeds limit " + std::to_string(config.max_depth));
      }
      for (const std::size_t child : topo.children[current]) {
        topo.depth[child] = topo.depth[current] + 1U;
        queue.push_back(child);
      }
    }
  }

  const bool topology_ok =
      topo.single_root && topo.acyclic && depth_ok &&
      std::none_of(result.findings.begin(), result.findings.end(),
                   [](const AuditFinding& finding) {
                     return finding.code == AuditCode::DUPLICATE_CGROUP_ID ||
                            finding.code == AuditCode::ORPHAN_NODE;
                   });

  // An attachment only participates in kernel inheritance when its flag
  // word itself is legal.
  std::vector<std::array<bool, kAttachTypeCount>> valid_attachment(
      nodes.size());

  // Phase 2a: static attach_flags validation for every mount point.
  for (std::size_t i = 0U; i < nodes.size(); ++i) {
    for (std::size_t type_index = 0U; type_index < kAttachTypeCount;
         ++type_index) {
      const AttachType type = attach_at(type_index);
      const MountPoint& mount = nodes[i].mount_points[type_index];
      if (mount.programs.empty()) {
        valid_attachment[i][type_index] = false;
        continue;
      }
      bool flags_valid = true;
      if (flag_has_unknown_bits(mount.attach_flags) ||
          flag_has_both_modes(mount.attach_flags)) {
        flags_valid = false;
        std::ostringstream detail;
        detail << "illegal attach_flags=0x" << std::hex
               << mount.attach_flags << std::dec
               << " (unknown bits or OVERRIDE|MULTI set together)";
        add_finding(result, AuditCode::INVALID_FLAG_COMBINATION,
                    nodes[i].cgroup_id, type, 0U, detail.str());
      }

      // BPF_F_ALLOW_NONE rejects any multi-program local attachment.
      if (mount.attach_flags == BPF_F_ALLOW_NONE &&
          mount.programs.size() > 1U) {
        flags_valid = false;
        add_finding(result, AuditCode::NONE_MODE_MULTIPLE_PROGS,
                    nodes[i].cgroup_id, type, 0U,
                    "BPF_F_ALLOW_NONE permits one program but mount point has " +
                        std::to_string(mount.programs.size()));
      }

      // The same prog_id may not be attached twice on one node/type.
      for (std::size_t a = 0U; a < mount.programs.size(); ++a) {
        for (std::size_t b = a + 1U; b < mount.programs.size(); ++b) {
          if (mount.programs[a].prog_id == mount.programs[b].prog_id) {
            flags_valid = false;
            add_finding(result, AuditCode::DUPLICATE_PROG_ID,
                        nodes[i].cgroup_id, type,
                        mount.programs[a].prog_id,
                        "program " +
                            std::to_string(mount.programs[a].prog_id) +
                            " attached more than once on the same node");
          }
        }
      }
      valid_attachment[i][type_index] = flags_valid;
    }
  }

  // Phase 2b: ancestor/descendant flag compatibility, mirroring the checks
  // the kernel performs in cgroup_bpf_inherit()/cgroup_bpf_attach().
  if (topology_ok) {
    for (const std::size_t current_index : topo.bfs_order) {
      for (std::size_t type_index = 0U; type_index < kAttachTypeCount;
           ++type_index) {
        const AttachType type = attach_at(type_index);
        if (!valid_attachment[current_index][type_index]) {
          continue;
        }
        const std::uint32_t descendant_flags =
            nodes[current_index].mount_points[type_index].attach_flags;

        std::int64_t ancestor_index =
            (nodes[current_index].parent_id ==
             nodes[current_index].cgroup_id)
                ? -1
                : static_cast<std::int64_t>(
                      topo.index_by_id.at(nodes[current_index].parent_id));
        while (ancestor_index >= 0 &&
               static_cast<std::size_t>(ancestor_index) != current_index) {
          const std::size_t ancestor =
              static_cast<std::size_t>(ancestor_index);
          if (valid_attachment[ancestor][type_index]) {
            const std::uint32_t ancestor_flags =
                nodes[ancestor].mount_points[type_index].attach_flags;
            if (ancestor_flags == BPF_F_ALLOW_NONE) {
              add_finding(result, AuditCode::ANCESTOR_NONE_CONFLICT,
                          nodes[current_index].cgroup_id, type, 0U,
                          "descendant attachment blocked by ancestor node " +
                              std::to_string(nodes[ancestor].cgroup_id) +
                              " using BPF_F_ALLOW_NONE");
              break;
            }
            if (ancestor_flags == BPF_F_ALLOW_MULTI &&
                descendant_flags != BPF_F_ALLOW_MULTI) {
              add_finding(result, AuditCode::INCOMPATIBLE_DESCENDANT_FLAG,
                          nodes[current_index].cgroup_id, type, 0U,
                          "ancestor node " +
                              std::to_string(nodes[ancestor].cgroup_id) +
                              " uses MULTI; descendant must not downgrade to "
                              "OVERRIDE or NONE");
              break;
            }
            if (ancestor_flags == BPF_F_ALLOW_OVERRIDE &&
                descendant_flags == BPF_F_ALLOW_MULTI) {
              add_finding(result, AuditCode::INCOMPATIBLE_DESCENDANT_FLAG,
                          nodes[current_index].cgroup_id, type, 0U,
                          "ancestor node " +
                              std::to_string(nodes[ancestor].cgroup_id) +
                              " uses OVERRIDE; MULTI cannot be introduced below "
                              "it");
              break;
            }
          }
          const CgroupNode& ancestor_node = nodes[ancestor];
          if (ancestor_node.parent_id == ancestor_node.cgroup_id) {
            break;
          }
          ancestor_index = static_cast<std::int64_t>(
              topo.index_by_id.at(ancestor_node.parent_id));
        }
      }
    }
  }

  // Phase 3: compute_effective_progs() semantics. Only run for sound
  // topologies so the reported sequences remain a faithful kernel model.
  if (topology_ok) {
    // Program summary lookup tables.
    std::unordered_map<std::uint32_t, const DeviceProgramRules*> device_lookup;
    std::unordered_map<std::uint32_t, ParsedNetProgram> net_lookup;
    for (const DeviceProgramRules& program : config.device_programs) {
      device_lookup.emplace(program.prog_id, &program);
    }
    bool net_rules_valid = true;
    for (const NetProgramRules& program : config.net_programs) {
      ParsedNetProgram parsed;
      parsed.prog_id = program.prog_id;
      parsed.default_allow = program.default_allow;
      parsed.rules.reserve(program.rules.size());
      for (const NetRule& rule : program.rules) {
        ParsedNetRule parsed_rule;
        parsed_rule.port = rule.port;
        parsed_rule.allow = rule.allow;
        std::string error;
        if (!parse_cidr(rule.cidr, parsed_rule.address, parsed_rule.prefix,
                        error)) {
          net_rules_valid = false;
          add_finding(result, AuditCode::INVALID_RULE_FORMAT, 0U,
                      AttachType::INET_INGRESS, program.prog_id, error);
          continue;
        }
        parsed.rules.push_back(parsed_rule);
      }
      net_lookup.emplace(program.prog_id, std::move(parsed));
    }
    struct ParsedDestination {
      std::uint32_t address = 0U;
      std::int32_t port = kAnyPort;
      std::string text;
    };
    std::vector<ParsedDestination> valid_destinations;
    for (const SensitiveDestination& destination :
         config.sensitive_destinations) {
      std::uint32_t address = 0U;
      std::uint8_t prefix = 0U;
      std::string error;
      if (!parse_cidr(destination.cidr, address, prefix, error)) {
        net_rules_valid = false;
        add_finding(result, AuditCode::INVALID_RULE_FORMAT, 0U,
                    AttachType::INET_INGRESS, 0U, error);
        continue;
      }
      valid_destinations.push_back(
          ParsedDestination{address, destination.port, destination.cidr});
    }

    // Mark true tree leaves (nodes without children).
    std::vector<bool> is_leaf(nodes.size(), false);
    for (const std::size_t index : topo.bfs_order) {
      is_leaf[index] = topo.children[index].empty();
    }

    for (const std::size_t current_index : topo.bfs_order) {
      const CgroupNode& node = nodes[current_index];
      const std::size_t parent_index =
          (node.parent_id == node.cgroup_id)
              ? current_index
              : topo.index_by_id.at(node.parent_id);

      for (std::size_t type_index = 0U; type_index < kAttachTypeCount;
           ++type_index) {
        const AttachType type = attach_at(type_index);
        auto& current_effective = result.effective[current_index][type_index];
        const auto& parent_effective =
            result.effective[parent_index][type_index];
        const MountPoint& mount = node.mount_points[type_index];

        if (!valid_attachment[current_index][type_index]) {
          current_effective = parent_effective;
        } else if (mount.attach_flags == BPF_F_ALLOW_MULTI) {
          current_effective = parent_effective;
          for (const AttachedProg& prog : mount.programs) {
            current_effective.push_back(prog.prog_id);
          }
        } else if (mount.attach_flags == BPF_F_ALLOW_OVERRIDE ||
                   mount.attach_flags == BPF_F_ALLOW_NONE) {
          // OVERRIDE/NONE replace every ancestor program for this type.
          for (const AttachedProg& prog : mount.programs) {
            current_effective.push_back(prog.prog_id);
          }
        } else {
          current_effective = parent_effective;
        }

        if (current_effective.size() > BPF_CGROUP_MAX_PROGS) {
          add_finding(result, AuditCode::EFFECTIVE_PROG_LIMIT_EXCEEDED,
                      node.cgroup_id, type, 0U,
                      "effective chain length " +
                          std::to_string(current_effective.size()) +
                          " exceeds BPF_CGROUP_MAX_PROGS (" +
                          std::to_string(BPF_CGROUP_MAX_PROGS) + ")");
        }
      }

      // Phase 4: leaf-only AND-semantics closure audits.
      if (!is_leaf[current_index] || node.privileged) {
        continue;
      }

      // 4a: mandatory host programs must survive in every effective chain.
      for (const std::uint32_t mandatory_id : config.mandatory_prog_ids) {
        bool remains_effective = false;
        for (std::size_t type_index = 0U; type_index < kAttachTypeCount;
             ++type_index) {
          const auto& chain = result.effective[current_index][type_index];
          if (std::find(chain.begin(), chain.end(), mandatory_id) !=
              chain.end()) {
            remains_effective = true;
            break;
          }
        }
        if (!remains_effective) {
          add_finding(result, AuditCode::MANDATORY_PROG_OVERRIDDEN,
                      node.cgroup_id, AttachType::DEVICE, mandatory_id,
                      "mandatory host program " +
                          std::to_string(mandatory_id) +
                          " was evicted from every effective chain by an "
                          "ancestor BPF_F_ALLOW_OVERRIDE");
        }
      }

      // 4b: BPF_CGROUP_DEVICE closure (empty chain == kernel default allow).
      {
        const auto& device_chain =
            result.effective[current_index][attach_index(AttachType::DEVICE)];
        if (device_chain.empty()) {
          add_finding(result, AuditCode::DEVICE_CGROUP_ESCAPE,
                      node.cgroup_id, AttachType::DEVICE, 0U,
                      "effective BPF_CGROUP_DEVICE chain is empty; the kernel "
                      "default policy allows every device operation");
        } else {
          std::vector<std::uint32_t> missing_summary;
          for (const std::uint32_t prog_id : device_chain) {
            if (device_lookup.find(prog_id) == device_lookup.end()) {
              missing_summary.push_back(prog_id);
            }
          }
          for (const std::uint32_t prog_id : missing_summary) {
            add_finding(result, AuditCode::MISSING_PROGRAM_RULES,
                        node.cgroup_id, AttachType::DEVICE, prog_id,
                        "no static rule summary supplied for device program " +
                            std::to_string(prog_id));
          }
          for (const SensitiveDevice& device : config.sensitive_devices) {
            bool blocked = false;
            for (const std::uint32_t prog_id : device_chain) {
              const auto found = device_lookup.find(prog_id);
              if (found == device_lookup.end()) {
                continue;
              }
              if (!device_prog_allows(*found->second, device,
                                      device.access_mask)) {
                blocked = true;
                break;
              }
            }
            if (!blocked) {
              add_finding(result, AuditCode::DEVICE_CGROUP_ESCAPE,
                          node.cgroup_id, AttachType::DEVICE, 0U,
                          "effective device chain permits access to " +
                              device_descriptor(device));
            }
          }
        }
      }

      // 4c: INET ingress/egress closure for sensitive destinations.
      if (net_rules_valid) {
        const std::array<AttachType, 2> net_types = {
            AttachType::INET_INGRESS, AttachType::INET_EGRESS};
        for (const AttachType type : net_types) {
          const auto& chain =
              result.effective[current_index][attach_index(type)];
          for (const std::uint32_t prog_id : chain) {
            if (net_lookup.find(prog_id) == net_lookup.end()) {
              add_finding(result, AuditCode::MISSING_PROGRAM_RULES,
                          node.cgroup_id, type, prog_id,
                          "no static rule summary supplied for network "
                          "program " +
                              std::to_string(prog_id));
            }
          }
          for (const auto& destination : valid_destinations) {
            bool blocked = false;
            for (const std::uint32_t prog_id : chain) {
              const auto found = net_lookup.find(prog_id);
              if (found == net_lookup.end()) {
                continue;
              }
              if (!net_prog_allows(found->second, destination.address,
                                   destination.port)) {
                blocked = true;
                break;
              }
            }
            if (!blocked) {
              add_finding(result, AuditCode::NET_POLICY_BYPASS,
                          node.cgroup_id, type, 0U,
                          "effective network chain does not block " +
                              destination.text);
            }
          }
        }
      }
    }
  }

  return result;
}

const char* Auditor::code_name(AuditCode code) noexcept {
  switch (code) {
    case AuditCode::OK:
      return "OK";
    case AuditCode::EMPTY_TREE:
      return "EMPTY_TREE";
    case AuditCode::DUPLICATE_CGROUP_ID:
      return "DUPLICATE_CGROUP_ID";
    case AuditCode::ORPHAN_NODE:
      return "ORPHAN_NODE";
    case AuditCode::MULTIPLE_ROOTS:
      return "MULTIPLE_ROOTS";
    case AuditCode::CYCLE_DETECTED:
      return "CYCLE_DETECTED";
    case AuditCode::TREE_DEPTH_EXCEEDED:
      return "TREE_DEPTH_EXCEEDED";
    case AuditCode::INVALID_FLAG_COMBINATION:
      return "INVALID_FLAG_COMBINATION";
    case AuditCode::NONE_MODE_MULTIPLE_PROGS:
      return "NONE_MODE_MULTIPLE_PROGS";
    case AuditCode::DUPLICATE_PROG_ID:
      return "DUPLICATE_PROG_ID";
    case AuditCode::ANCESTOR_NONE_CONFLICT:
      return "ANCESTOR_NONE_CONFLICT";
    case AuditCode::INCOMPATIBLE_DESCENDANT_FLAG:
      return "INCOMPATIBLE_DESCENDANT_FLAG";
    case AuditCode::EFFECTIVE_PROG_LIMIT_EXCEEDED:
      return "EFFECTIVE_PROG_LIMIT_EXCEEDED";
    case AuditCode::MANDATORY_PROG_OVERRIDDEN:
      return "MANDATORY_PROG_OVERRIDDEN";
    case AuditCode::DEVICE_CGROUP_ESCAPE:
      return "DEVICE_CGROUP_ESCAPE";
    case AuditCode::NET_POLICY_BYPASS:
      return "NET_POLICY_BYPASS";
    case AuditCode::INVALID_RULE_FORMAT:
      return "INVALID_RULE_FORMAT";
    case AuditCode::MISSING_PROGRAM_RULES:
      return "MISSING_PROGRAM_RULES";
  }
  return "UNKNOWN";
}

}  // namespace cgbpf
