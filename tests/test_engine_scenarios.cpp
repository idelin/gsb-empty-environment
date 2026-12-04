#include <vector>

#include "demo_schema.hpp"
#include "packet_builder.hpp"
#include "test_framework.hpp"

namespace rpc_tests {

using namespace gsb::rpc;
using namespace rpc_test;

RPC_TEST(engine_legal_full_session_ndr32_fragmented_then_ndr64) {
    RpcAuditor auditor;
    DemoSchema demo = install_demo(auditor);

    auditor.set_session(42);
    Uuid session_handle = Uuid::parse("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee");
    auditor.learn_context_handle(session_handle);  // bound to session 42

    // Bind negotiating NDR32 for the demo interface, context id 1.
    std::vector<std::uint8_t> bind32 =
        build_context_pdu(PduType::Bind, 1, {demo_context(1, NDR32_SYNTAX)});
    AuditReport bind_report = auditor.audit_pdu(bind32);
    RPC_CHECK(bind_report.alerts.empty());

    // HandleOp (opnum 5) carrying the session-bound 20-byte context handle.
    Wire handle_wire;
    handle_wire.u32(0)          // flags
        .u32(0)                 // context handle Attributes (reserved)
        .uuid(session_handle);  // handle UUID
    std::vector<std::uint8_t> handle_pdu =
        build_request_pdu(2, 1, 5, handle_wire.take());
    AuditReport handle_report = auditor.audit_pdu(handle_pdu);
    RPC_CHECK(handle_report.alerts.empty());

    // ArrayOp (opnum 1): legal conformant-varying Point array, transported as
    // two fragments whose reassembly must produce a clean NDR walk.
    Wire array_wire;
    array_wire.u32(7)  // struct tag
        .u32(3).u32(0).u32(2)  // MaxCount / Offset / ActualCount
        .u32(1).u32(2)
        .u32(3).u32(4);
    std::vector<std::uint8_t> array_body =
        build_request_body(1, 1, array_wire.take());
    std::vector<std::vector<std::uint8_t>> array_frags =
        split_body_fragments(PduType::Request, 3, array_body, 24);
    RPC_CHECK(array_frags.size() >= 2u);
    AuditReport array_report = audit_all(auditor, array_frags);
    RPC_CHECK(array_report.alerts.empty());

    // A fresh Bind negotiates NDR64 on the same context id (Bind replaces the
    // context table; only Alter_Context switching is flagged).
    std::vector<std::uint8_t> bind64 =
        build_context_pdu(PduType::Bind, 4, {demo_context(1, NDR64_SYNTAX)});
    AuditReport bind64_report = auditor.audit_pdu(bind64);
    RPC_CHECK(bind64_report.alerts.empty());

    Wire echo_wire(true);
    echo_wire.u32(11).u32(22);
    std::vector<std::uint8_t> echo_pdu =
        build_request_pdu(5, 1, 0, echo_wire.take());
    AuditReport echo_report = auditor.audit_pdu(echo_pdu);
    RPC_CHECK(echo_report.alerts.empty());

    auto context = auditor.contexts().find(1);
    RPC_CHECK(context != auditor.contexts().end());
    RPC_CHECK(context->second.transfer_syntax == NDR64_SYNTAX);
    (void)demo;
}

RPC_TEST(engine_pointer_cycle_detected_through_operation_binding) {
    RpcAuditor auditor;
    DemoSchema demo = install_demo(auditor);

    // GraphReq { FullPtr<Node> head } with Node { u32 id; FullPtr<Node> next }
    // Wire referent stream: root slot -> 1; Node1.next -> 2; Node2.next -> 1.
    Wire w;
    w.u32(1)   // head referent id
        .u32(10)  // Node1.id
        .u32(2)   // Node1.next referent
        .u32(20)  // Node2.id
        .u32(1);  // Node2.next -> back to referent 1 (cycle)
    std::vector<std::uint8_t> stub = w.take();

    AuditReport report = auditor.audit_request_stub(
        demo_interface_uuid(), 2, NdrSyntax::Ndr32, stub.data(), stub.size());
    RPC_CHECK_ALERT(report, AlertCode::PointerCycle);
    const Alert* cycle = find_alert(report, AlertCode::PointerCycle);
    RPC_CHECK(cycle != nullptr);
    RPC_CHECK(cycle->message.find("cycle") != std::string::npos);
    (void)demo;
}

RPC_TEST(engine_same_referent_id_cross_type_alias) {
    RpcAuditor auditor;
    DemoSchema demo = install_demo(auditor);

    // AliasReq { FullPtr<NodeA> a; FullPtr<NodeB> b }: both slots carry
    // Referent ID 1 although the pointee types differ.  NodeA payload is
    // emitted once by the deferred referent stream.
    Wire w;
    w.u32(1)       // a -> referent 1 (NodeA)
        .u32(1)    // b -> same referent 1 but NodeB
        .u32(0xAA) // NodeA.kind
        .u32(0xBB); // NodeA.value
    std::vector<std::uint8_t> stub = w.take();

    AuditReport report = auditor.audit_request_stub(
        demo_interface_uuid(), 3, NdrSyntax::Ndr32, stub.data(), stub.size());
    RPC_CHECK_ALERT(report, AlertCode::PointerAliasTypeMismatch);
    const Alert* alias = find_alert(report, AlertCode::PointerAliasTypeMismatch);
    RPC_CHECK(alias != nullptr);
    RPC_CHECK_EQ(alias->offset, 4u);  // second pointer slot
    RPC_CHECK(alias->message.find("NodeA") != std::string::npos);
    RPC_CHECK(alias->message.find("NodeB") != std::string::npos);
    (void)demo;
}

RPC_TEST(engine_dag_bomb_referent_node_budget) {
    AuditPolicy policy;
    policy.max_dag_nodes = 16;
    RpcAuditor auditor(policy);
    DemoSchema demo = install_demo(auditor);

    const std::uint32_t node_count = 64;
    Wire w;
    w.u32(node_count);  // conformant array MaxCount of FullPtr<Leaf>
    for (std::uint32_t i = 1; i <= node_count; ++i) w.u32(i);  // referent slots
    for (std::uint32_t i = 0; i < node_count; ++i) w.u32(i);    // Leaf payloads
    std::vector<std::uint8_t> stub = w.take();

    AuditReport report = auditor.audit_request_stub(
        demo_interface_uuid(), 4, NdrSyntax::Ndr32, stub.data(), stub.size());
    RPC_CHECK_ALERT(report, AlertCode::DagBombBudgetExceeded);
    (void)demo;
}

RPC_TEST(engine_context_handle_confusion_alerts) {
    RpcAuditor auditor;
    DemoSchema demo = install_demo(auditor);
    auditor.set_session(2);

    const Uuid other_session =
        Uuid::parse("11111111-2222-3333-4444-555555555555");
    auditor.learn_context_handle(other_session, /*session_id=*/1);
    const Uuid ghost = Uuid::parse("22222222-3333-4444-5555-666666666666");
    const Uuid mine = Uuid::parse("33333333-4444-5555-6666-777777777777");
    auditor.learn_context_handle(mine, /*session_id=*/2);

    // Reserved Attributes non-zero.
    Wire reserved_w;
    reserved_w.u32(0).u32(0x00000001).uuid(other_session);
    std::vector<std::uint8_t> reserved_stub = reserved_w.take();
    AuditReport r1 = auditor.audit_stub(demo.handle_req, NdrSyntax::Ndr32,
                                        reserved_stub.data(), reserved_stub.size());
    RPC_CHECK_ALERT(r1, AlertCode::ContextHandleReservedNonZero);

    // All-zero handle UUID.
    Wire zero_w;
    zero_w.u32(0).u32(0).pad(16, 0);
    std::vector<std::uint8_t> zero_stub = zero_w.take();
    AuditReport r2 = auditor.audit_stub(demo.handle_req, NdrSyntax::Ndr32,
                                        zero_stub.data(), zero_stub.size());
    RPC_CHECK_ALERT(r2, AlertCode::ContextHandleZeroUuid);

    // Handle issued to session 1 replayed inside session 2.
    Wire cross_w;
    cross_w.u32(0).u32(0).uuid(other_session);
    std::vector<std::uint8_t> cross_stub = cross_w.take();
    AuditReport r3 = auditor.audit_stub(demo.handle_req, NdrSyntax::Ndr32,
                                        cross_stub.data(), cross_stub.size());
    RPC_CHECK_ALERT(r3, AlertCode::ContextHandleCrossSession);
    const Alert* cross = find_alert(r3, AlertCode::ContextHandleCrossSession);
    RPC_CHECK(cross != nullptr);
    RPC_CHECK(cross->message.find("different session") != std::string::npos);

    // Never-issued / forged handle.
    Wire ghost_w;
    ghost_w.u32(0).u32(0).uuid(ghost);
    std::vector<std::uint8_t> ghost_stub = ghost_w.take();
    AuditReport r4 = auditor.audit_stub(demo.handle_req, NdrSyntax::Ndr32,
                                         ghost_stub.data(), ghost_stub.size());
    RPC_CHECK_ALERT(r4, AlertCode::ContextHandleCrossSession);

    // Handle legitimately bound to the current session passes.
    Wire mine_w;
    mine_w.u32(0).u32(0).uuid(mine);
    std::vector<std::uint8_t> mine_stub = mine_w.take();
    AuditReport r5 = auditor.audit_stub(demo.handle_req, NdrSyntax::Ndr32,
                                        mine_stub.data(), mine_stub.size());
    RPC_CHECK(r5.alerts.empty());
}

RPC_TEST(engine_blocked_high_risk_interface_opnum) {
    AuditPolicy policy;
    policy.block_operation(demo_interface_uuid(), 42, "DangerousOp blocklist");
    RpcAuditor auditor(policy);
    DemoSchema demo = install_demo(auditor);

    std::vector<std::uint8_t> bind =
        build_context_pdu(PduType::Bind, 1, {demo_context(1, NDR32_SYNTAX)});
    auditor.audit_pdu(bind);

    Wire echo_w;
    echo_w.u32(1).u32(2);
    std::vector<std::uint8_t> request =
        build_request_pdu(2, 1, 42, echo_w.take());
    AuditReport report = auditor.audit_pdu(request);

    RPC_CHECK_ALERT(report, AlertCode::BlockedInterfaceOpnum);
    const Alert* blocked = find_alert(report, AlertCode::BlockedInterfaceOpnum);
    RPC_CHECK(blocked != nullptr);
    RPC_CHECK(blocked->severity == Severity::Critical);
    RPC_CHECK_EQ(blocked->context_id, 1u);
    RPC_CHECK(blocked->message.find(demo_interface_string()) != std::string::npos);
    (void)demo;
}

RPC_TEST(engine_request_unknown_context_id) {
    RpcAuditor auditor;
    install_demo(auditor);

    Wire w;
    w.u32(0).u32(0);
    std::vector<std::uint8_t> request =
        build_request_pdu(1, /*cont_id=*/9, 0, w.take());
    AuditReport report = auditor.audit_pdu(request);
    RPC_CHECK_ALERT(report, AlertCode::UnknownContextId);
}

RPC_TEST(engine_capture_blob_legal_session_with_fragments) {
    RpcAuditor auditor;
    DemoSchema demo = install_demo(auditor);

    std::vector<std::vector<std::uint8_t>> pdus;
    pdus.push_back(build_context_pdu(PduType::Bind, 1,
                                     {demo_context(1, NDR32_SYNTAX)}));

    Wire array_w;
    array_w.u32(7)
        .u32(2).u32(0).u32(2)
        .u32(1).u32(2)
        .u32(3).u32(4);
    std::vector<std::uint8_t> body = build_request_body(1, 1, array_w.take());
    std::vector<std::vector<std::uint8_t>> frags =
        split_body_fragments(PduType::Request, 2, body, 20);
    pdus.insert(pdus.end(), frags.begin(), frags.end());

    std::vector<std::uint8_t> blob = concatenate(pdus);
    AuditReport report = auditor.audit_capture(blob);
    RPC_CHECK(report.alerts.empty());
    RPC_CHECK_EQ(report.fragment_count, 1u + frags.size());
    (void)demo;
}

RPC_TEST(engine_policy_knob_disables_interleave_strictness) {
    AuditPolicy policy;
    policy.strict_call_order = false;
    RpcAuditor auditor(policy);

    std::vector<std::uint8_t> body_a(30, 0x11);
    std::vector<std::uint8_t> c1(body_a.begin(), body_a.begin() + 15);
    std::vector<std::uint8_t> c2(body_a.begin() + 15, body_a.end());
    std::vector<std::uint8_t> a1 =
        build_fragment(PduType::Request, PFC_FIRST_FRAG, 1, c1);
    std::vector<std::uint8_t> other =
        build_fragment(PduType::Request,
                       PFC_FIRST_FRAG | PFC_LAST_FRAG, 2,
                       std::vector<std::uint8_t>(8, 0));
    std::vector<std::uint8_t> a2 =
        build_fragment(PduType::Request, PFC_LAST_FRAG, 1, c2);

    AuditReport report = audit_all(auditor, {a1, other, a2});
    RPC_CHECK(!has_alert(report, AlertCode::CallIdInterleave));
}

}  // namespace rpc_tests
