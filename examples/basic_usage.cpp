#include "gsb/jail_tree.hpp"

#include <iostream>

using namespace gsb::jail;

namespace {

AllowMask capability_set() {
  return static_cast<AllowMask>(AllowBit::set_hostname) |
         static_cast<AllowMask>(AllowBit::sysvipc) |
         static_cast<AllowMask>(AllowBit::mount) |
         static_cast<AllowMask>(AllowBit::mount_devfs) |
         static_cast<AllowMask>(AllowBit::chflags);
}

}  // namespace

int main() {
  JailTree tree;

  CreateJailRequest tenant;
  tenant.pr_path = "/jails/tenant-a";
  tenant.pr_securelevel = 1;
  tenant.pr_allow = capability_set();
  tenant.children_max = 4;

  Jid tenant_jid = -1;
  if (const std::error_code error = tree.create_jail(tenant, tenant_jid);
      error) {
    std::cerr << "tenant creation failed: " << error.message() << '\n';
    return 1;
  }

  CreateJailRequest workload;
  workload.parent_jid = tenant_jid;
  workload.pr_path = "/jails/tenant-a/workload";
  workload.pr_securelevel = 1;
  workload.pr_allow =
      static_cast<AllowMask>(AllowBit::set_hostname) |
      static_cast<AllowMask>(AllowBit::mount) |
      static_cast<AllowMask>(AllowBit::mount_devfs);
  workload.children_max = 0;

  Jid workload_jid = -1;
  if (const std::error_code error =
          tree.create_jail(workload, workload_jid);
      error) {
    std::cerr << "workload creation failed: " << error.message() << '\n';
    return 1;
  }

  std::cout << "Created prison0 -> JID " << tenant_jid << " -> JID "
            << workload_jid << '\n';
  std::cout << "Root may ptrace workload: "
            << (tree.prison_check(0, workload_jid) ? "yes" : "no") << '\n';
  const std::error_code signal_to_root =
      tree.check_signal(workload_jid, 0);
  std::cout << "Workload may signal root: "
            << (!signal_to_root ? "yes" : "no") << '\n';
  const std::error_code firewall_change =
      tree.check_firewall_change(workload_jid);
  std::cout << "Firewall change at securelevel 1: "
            << (!firewall_change ? "allowed" : "blocked") << '\n';

  std::string resolved;
  if (const std::error_code error =
          tree.resolve_jail_path(workload_jid, "../../etc/passwd", resolved);
      error) {
    std::cout << "Path traversal blocked with errno " << error.value()
              << '\n';
  } else {
    std::cout << "Resolved path: " << resolved << '\n';
  }

  return 0;
}
