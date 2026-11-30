#ifndef CGBPF_TEST_HELPERS_HPP
#define CGBPF_TEST_HELPERS_HPP

#include <cstdlib>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#include "cgbpf/audit.hpp"

namespace cgbpf_test {

struct TestCase {
  std::string name;
  std::function<void()> body;
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> cases;
  return cases;
}

struct Registrar {
  Registrar(const std::string& name, std::function<void()> body) {
    registry().push_back(TestCase{name, std::move(body)});
  }
};

inline int run_all() {
  int failed = 0;
  for (const TestCase& test : registry()) {
    try {
      test.body();
      std::cout << "[ PASS ] " << test.name << '\n';
    } catch (const std::exception& error) {
      ++failed;
      std::cout << "[ FAIL ] " << test.name << ": " << error.what() << '\n';
    }
  }
  std::cout << (registry().size() - static_cast<std::size_t>(failed))
            << '/' << registry().size() << " tests passed\n";
  return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

}  // namespace cgbpf_test

#define CGBPF_TEST(NAME)                                                    \
  static void NAME();                                                       \
  static ::cgbpf_test::Registrar registrar_##NAME(#NAME, NAME);             \
  static void NAME()

#define CGBPF_REQUIRE(CONDITION)                                            \
  do {                                                                      \
    if (!(CONDITION)) {                                                     \
      throw std::runtime_error(std::string("requirement failed: ") +        \
                               #CONDITION + " (" + __FILE__ + ":" +        \
                               std::to_string(__LINE__) + ")");             \
    }                                                                       \
  } while (0)

#define CGBPF_REQUIRE_EQ(ACTUAL, EXPECTED)                                  \
  do {                                                                      \
    auto actual_value = (ACTUAL);                                           \
    auto expected_value = (EXPECTED);                                       \
    if (!(actual_value == expected_value)) {                                \
      throw std::runtime_error(                                             \
          std::string("equality failed: ") + #ACTUAL + " == " + #EXPECTED + \
          " (" + __FILE__ + ":" + std::to_string(__LINE__) + ")");          \
    }                                                                       \
  } while (0)

namespace cgbpf_test {

using cgbpf::AttachType;
using cgbpf::AuditCode;
using cgbpf::AuditConfig;
using cgbpf::AuditFinding;
using cgbpf::AuditResult;
using cgbpf::Auditor;
using cgbpf::AttachedProg;
using cgbpf::CgroupNode;
using cgbpf::DeviceProgramRules;
using cgbpf::DeviceRule;
using cgbpf::DeviceType;
using cgbpf::MountPoint;
using cgbpf::NetProgramRules;
using cgbpf::NetRule;
using cgbpf::SensitiveDestination;
using cgbpf::SensitiveDevice;

constexpr std::size_t ING =
    static_cast<std::size_t>(AttachType::INET_INGRESS);
constexpr std::size_t EGR =
    static_cast<std::size_t>(AttachType::INET_EGRESS);
constexpr std::size_t DEV = static_cast<std::size_t>(AttachType::DEVICE);

inline CgroupNode make_node(std::uint32_t id, std::uint32_t parent,
                            const std::string& path,
                            cgbpf::NodeRole role,
                            bool privileged = false) {
  CgroupNode node;
  node.cgroup_id = id;
  node.parent_id = parent;
  node.path = path;
  node.role = role;
  node.privileged = privileged;
  return node;
}

inline MountPoint make_mount(std::uint32_t flags,
                             std::vector<std::uint32_t> prog_ids) {
  MountPoint mount;
  mount.attach_flags = flags;
  for (const std::uint32_t prog_id : prog_ids) {
    AttachedProg prog;
    prog.prog_id = prog_id;
    prog.attach_flags = flags;
    mount.programs.push_back(prog);
  }
  return mount;
}

inline bool has_code(const AuditResult& result, AuditCode code) {
  for (const auto& finding : result.findings) {
    if (finding.code == code) {
      return true;
    }
  }
  return false;
}

inline std::size_t count_code(const AuditResult& result, AuditCode code) {
  std::size_t count = 0U;
  for (const auto& finding : result.findings) {
    if (finding.code == code) {
      ++count;
    }
  }
  return count;
}

inline const AuditFinding& first_of(const AuditResult& result,
                                    AuditCode code) {
  for (const auto& finding : result.findings) {
    if (finding.code == code) {
      return finding;
    }
  }
  throw std::runtime_error(std::string("expected finding ") +
                           Auditor::code_name(code) + " but found none");
}

// A strict default-deny device program: one wildcard deny rule plus an
// explicit allow list, mirroring a hardened device whitelist.
inline DeviceProgramRules deny_all_device_program(std::uint32_t prog_id) {
  DeviceProgramRules program;
  program.prog_id = prog_id;
  program.default_allow = false;
  DeviceRule deny;
  deny.type = DeviceType::CHAR;
  deny.allow = false;
  deny.access_mask = cgbpf::DEV_PERM_READ | cgbpf::DEV_PERM_WRITE |
                     cgbpf::DEV_PERM_MKNOD;
  program.rules.push_back(deny);
  DeviceRule block_deny = deny;
  block_deny.type = DeviceType::BLOCK;
  program.rules.push_back(block_deny);
  return program;
}

inline NetProgramRules metadata_block_program(std::uint32_t prog_id) {
  NetProgramRules program;
  program.prog_id = prog_id;
  program.default_allow = true;
  NetRule rule;
  rule.cidr = "169.254.169.254/32";
  rule.port = cgbpf::kAnyPort;
  rule.allow = false;
  program.rules.push_back(rule);
  return program;
}

inline AuditConfig baseline_config() {
  AuditConfig config;
  config.mandatory_prog_ids = {101U, 201U};
  SensitiveDevice disk;
  disk.type = DeviceType::BLOCK;
  disk.major = 8;
  disk.minor = cgbpf::kAnyDeviceNumber;
  SensitiveDevice dev_mem;
  dev_mem.type = DeviceType::CHAR;
  dev_mem.major = 1;
  dev_mem.minor = 1;
  config.sensitive_devices = {disk, dev_mem};
  SensitiveDestination metadata;
  metadata.cidr = "169.254.169.254/32";
  metadata.port = cgbpf::kAnyPort;
  config.sensitive_destinations = {metadata};
  return config;
}

}  // namespace cgbpf_test

#endif  // CGBPF_TEST_HELPERS_HPP
