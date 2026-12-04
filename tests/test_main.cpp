// Self-contained unit tests for the zxmodel library (no third-party deps).
#include <cstdio>
#include <memory>

#include "zx/handle.hpp"
#include "zx/policy.hpp"
#include "zx/vmar.hpp"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(cond)) {                                                     \
            ++g_failures;                                                  \
            std::printf("FAIL %s:%d: CHECK(%s)\n", __FILE__, __LINE__,     \
                        #cond);                                            \
        }                                                                  \
    } while (0)

#define CHECK_EQ(a, b)                                                     \
    do {                                                                   \
        ++g_checks;                                                        \
        auto va = (a);                                                     \
        auto vb = (b);                                                     \
        if (!(va == vb)) {                                                 \
            ++g_failures;                                                  \
            std::printf("FAIL %s:%d: CHECK_EQ(%s, %s)\n", __FILE__,        \
                        __LINE__, #a, #b);                                 \
        }                                                                  \
    } while (0)

using namespace zx;

zx_handle_t make_handle(HandleTable& t, zx_rights_t rights,
                        zx_obj_type_t type = ZX_OBJ_TYPE_VMO) {
    return t.add(std::make_shared<KernelObject>(type), rights);
}

// ---------------------------------------------------------------- rights --

void test_duplicate_requires_duplicate_right() {
    HandleTable t;
    zx_handle_t h = make_handle(t, ZX_RIGHT_READ | ZX_RIGHT_WRITE);
    zx_handle_t out = ZX_HANDLE_INVALID;
    CHECK_EQ(t.duplicate(h, ZX_RIGHT_READ, &out), ZX_ERR_ACCESS_DENIED);
    CHECK_EQ(out, ZX_HANDLE_INVALID);
}

void test_duplicate_rejects_escalation() {
    HandleTable t;
    zx_handle_t h = make_handle(t, ZX_RIGHT_DUPLICATE | ZX_RIGHT_READ);
    zx_handle_t out = ZX_HANDLE_INVALID;
    // Requesting WRITE, which the source lacks, must fail.
    CHECK_EQ(t.duplicate(h, ZX_RIGHT_READ | ZX_RIGHT_WRITE, &out),
             ZX_ERR_ACCESS_DENIED);
    CHECK_EQ(out, ZX_HANDLE_INVALID);
}

void test_duplicate_attenuates() {
    HandleTable t;
    zx_handle_t h = make_handle(
        t, ZX_RIGHT_DUPLICATE | ZX_RIGHT_READ | ZX_RIGHT_WRITE | ZX_RIGHT_MAP);
    zx_handle_t out = ZX_HANDLE_INVALID;
    CHECK_EQ(t.duplicate(h, ZX_RIGHT_READ | ZX_RIGHT_MAP, &out), ZX_OK);
    CHECK_EQ(t.rights_of(out), ZX_RIGHT_READ | ZX_RIGHT_MAP);
    CHECK(t.is_valid(h)); // source remains valid
    CHECK_EQ(t.object_of(out), t.object_of(h)); // same kernel object
}

void test_transfer_requires_transfer_right() {
    HandleTable a, b;
    zx_handle_t h = make_handle(a, ZX_RIGHT_DUPLICATE | ZX_RIGHT_READ);
    zx_handle_t out = ZX_HANDLE_INVALID;
    CHECK_EQ(a.transfer(h, b, ZX_RIGHT_READ, &out), ZX_ERR_ACCESS_DENIED);
    CHECK(a.is_valid(h));
}

void test_transfer_rejects_escalation() {
    HandleTable a, b;
    zx_handle_t h = make_handle(a, ZX_RIGHT_TRANSFER | ZX_RIGHT_READ);
    zx_handle_t out = ZX_HANDLE_INVALID;
    CHECK_EQ(a.transfer(h, b, ZX_RIGHT_READ | ZX_RIGHT_EXECUTE, &out),
             ZX_ERR_ACCESS_DENIED);
    CHECK_EQ(b.size(), 0u);
}

void test_transfer_consumes_source() {
    HandleTable a, b;
    zx_handle_t h =
        make_handle(a, ZX_RIGHT_TRANSFER | ZX_RIGHT_READ | ZX_RIGHT_WRITE);
    zx_handle_t out = ZX_HANDLE_INVALID;
    CHECK_EQ(a.transfer(h, b, ZX_RIGHT_READ, &out), ZX_OK);
    CHECK(!a.is_valid(h)); // consumed by the channel write
    CHECK_EQ(b.rights_of(out), ZX_RIGHT_READ);
}

void test_bad_handle() {
    HandleTable t;
    zx_handle_t out = ZX_HANDLE_INVALID;
    CHECK_EQ(t.duplicate(0xdead, ZX_RIGHT_READ, &out), ZX_ERR_BAD_HANDLE);
    CHECK_EQ(t.close(0xdead), ZX_ERR_BAD_HANDLE);
}

// ---------------------------------------------------------------- policy --

void test_override_deny_locks_subtree_absolute() {
    Job root;
    CHECK_EQ(root.set_policy_basic(ZX_POL_ABSOLUTE,
                                   {{ZX_POL_VMAR_WX, ZX_POL_ACTION_DENY,
                                     ZX_POL_OVERRIDE_DENY}}),
             ZX_OK);

    Job child(&root);
    Job grandchild(&child);
    CHECK(grandchild.is_locked_deny(ZX_POL_VMAR_WX));

    // ABSOLUTE batch attempting to relax the locked condition must fail and
    // roll back every rule in the batch.
    CHECK_EQ(grandchild.set_policy_basic(
                 ZX_POL_ABSOLUTE,
                 {{ZX_POL_VMAR_WX, ZX_POL_ACTION_ALLOW, ZX_POL_OVERRIDE_ALLOW},
                  {ZX_POL_BAD_HANDLE, ZX_POL_ACTION_DENY,
                   ZX_POL_OVERRIDE_ALLOW}}),
             ZX_ERR_ACCESS_DENIED);
    // Rollback: the unrelated BAD_HANDLE rule must not have been applied.
    CHECK(!grandchild.has_entry(ZX_POL_BAD_HANDLE));
    CHECK(!grandchild.has_entry(ZX_POL_VMAR_WX));
    CHECK_EQ(grandchild.effective_action(ZX_POL_VMAR_WX), ZX_POL_ACTION_DENY);
}

void test_override_deny_locks_subtree_relative() {
    Job root;
    CHECK_EQ(root.set_policy_basic(ZX_POL_ABSOLUTE,
                                   {{ZX_POL_NEW_VMO, ZX_POL_ACTION_DENY,
                                     ZX_POL_OVERRIDE_DENY}}),
             ZX_OK);
    Job child(&root);

    size_t skipped = 0;
    CHECK_EQ(child.set_policy_basic(
                 ZX_POL_RELATIVE,
                 {{ZX_POL_NEW_VMO, ZX_POL_ACTION_ALLOW, ZX_POL_OVERRIDE_ALLOW},
                  {ZX_POL_BAD_HANDLE, ZX_POL_ACTION_KILL,
                   ZX_POL_OVERRIDE_ALLOW}},
                 &skipped),
             ZX_OK);
    CHECK_EQ(skipped, 1u);
    CHECK(!child.has_entry(ZX_POL_NEW_VMO)); // conflicting rule skipped
    CHECK(child.has_entry(ZX_POL_BAD_HANDLE)); // the rest still applied
    CHECK_EQ(child.effective_action(ZX_POL_NEW_VMO), ZX_POL_ACTION_DENY);
    CHECK_EQ(child.effective_action(ZX_POL_BAD_HANDLE), ZX_POL_ACTION_KILL);
}

void test_soft_deny_can_be_relaxed() {
    Job root;
    // OVERRIDE_ALLOW: deny is advisory, descendants may relax it.
    CHECK_EQ(root.set_policy_basic(ZX_POL_ABSOLUTE,
                                   {{ZX_POL_VMAR_WX, ZX_POL_ACTION_DENY,
                                     ZX_POL_OVERRIDE_ALLOW}}),
             ZX_OK);
    Job child(&root);
    CHECK(!child.is_locked_deny(ZX_POL_VMAR_WX));
    CHECK_EQ(child.set_policy_basic(
                 ZX_POL_ABSOLUTE,
                 {{ZX_POL_VMAR_WX, ZX_POL_ACTION_ALLOW, ZX_POL_OVERRIDE_ALLOW}}),
             ZX_OK);
    CHECK_EQ(child.effective_action(ZX_POL_VMAR_WX), ZX_POL_ACTION_ALLOW);
}

void test_absolute_rejects_duplicate_conditions() {
    Job j;
    CHECK_EQ(j.set_policy_basic(
                 ZX_POL_ABSOLUTE,
                 {{ZX_POL_BAD_HANDLE, ZX_POL_ACTION_DENY, ZX_POL_OVERRIDE_ALLOW},
                  {ZX_POL_BAD_HANDLE, ZX_POL_ACTION_KILL,
                   ZX_POL_OVERRIDE_ALLOW}}),
             ZX_ERR_INVALID_ARGS);
    CHECK(!j.has_entry(ZX_POL_BAD_HANDLE));
}

void test_effective_action_inherits_nearest() {
    Job root;
    CHECK_EQ(root.set_policy_basic(ZX_POL_ABSOLUTE,
                                   {{ZX_POL_NEW_PROCESS, ZX_POL_ACTION_DENY,
                                     ZX_POL_OVERRIDE_ALLOW}}),
             ZX_OK);
    Job child(&root);
    CHECK_EQ(child.effective_action(ZX_POL_NEW_PROCESS), ZX_POL_ACTION_DENY);
    CHECK_EQ(child.effective_action(ZX_POL_NEW_CHANNEL),
             ZX_POL_ACTION_ALLOW); // unset anywhere defaults to ALLOW
}

// ------------------------------------------------------------------- W^X --

Job* make_wx_job(Job* parent, uint32_t action) {
    auto* j = new Job(parent);
    j->set_policy_basic(ZX_POL_ABSOLUTE,
                        {{ZX_POL_VMAR_WX, action, ZX_POL_OVERRIDE_ALLOW}});
    return j;
}

void test_wx_denied_by_policy() {
    Job root;
    Job* j = make_wx_job(&root, ZX_POL_ACTION_DENY);
    Vmar vmar(j);

    Vmo vmo;
    CHECK_EQ(Vmo::create(nullptr, 4096, ZX_VMO_FLAG_EXEC, &vmo), ZX_OK);
    CHECK_EQ(vmar.map(vmo, ZX_VM_PERM_READ | ZX_VM_PERM_WRITE |
                               ZX_VM_PERM_EXECUTE),
             ZX_ERR_ACCESS_DENIED);
    CHECK_EQ(vmar.mapping_count(), 0u);
    CHECK(!j->killed());
    delete j;
}

void test_wx_kill_action_kills_job() {
    Job root;
    Job* j = make_wx_job(&root, ZX_POL_ACTION_KILL);
    Vmar vmar(j);

    Vmo vmo;
    CHECK_EQ(Vmo::create(nullptr, 4096, ZX_VMO_FLAG_EXEC, &vmo), ZX_OK);
    CHECK_EQ(vmar.map(vmo, ZX_VM_PERM_WRITE | ZX_VM_PERM_EXECUTE),
             ZX_ERR_ACCESS_DENIED);
    CHECK(j->killed());
    delete j;
}

void test_wx_allowed_when_policy_allows() {
    Job root;
    Job* j = make_wx_job(&root, ZX_POL_ACTION_ALLOW);
    Vmar vmar(j);

    Vmo vmo;
    CHECK_EQ(Vmo::create(nullptr, 4096, ZX_VMO_FLAG_EXEC, &vmo), ZX_OK);
    CHECK_EQ(vmar.map(vmo, ZX_VM_PERM_READ | ZX_VM_PERM_WRITE |
                               ZX_VM_PERM_EXECUTE),
             ZX_OK);
    CHECK_EQ(vmar.mapping_count(), 1u);
    delete j;
}

void test_exec_mapping_requires_executable_vmo() {
    Job root; // no policies: everything allowed
    Vmar vmar(&root);

    Vmo vmo;
    CHECK_EQ(Vmo::create(nullptr, 4096, ZX_VMO_FLAG_NONE, &vmo), ZX_OK);
    CHECK_EQ(vmar.map(vmo, ZX_VM_PERM_READ | ZX_VM_PERM_EXECUTE),
             ZX_ERR_ACCESS_DENIED);
    CHECK_EQ(vmar.map(vmo, ZX_VM_PERM_READ | ZX_VM_PERM_WRITE), ZX_OK);
}

void test_new_vmo_policy_gates_exec_creation() {
    Job root;
    CHECK_EQ(root.set_policy_basic(ZX_POL_ABSOLUTE,
                                   {{ZX_POL_NEW_VMO, ZX_POL_ACTION_DENY,
                                     ZX_POL_OVERRIDE_ALLOW}}),
             ZX_OK);
    Vmo vmo;
    CHECK_EQ(Vmo::create(&root, 4096, ZX_VMO_FLAG_EXEC, &vmo),
             ZX_ERR_ACCESS_DENIED);
    CHECK_EQ(Vmo::create(&root, 4096, ZX_VMO_FLAG_NONE, &vmo), ZX_OK);
}

void test_ambient_mark_vmo_exec() {
    Job root;
    CHECK_EQ(root.set_policy_basic(
                 ZX_POL_ABSOLUTE,
                 {{ZX_POL_AMBIENT_MARK_VMO_EXEC, ZX_POL_ACTION_DENY,
                   ZX_POL_OVERRIDE_ALLOW}}),
             ZX_OK);
    Vmo vmo;
    CHECK_EQ(Vmo::create(nullptr, 4096, ZX_VMO_FLAG_NONE, &vmo), ZX_OK);
    // Illegal executable transition: ambient policy denies it.
    CHECK_EQ(vmo.replace_as_executable(&root), ZX_ERR_ACCESS_DENIED);
    CHECK(!vmo.executable());

    Job permissive;
    CHECK_EQ(vmo.replace_as_executable(&permissive), ZX_OK);
    CHECK(vmo.executable());
}

} // namespace

int main() {
    test_duplicate_requires_duplicate_right();
    test_duplicate_rejects_escalation();
    test_duplicate_attenuates();
    test_transfer_requires_transfer_right();
    test_transfer_rejects_escalation();
    test_transfer_consumes_source();
    test_bad_handle();

    test_override_deny_locks_subtree_absolute();
    test_override_deny_locks_subtree_relative();
    test_soft_deny_can_be_relaxed();
    test_absolute_rejects_duplicate_conditions();
    test_effective_action_inherits_nearest();

    test_wx_denied_by_policy();
    test_wx_kill_action_kills_job();
    test_wx_allowed_when_policy_allows();
    test_exec_mapping_requires_executable_vmo();
    test_new_vmo_policy_gates_exec_creation();
    test_ambient_mark_vmo_exec();

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
