#include "mount_propagation.hpp"

#include <iostream>

namespace {

void print_tree(const mountprop::MountNamespace& ns) {
  for (const mountprop::Mount* mount : ns.mounts()) {
    std::cout << "  " << mount->path() << "  "
              << mount->propagationName();
    if (mount->isShared()) {
      std::cout << " group=" << mount->groupId();
    }
    if (mount->isSlave()) {
      std::cout << " master=" << mount->masterGroupId();
    }
    std::cout << '\n';
  }
}

}  // namespace

int main() {
  mountprop::MountPropagationModel model;
  auto& host = model.createNamespace("host");
  auto& volume = model.mount(host.root(), "var-lib-docker", "/dev/sdb1");
  model.makeShared(volume);

  auto& privileged_peer = model.cloneNamespace(host);
  auto& isolated_container =
      model.cloneNamespace(host, mountprop::CloneMode::MakeSlave);

  auto& bind = model.mount(volume, "volumes", "/dev/sdc1");
  std::cout << "volume mounted in host: " << bind.path() << '\n';
  std::cout << "host:\n";
  print_tree(host);
  std::cout << "peer namespace:\n";
  print_tree(privileged_peer);
  std::cout << "isolated container:\n";
  print_tree(isolated_container);

  model.unmount(bind);
  std::cout << "after host unmount, isolated copy exists: "
            << (isolated_container.findByPath("/var-lib-docker/volumes") !=
                        nullptr
                    ? "yes"
                    : "no")
            << '\n';
  return 0;
}

