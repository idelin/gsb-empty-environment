#include "mount_propagation.hpp"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const std::string& expression, const char* file,
           int line) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::cerr << file << ':' << line << ": CHECK failed: " << expression
              << '\n';
  }
}

#define CHECK(expr) check(static_cast<bool>(expr), #expr, __FILE__, __LINE__)

template <typename Exception, typename Fn>
bool throws_code(const Fn& fn, mountprop::ErrorCode code) {
  try {
    fn();
  } catch (const Exception& error) {
    return error.code() == code;
  } catch (...) {
    return false;
  }
  return false;
}

using namespace mountprop;

void test_propagation_type_transitions() {
  MountPropagationModel model;
  MountNamespace& host = model.createNamespace("host");
  Mount& a = model.mount(host.root(), "a", "vol-a");
  model.makeShared(a);
  Mount& b = model.bindMount(a, host.root(), "b");
  Mount& deep = model.mount(host.root(), "/var/lib/data", "deep");
  CHECK(host.findByPath("/var/lib/data") == &deep);

  CHECK(a.propagationType() == PropagationType::Shared);
  const PeerGroupId original_group = a.groupId();
  CHECK(original_group != kNoPeerGroup);
  CHECK(b.groupId() == original_group);

  model.makeSlave(a);
  CHECK(a.propagationType() == PropagationType::Slave);
  CHECK(a.masterGroupId() == original_group);
  CHECK(b.propagationType() == PropagationType::Shared);

  model.makeShared(a);
  CHECK(a.propagationType() == PropagationType::SharedAndSlave);
  CHECK(a.masterGroupId() == original_group);
  CHECK(a.groupId() != original_group);

  model.makeSlave(a);
  CHECK(a.propagationType() == PropagationType::Slave);
  CHECK(a.masterGroupId() == original_group);

  model.setPropagation(a, PropagationType::SharedAndSlave);
  CHECK(a.propagationType() == PropagationType::SharedAndSlave);
  CHECK(a.masterGroupId() == original_group);

  model.makePrivate(a);
  CHECK(a.propagationType() == PropagationType::Private);

  model.makeShared(a);
  CHECK(a.propagationType() == PropagationType::Shared);
  model.makeSlave(a);
  CHECK(a.propagationType() == PropagationType::Private);

  model.makeShared(a);
  CHECK(a.propagationType() == PropagationType::Shared);
  model.makeUnbindable(a);
  CHECK(a.propagationType() == PropagationType::Unbindable);
  model.makeShared(a);
  CHECK(a.propagationType() == PropagationType::Shared);
  CHECK(a.masterGroupId() == kNoPeerGroup);
  model.makeUnbindable(a);
  model.makeSlave(a);
  CHECK(a.propagationType() == PropagationType::Unbindable);
  model.makePrivate(a);
  CHECK(a.propagationType() == PropagationType::Private);

  CHECK(throws_code<MountError>(
      [&] { model.setPropagation(a, PropagationType::SharedAndSlave); },
      ErrorCode::InvalidArgument));
}

void test_recursive_slave_peer_groups() {
  MountPropagationModel model;
  MountNamespace& host = model.createNamespace("host");
  Mount& root = model.mount(host.root(), "root", "root");
  Mount& inside = model.mount(root, "inside", "inside");
  model.makeShared(inside);

  Mount& outside = model.bindMount(inside, host.root(), "outside");
  CHECK(inside.groupId() == outside.groupId());
  model.makeRSlave(root);
  CHECK(inside.propagationType() == PropagationType::Slave);
  CHECK(inside.masterGroupId() == outside.groupId());
  CHECK(outside.propagationType() == PropagationType::Shared);

  MountPropagationModel closed;
  MountNamespace& closed_host = closed.createNamespace("closed");
  Mount& closed_root = closed.mount(closed_host.root(), "root", "root");
  Mount& first = closed.mount(closed_root, "first", "first");
  closed.makeShared(first);
  Mount& second = closed.bindMount(first, closed_root, "second");
  CHECK(second.groupId() == first.groupId());
  closed.makeRSlave(closed_root);
  CHECK(first.propagationType() == PropagationType::Private);
  CHECK(second.propagationType() == PropagationType::Private);
}

void test_recursive_propagation_changes() {
  MountPropagationModel model;
  MountNamespace& host = model.createNamespace("host");
  Mount& root = model.mount(host.root(), "tree", "tree");
  Mount& child = model.mount(root, "child", "child");
  Mount& grandchild = model.mount(child, "grandchild", "grandchild");

  model.makeRShared(root);
  CHECK(root.propagationType() == PropagationType::Shared);
  CHECK(child.propagationType() == PropagationType::Shared);
  CHECK(grandchild.propagationType() == PropagationType::Shared);
  CHECK(root.groupId() != child.groupId());
  CHECK(child.groupId() != grandchild.groupId());

  Mount& copy = model.bindMount(root, host.root(), "copy", true);
  CHECK(copy.propagationType() == PropagationType::Shared);
  CHECK(copy.groupId() == root.groupId());

  model.makeRSlave(root);
  CHECK(root.propagationType() == PropagationType::Slave);
  CHECK(child.propagationType() == PropagationType::Slave);
  CHECK(grandchild.propagationType() == PropagationType::Slave);

  model.makeRPrivate(root);
  CHECK(root.propagationType() == PropagationType::Private);
  CHECK(child.propagationType() == PropagationType::Private);
  CHECK(grandchild.propagationType() == PropagationType::Private);

  model.makeRUnbindable(root);
  CHECK(root.propagationType() == PropagationType::Unbindable);
  CHECK(child.propagationType() == PropagationType::Unbindable);
  CHECK(grandchild.propagationType() == PropagationType::Unbindable);

  model.makeRShared(root);
  CHECK(root.propagationType() == PropagationType::Shared);
  CHECK(child.propagationType() == PropagationType::Shared);
  CHECK(grandchild.propagationType() == PropagationType::Shared);
}

void test_mount_and_bind_type_inheritance() {
  MountPropagationModel model;
  MountNamespace& host = model.createNamespace("host");

  Mount& private_source = model.mount(host.root(), "private-source", "p");
  Mount& private_destination = model.mount(host.root(), "private-dest", "d");
  Mount& private_bind =
      model.bindMount(private_source, private_destination, "bind");
  CHECK(private_bind.propagationType() == PropagationType::Private);

  Mount& shared_destination = model.mount(host.root(), "shared-dest", "sd");
  model.makeShared(shared_destination);
  Mount& shared_bind =
      model.bindMount(private_source, shared_destination, "bind");
  CHECK(shared_bind.propagationType() == PropagationType::Shared);
  CHECK(shared_bind.groupId() != shared_destination.groupId());

  Mount& shared_source = model.mount(host.root(), "shared-source", "ss");
  model.makeShared(shared_source);
  Mount& peer_bind = model.bindMount(shared_source, host.root(), "peer");
  CHECK(peer_bind.propagationType() == PropagationType::Shared);
  CHECK(peer_bind.groupId() == shared_source.groupId());

  Mount& slave_source = model.bindMount(shared_source, host.root(), "slave");
  model.makeSlave(slave_source);
  CHECK(slave_source.propagationType() == PropagationType::Slave);
  Mount& slave_bind =
      model.bindMount(slave_source, host.root(), "slave-bind");
  CHECK(slave_bind.propagationType() == PropagationType::Slave);
  CHECK(slave_bind.masterGroupId() == slave_source.masterGroupId());

  Mount& shared_slave_bind =
      model.bindMount(slave_source, shared_destination, "shared-slave-bind");
  CHECK(shared_slave_bind.propagationType() ==
        PropagationType::SharedAndSlave);
  CHECK(shared_slave_bind.masterGroupId() ==
        slave_source.masterGroupId());
  CHECK(shared_slave_bind.groupId() != shared_slave_bind.masterGroupId());

  Mount& shared_bind_destination =
      model.mount(host.root(), "shared-bind-destination", "sbd");
  model.makeShared(shared_bind_destination);
  Mount& shared_bind_slave =
      model.bindMount(shared_bind_destination, host.root(), "sbs");
  model.makeSlave(shared_bind_slave);
  Mount& shared_bind_peer =
      model.bindMount(shared_source, shared_bind_destination, "copy");
  Mount* slave_copy = shared_bind_slave.topChildAt("copy");
  CHECK(shared_bind_peer.groupId() == shared_source.groupId());
  CHECK(slave_copy != nullptr);
  if (slave_copy != nullptr) {
    CHECK(slave_copy->propagationType() == PropagationType::Slave);
    CHECK(slave_copy->masterGroupId() == shared_source.groupId());
  }

  Mount& unbindable_source = model.mount(host.root(), "unbindable", "u");
  model.makeUnbindable(unbindable_source);
  CHECK(throws_code<MountError>(
      [&] {
        model.bindMount(unbindable_source, host.root(), "must-fail");
      },
      ErrorCode::UnbindableSource));
}

void test_peer_group_event_propagation() {
  MountPropagationModel model;
  MountNamespace& host = model.createNamespace("host");
  Mount& a = model.mount(host.root(), "a", "a");
  model.makeShared(a);
  Mount& b = model.bindMount(a, host.root(), "b");

  CHECK(a.groupId() == b.groupId());
  Mount& child = model.mount(a, "volume", "volume");
  Mount* peer_child = b.topChildAt("volume");
  CHECK(child.propagationType() == PropagationType::Shared);
  CHECK(peer_child != nullptr);
  if (peer_child != nullptr) {
    CHECK(peer_child->propagationType() == PropagationType::Shared);
    CHECK(child.groupId() == peer_child->groupId());
  }

  const std::vector<MountId> removed =
      peer_child == nullptr ? std::vector<MountId>{}
                            : model.unmount(*peer_child);
  CHECK(removed.size() == 2);
  CHECK(a.topChildAt("volume") == nullptr);
  CHECK(b.topChildAt("volume") == nullptr);

  Mount& private_parent = model.mount(host.root(), "private", "p");
  Mount& private_child = model.mount(private_parent, "volume", "pc");
  CHECK(private_child.propagationType() == PropagationType::Private);
  CHECK(b.topChildAt("volume") == nullptr);
}

void test_namespace_clone_policies() {
  MountPropagationModel model;
  MountNamespace& host = model.createNamespace("host");
  Mount& volume = model.mount(host.root(), "volume", "volume");
  model.makeShared(volume);
  const PeerGroupId shared_group = volume.groupId();

  MountNamespace& peer_clone = model.cloneNamespace(host);
  Mount* clone_volume = peer_clone.findByPath("/volume");
  CHECK(clone_volume != nullptr);
  if (clone_volume != nullptr) {
    CHECK(clone_volume->groupId() == shared_group);
    CHECK(clone_volume->propagationType() == PropagationType::Shared);
  }

  Mount& host_child = model.mount(volume, "nested", "nested");
  Mount* clone_child = peer_clone.findByPath("/volume/nested");
  CHECK(clone_child != nullptr);
  if (clone_child != nullptr) {
    CHECK(clone_child->groupId() == host_child.groupId());
  }

  MountNamespace& slave_clone =
      model.cloneNamespace(host, CloneMode::MakeSlave);
  Mount* slave_volume = slave_clone.findByPath("/volume");
  CHECK(slave_volume != nullptr);
  CHECK(!slave_clone.privileged());
  if (slave_volume != nullptr) {
    CHECK(slave_volume->propagationType() == PropagationType::Slave);
    CHECK(slave_volume->masterGroupId() == shared_group);
  }

  Mount& host_child_two = model.mount(volume, "nested-two", "nested-2");
  Mount* slave_child = slave_clone.findByPath("/volume/nested-two");
  CHECK(slave_child != nullptr);
  if (slave_child != nullptr) {
    CHECK(slave_child->propagationType() == PropagationType::Slave);
    CHECK(slave_child->masterGroupId() == host_child_two.groupId());
  }

  if (slave_volume != nullptr) {
    Mount& local = model.mount(*slave_volume, "container-local", "local");
    CHECK(local.propagationType() == PropagationType::Private);
    CHECK(host.findByPath("/volume/container-local") == nullptr);
  }

  MountNamespace& private_clone =
      model.cloneNamespace(host, CloneMode::MakePrivate);
  for (Mount* mount : private_clone.mounts()) {
    CHECK(!mount->isShared());
    CHECK(!mount->isSlave());
  }
}

void test_shared_and_slave_cascade() {
  MountPropagationModel model;
  MountNamespace& host = model.createNamespace("host");
  Mount& source = model.mount(host.root(), "source", "source");
  Mount& level1 = model.bindMount(source, host.root(), "level1");
  model.makeShared(level1);
  Mount& level2 = model.bindMount(level1, host.root(), "level2");
  model.makeSlave(level2);
  model.makeShared(level2);
  CHECK(level2.propagationType() == PropagationType::SharedAndSlave);
  CHECK(level2.masterGroupId() == level1.groupId());

  Mount& level3 = model.bindMount(level2, host.root(), "level3");
  model.makeSlave(level3);
  CHECK(level3.propagationType() == PropagationType::Slave);
  CHECK(level3.masterGroupId() == level2.groupId());

  Mount& master_child = model.mount(level1, "payload", "payload");
  Mount* l2_child = level2.topChildAt("payload");
  Mount* l3_child = level3.topChildAt("payload");
  CHECK(l2_child != nullptr);
  CHECK(l3_child != nullptr);
  if (l2_child != nullptr) {
    CHECK(l2_child->propagationType() == PropagationType::SharedAndSlave);
    CHECK(l2_child->masterGroupId() == master_child.groupId());
  }
  if (l3_child != nullptr && l2_child != nullptr) {
    CHECK(l3_child->propagationType() == PropagationType::Slave);
    CHECK(l3_child->masterGroupId() == l2_child->groupId());
    CHECK(l3_child->masterGroupId() != master_child.groupId());
  }

  Mount& local = model.mount(level3, "local-only", "local");
  CHECK(level1.topChildAt("local-only") == nullptr);
  CHECK(level2.topChildAt("local-only") == nullptr);
  CHECK(local.propagationType() == PropagationType::Private);

  const std::vector<MountId> removed = model.unmount(master_child);
  CHECK(removed.size() == 3);
  CHECK(level2.topChildAt("payload") == nullptr);
  CHECK(level3.topChildAt("payload") == nullptr);
}

void test_unbindable_pruning_and_clone() {
  MountPropagationModel model;
  MountNamespace& host = model.createNamespace("host");
  Mount& root = model.mount(host.root(), "rootfs", "rootfs");
  Mount& visible = model.mount(root, "visible", "visible");
  Mount& hidden = model.mount(visible, "secret", "secret");
  Mount& hidden_child = model.mount(hidden, "under-secret", "under");
  model.makeUnbindable(hidden, true);

  CHECK(hidden.propagationType() == PropagationType::Unbindable);
  CHECK(hidden_child.propagationType() == PropagationType::Unbindable);
  CHECK(throws_code<MountError>(
      [&] { model.bindMount(hidden, host.root(), "blocked"); },
      ErrorCode::UnbindableSource));

  Mount& child = model.mount(hidden, "child", "child");
  CHECK(child.propagationType() == PropagationType::Private);

  Mount& recursive = model.bindMount(root, host.root(), "recursive", true);
  Mount* copied_visible = recursive.topChildAt("visible");
  CHECK(copied_visible != nullptr);
  if (copied_visible != nullptr) {
    CHECK(copied_visible->topChildAt("secret") == nullptr);
  }

  MountNamespace& normal_clone = model.cloneNamespace(host);
  Mount* cloned_secret = normal_clone.findByPath("/rootfs/visible/secret");
  CHECK(cloned_secret != nullptr);
  if (cloned_secret != nullptr) {
    CHECK(cloned_secret->propagationType() == PropagationType::Unbindable);
  }

  CHECK(throws_code<MountError>(
      [&] { model.cloneNamespaceRejectingUnbindable(host); },
      ErrorCode::CloneRejected));
}

void test_unmount_semantics() {
  MountPropagationModel model;
  MountNamespace& host = model.createNamespace("host");
  Mount& a = model.mount(host.root(), "a", "a");
  model.makeShared(a);
  Mount& b = model.bindMount(a, host.root(), "b");

  Mount& child = model.mount(a, "nested", "nested");
  Mount& grandchild = model.mount(child, "deep", "deep");
  CHECK(b.topChildAt("nested") != nullptr);
  CHECK(throws_code<MountError>([&] { model.unmount(child); },
                                ErrorCode::Busy));
  std::vector<MountId> removed = model.unmount(grandchild);
  CHECK(removed.size() == 2);
  Mount* remaining_child = a.topChildAt("nested");
  CHECK(remaining_child != nullptr);
  if (remaining_child != nullptr) {
    CHECK(remaining_child->topChildAt("deep") == nullptr);
  }
  removed = model.unmount(child);
  CHECK(removed.size() == 2);
  CHECK(a.topChildAt("nested") == nullptr);
  CHECK(b.topChildAt("nested") == nullptr);

  Mount& first = model.mount(host.root(), "stack", "first");
  Mount& second = model.mount(host.root(), "stack", "second");
  CHECK(throws_code<MountError>([&] { model.unmount(first); },
                                ErrorCode::NotTopmost));
  model.unmount(second);
  model.unmount(first);
  CHECK(throws_code<MountError>([&] { model.unmount(first); },
                                ErrorCode::AlreadyRemoved));

  Mount& master = model.mount(host.root(), "master", "master");
  model.makeShared(master);
  Mount& slave = model.bindMount(master, host.root(), "slave");
  model.makeSlave(slave);
  CHECK(slave.propagationType() == PropagationType::Slave);
  model.unmount(master);
  CHECK(slave.propagationType() == PropagationType::Private);

  Mount& chain_a = model.mount(host.root(), "chain-a", "chain-a");
  model.makeShared(chain_a);
  Mount& chain_s = model.bindMount(chain_a, host.root(), "chain-s");
  model.makeSlave(chain_s);
  model.makeShared(chain_s);
  Mount& chain_t = model.bindMount(chain_s, host.root(), "chain-t");
  model.makeSlave(chain_t);
  CHECK(chain_t.masterGroupId() == chain_s.groupId());
  model.unmount(chain_s);
  CHECK(chain_t.masterGroupId() == chain_a.groupId());
}

void test_nested_container_volumes() {
  MountPropagationModel model;
  MountNamespace& host = model.createNamespace("host");
  Mount& host_volume = model.mount(host.root(), "volumes", "host-volume");
  model.makeShared(host_volume);

  MountNamespace& outer = model.cloneNamespace(host);
  MountNamespace& inner =
      model.cloneNamespace(outer, CloneMode::MakeSlave);

  Mount& pod_volume = model.mount(host_volume, "pod-a", "pod-volume");
  CHECK(outer.findByPath("/volumes/pod-a") != nullptr);
  Mount* inner_pod = inner.findByPath("/volumes/pod-a");
  CHECK(inner_pod != nullptr);
  if (inner_pod != nullptr) {
    CHECK(inner_pod->propagationType() == PropagationType::Slave);
  }

  Mount& container_volume =
      model.mount(inner.root(), "container-volume", "container-volume");
  CHECK(container_volume.propagationType() == PropagationType::Private);
  CHECK(host.findByPath("/container-volume") == nullptr);

  Mount& host_mounted =
      model.mount(host_volume, "pod-b", "pod-b-volume");
  CHECK(outer.findByPath("/volumes/pod-b") != nullptr);
  Mount* inner_b = inner.findByPath("/volumes/pod-b");
  CHECK(inner_b != nullptr);
  if (inner_b != nullptr) {
    CHECK(inner_b->masterGroupId() == host_mounted.groupId());
  }

  model.unmount(pod_volume);
  CHECK(outer.findByPath("/volumes/pod-a") == nullptr);
  CHECK(inner.findByPath("/volumes/pod-a") == nullptr);
}

void test_validation_and_cleanup() {
  MountPropagationModel model;
  MountNamespace& host = model.createNamespace("host");
  Mount& a = model.mount(host.root(), "a", "a");
  Mount& b = model.bindMount(a, host.root(), "b");
  model.makeShared(a);
  MountNamespace& clone = model.cloneNamespace(host);
  model.makeSlave(a);
  model.makeShared(a);
  CHECK(model.validate());
  CHECK(model.validationErrors().empty());
  CHECK(!model.hasPropagationCycle());

  const NamespaceId clone_id = clone.id();
  CHECK(model.removeNamespace(clone_id));
  CHECK(model.findNamespace(clone_id) == nullptr);
  CHECK(model.validate());
  model.unmount(b);
  model.unmount(a);
  CHECK(model.validate());
}

}  // namespace

int main() {
  test_propagation_type_transitions();
  test_recursive_slave_peer_groups();
  test_recursive_propagation_changes();
  test_mount_and_bind_type_inheritance();
  test_peer_group_event_propagation();
  test_namespace_clone_policies();
  test_shared_and_slave_cascade();
  test_unbindable_pruning_and_clone();
  test_unmount_semantics();
  test_nested_container_volumes();
  test_validation_and_cleanup();

  if (g_failures != 0) {
    std::cerr << g_failures << " of " << g_checks << " checks failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "all " << g_checks << " checks passed\n";
  return EXIT_SUCCESS;
}
