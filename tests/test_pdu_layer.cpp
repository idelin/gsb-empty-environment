#include <vector>

#include "demo_schema.hpp"
#include "packet_builder.hpp"
#include "test_framework.hpp"

namespace rpc_tests {

using namespace gsb::rpc;
using namespace rpc_test;

RPC_TEST(pdu_legal_bind_populates_context_table) {
    RpcAuditor auditor;
    std::vector<ContextSpec> contexts{demo_context(1, NDR32_SYNTAX)};
    std::vector<std::uint8_t> bind =
        build_context_pdu(PduType::Bind, 1, contexts);

    AuditReport report = auditor.audit_pdu(bind);
    RPC_CHECK(report.alerts.empty());
    RPC_CHECK_EQ(report.pdu_count, 1u);
    RPC_CHECK_EQ(report.fragment_count, 1u);

    const auto& table = auditor.contexts();
    RPC_CHECK_EQ(table.size(), 1u);
    auto it = table.find(1);
    RPC_CHECK(it != table.end());
    RPC_CHECK(it->second.abstract_syntax == demo_interface_uuid());
    RPC_CHECK(it->second.transfer_syntax == NDR32_SYNTAX);
}

RPC_TEST(pdu_truncated_header_and_bad_version) {
    RpcAuditor auditor;

    std::vector<std::uint8_t> short_pdu(10, 0x05);
    AuditReport r1 = auditor.audit_pdu(short_pdu);
    RPC_CHECK_ALERT(r1, AlertCode::PduTruncated);

    std::vector<std::uint8_t> bad_version =
        build_rpc_header(PduType::Bind,
                         PFC_FIRST_FRAG | PFC_LAST_FRAG, 3, 16, 0);
    bad_version[0] = 4;  // rpc_vers != 5
    AuditReport r2 = auditor.audit_pdu(bad_version);
    RPC_CHECK_ALERT(r2, AlertCode::BadRpcVersion);

    std::vector<std::uint8_t> bad_minor =
        build_rpc_header(PduType::Bind,
                          PFC_FIRST_FRAG | PFC_LAST_FRAG, 4, 16, 0);
    bad_minor[1] = 1;  // rpc_vers_minor != 0
    AuditReport r3 = auditor.audit_pdu(bad_minor);
    RPC_CHECK_ALERT(r3, AlertCode::BadRpcMinorVersion);
}

RPC_TEST(pdu_frag_length_underflow_blocked) {
    RpcAuditor auditor;

    // frag_length(20) < 16 + auth_length(8) = 24: header/auth overlap.
    std::vector<std::uint8_t> pdu =
        build_rpc_header(PduType::Request,
                         PFC_FIRST_FRAG | PFC_LAST_FRAG, 7, 20, 8);
    pdu.insert(pdu.end(), 4, 0x00);  // total captured bytes == frag_length
    AuditReport report = auditor.audit_pdu(pdu);
    RPC_CHECK_ALERT(report, AlertCode::FragLengthUnderflow);
    const Alert* alert = find_alert(report, AlertCode::FragLengthUnderflow);
    RPC_CHECK(alert != nullptr);
    RPC_CHECK_EQ(alert->offset, 8u);  // frag_length field offset

    // Degenerate frag_length smaller than the fixed header itself.
    std::vector<std::uint8_t> tiny =
        build_rpc_header(PduType::Request,
                         PFC_FIRST_FRAG | PFC_LAST_FRAG, 8, 16, 1);
    AuditReport r2 = auditor.audit_pdu(tiny);
    RPC_CHECK_ALERT(r2, AlertCode::FragLengthUnderflow);
}

RPC_TEST(pdu_declared_length_exceeds_capture) {
    RpcAuditor auditor;
    std::vector<std::uint8_t> stub{1, 2, 3, 4, 5, 6, 7, 8};
    std::vector<std::uint8_t> pdu =
        build_request_pdu(7, 1, 0, stub);
    pdu.resize(20);  // keep only header + 4 body bytes
    AuditReport report = auditor.audit_pdu(pdu);
    RPC_CHECK_ALERT(report, AlertCode::FragLengthExceedsBuffer);
}

RPC_TEST(pdu_packed_drep_mutation_between_fragments) {
    RpcAuditor auditor;
    std::vector<std::uint8_t> body(20, 0x5a);
    std::vector<std::uint8_t> chunk1(body.begin(), body.begin() + 10);
    std::vector<std::uint8_t> chunk2(body.begin() + 10, body.end());

    std::vector<std::uint8_t> f1 =
        build_fragment(PduType::Request, PFC_FIRST_FRAG, 100, chunk1,
                        nullptr, 0, 0x10, true);
    // Second fragment claims big-endian packed_drep -> wire field layout
    // changes mid-call; the reassembler must flag the mutation.
    std::vector<std::uint8_t> f2 =
        build_fragment(PduType::Request, PFC_LAST_FRAG, 100, chunk2,
                        nullptr, 0, 0x00, false);

    AuditReport report = audit_all(auditor, {f1, f2});
    RPC_CHECK_ALERT(report, AlertCode::PackedDrepMutation);
    const Alert* alert = find_alert(report, AlertCode::PackedDrepMutation);
    RPC_CHECK(alert != nullptr);
    RPC_CHECK_EQ(alert->offset, 4u);  // packed_drep offset
}

RPC_TEST(pdu_call_id_interleave_smuggling) {
    RpcAuditor auditor;
    std::vector<std::uint8_t> body_a(30, 0x11);
    std::vector<std::uint8_t> chunk_a1(body_a.begin(), body_a.begin() + 15);
    std::vector<std::uint8_t> chunk_a2(body_a.begin() + 15, body_a.end());

    std::vector<std::uint8_t> a1 =
        build_fragment(PduType::Request, PFC_FIRST_FRAG, 1, chunk_a1);
    // Interleaved standalone call_id=2 (the smuggled call).
    std::vector<std::uint8_t> smuggled =
        build_request_pdu(2, 1, 99, std::vector<std::uint8_t>{0x00, 0x00, 0x00, 0x00});
    std::vector<std::uint8_t> a2 =
        build_fragment(PduType::Request, PFC_LAST_FRAG, 1, chunk_a2);

    AuditReport report = audit_all(auditor, {a1, smuggled, a2});
    RPC_CHECK_ALERT(report, AlertCode::CallIdInterleave);
    const Alert* alert = find_alert(report, AlertCode::CallIdInterleave);
    RPC_CHECK(alert != nullptr);
    RPC_CHECK_EQ(alert->call_id, 2u);
    RPC_CHECK_EQ(alert->offset, 12u);  // call_id field offset
}

RPC_TEST(pdu_fragment_without_first_flag) {
    RpcAuditor auditor;
    std::vector<std::uint8_t> chunk(8, 0x01);
    std::vector<std::uint8_t> lone_last =
        build_fragment(PduType::Request, PFC_LAST_FRAG, 5, chunk);
    AuditReport report = auditor.audit_pdu(lone_last);
    RPC_CHECK_ALERT(report, AlertCode::FragmentWithoutFirst);
}

RPC_TEST(pdu_call_id_reuse_after_completion) {
    RpcAuditor auditor;
    std::vector<std::uint8_t> chunk(8, 0x02);
    std::vector<std::uint8_t> first =
        build_fragment(PduType::Request,
                       PFC_FIRST_FRAG | PFC_LAST_FRAG, 9, chunk);
    std::vector<std::uint8_t> reused =
        build_fragment(PduType::Request,
                       PFC_FIRST_FRAG | PFC_LAST_FRAG, 9, chunk);
    AuditReport report = audit_all(auditor, {first, reused});
    RPC_CHECK_ALERT(report, AlertCode::CallIdReuse);
}

RPC_TEST(pdu_reassembly_budget_enforced) {
    AuditPolicy policy;
    policy.max_reassembly_bytes = 32;
    RpcAuditor auditor(policy);

    std::vector<std::uint8_t> body(100, 0x41);
    std::vector<std::vector<std::uint8_t>> fragments =
        split_body_fragments(PduType::Request, 42, body, 30);
    RPC_CHECK_EQ(fragments.size(), 4u);

    AuditReport report = audit_all(auditor, fragments);
    RPC_CHECK_ALERT(report, AlertCode::ReassemblyBudgetExceeded);
}

RPC_TEST(pdu_auth_downgrade_privacy_to_none_with_syntax_switch) {
    RpcAuditor auditor;

    std::vector<std::uint8_t> privacy =
        build_auth_verifier(/*auth_type=*/0x0a, /*auth_level=*/6,
                            /*context_id=*/0x100);
    std::vector<std::uint8_t> bind =
        build_context_pdu(PduType::Bind, 1,
                          {demo_context(1, NDR32_SYNTAX)}, &privacy);

    std::vector<std::uint8_t> none =
        build_auth_verifier(0x0a, /*auth_level=*/1, 0x100);
    std::vector<std::uint8_t> alter =
        build_context_pdu(PduType::AlterContext, 2,
                          {demo_context(1, NDR64_SYNTAX)}, &none);

    AuditReport report = audit_all(auditor, {bind, alter});
    RPC_CHECK_ALERT(report, AlertCode::AuthDowngrade);
    RPC_CHECK_ALERT(report, AlertCode::AlterContextSyntaxSwitch);

    const Alert* downgrade = find_alert(report, AlertCode::AuthDowngrade);
    RPC_CHECK(downgrade != nullptr);
    RPC_CHECK(downgrade->message.find("6") != std::string::npos);
    RPC_CHECK(downgrade->message.find("1") != std::string::npos);

    auto it = auditor.contexts().find(1);
    RPC_CHECK(it != auditor.contexts().end());
    RPC_CHECK(it->second.transfer_syntax == NDR64_SYNTAX);
    RPC_CHECK(it->second.altered);
}

RPC_TEST(pdu_auth_level_mismatch_across_fragments) {
    RpcAuditor auditor;
    std::vector<std::uint8_t> body(24, 0x09);
    std::vector<std::uint8_t> chunk1(body.begin(), body.begin() + 12);
    std::vector<std::uint8_t> chunk2(body.begin() + 12, body.end());
    std::vector<std::uint8_t> level_privacy = build_auth_verifier(1, 6, 1);
    std::vector<std::uint8_t> level_call = build_auth_verifier(1, 4, 1);

    std::vector<std::uint8_t> f1 =
        build_fragment(PduType::Request, PFC_FIRST_FRAG, 77, chunk1,
                        &level_privacy);
    std::vector<std::uint8_t> f2 =
        build_fragment(PduType::Request, PFC_LAST_FRAG, 77, chunk2,
                        &level_call);

    AuditReport report = audit_all(auditor, {f1, f2});
    RPC_CHECK_ALERT(report, AlertCode::AuthLevelFragmentMismatch);
}

RPC_TEST(pdu_capture_stream_split_by_frag_length) {
    RpcAuditor auditor;
    std::vector<std::uint8_t> bind =
        build_context_pdu(PduType::Bind, 1,
                          {demo_context(1, NDR32_SYNTAX)});
    Wire stub_wire;
    stub_wire.u32(1).u32(2);
    std::vector<std::uint8_t> request =
        build_request_pdu(2, 1, 0, stub_wire.take());
    std::vector<std::uint8_t> blob = concatenate({bind, request});

    AuditReport report = auditor.audit_capture(blob);
    RPC_CHECK_EQ(report.fragment_count, 2u);
    RPC_CHECK_EQ(auditor.contexts().size(), 1u);
}

RPC_TEST(pdu_truncated_declared_length_with_auth_is_bounds_safe) {
    RpcAuditor auditor;

    // Regression for a heap over-read: declared frag_length far beyond the
    // captured buffer with auth_length set and the verifier unreachable.
    // The reassembler must clamp every copied range to the actual bytes.
    std::vector<std::uint8_t> pdu =
        build_rpc_header(PduType::Request,
                         PFC_FIRST_FRAG | PFC_LAST_FRAG, 88,
                         /*frag_length=*/200, /*auth_length=*/16);
    pdu.insert(pdu.end(), 12, 0x7e);  // only 28 bytes captured total
    AuditReport r1 = auditor.audit_pdu(pdu);
    RPC_CHECK_ALERT(r1, AlertCode::FragLengthExceedsBuffer);
    RPC_CHECK_ALERT(r1, AlertCode::AuthVerifierTruncated);

    // Variant where the 8-byte sec_trailer common header is reachable inside
    // the truncated capture even though the declared fragment is longer.
    std::vector<std::uint8_t> chunk(44, 0x33);
    std::vector<std::uint8_t> verifier =
        build_auth_verifier(0x0a, 6, 0x42, 0, 0,
                            std::vector<std::uint8_t>(32, 0x55));
    std::vector<std::uint8_t> full =
        build_fragment(PduType::Request,
                       PFC_FIRST_FRAG | PFC_LAST_FRAG, 89, chunk, &verifier);
    RPC_CHECK_EQ(full.size(), 16u + 44u + 40u);  // 100 bytes declared
    full.resize(80);                            // truncate auth token tail
    AuditReport r2 = auditor.audit_pdu(full);
    RPC_CHECK_ALERT(r2, AlertCode::FragLengthExceedsBuffer);
    const Alert* downgrade = find_alert(r2, AlertCode::AuthDowngrade);
    RPC_CHECK(downgrade == nullptr);  // single fragment, peak tracks level 6
}

RPC_TEST(pdu_response_fault_and_bind_ack_types_recognized) {
    RpcAuditor auditor;
    std::vector<std::uint8_t> chunk(16, 0x00);

    std::vector<std::uint8_t> bind_ack =
        build_fragment(PduType::BindAck,
                       PFC_FIRST_FRAG | PFC_LAST_FRAG, 11, chunk);
    AuditReport r1 = auditor.audit_pdu(bind_ack);
    RPC_CHECK(!has_alert(r1, AlertCode::UnknownPtype));
    RPC_CHECK_EQ(r1.pdu_count, 1u);
    RPC_CHECK_EQ(std::string(pdu_type_name(PduType::BindAck)),
                 std::string("Bind_Ack"));

    std::vector<std::uint8_t> fault =
        build_fragment(PduType::Fault,
                       PFC_FIRST_FRAG | PFC_LAST_FRAG, 12, chunk);
    AuditReport r2 = auditor.audit_pdu(fault);
    RPC_CHECK(!has_alert(r2, AlertCode::UnknownPtype));
    RPC_CHECK_EQ(r2.pdu_count, 1u);
    RPC_CHECK_EQ(std::string(pdu_type_name(PduType::Fault)),
                 std::string("Fault"));

    std::vector<std::uint8_t> response =
        build_fragment(PduType::Response,
                       PFC_FIRST_FRAG | PFC_LAST_FRAG, 13, chunk);
    AuditReport r3 = auditor.audit_pdu(response);
    RPC_CHECK(!has_alert(r3, AlertCode::UnknownPtype));
    RPC_CHECK_EQ(r3.pdu_count, 1u);
}

}  // namespace rpc_tests
