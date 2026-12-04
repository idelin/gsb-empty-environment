#include <vector>

#include "demo_schema.hpp"
#include "packet_builder.hpp"
#include "test_framework.hpp"

namespace rpc_tests {

using namespace gsb::rpc;
using namespace rpc_test;

RPC_TEST(ndr_legal_conformant_varying_array_passes) {
    RpcAuditor auditor;
    DemoSchema demo = install_demo(auditor);

    Wire w;
    w.u32(4)   // MaxCount
        .u32(0)   // Offset
        .u32(2)   // ActualCount
        .u32(1).u32(2)
        .u32(3).u32(4);
    std::vector<std::uint8_t> stub = w.take();

    AuditReport report =
        auditor.audit_stub(demo.point_cv, NdrSyntax::Ndr32, stub.data(),
                           stub.size(), "PointCV");
    RPC_CHECK(report.alerts.empty());
}

RPC_TEST(ndr_legal_conformant_array_and_string_and_padding) {
    RpcAuditor auditor;
    DemoSchema demo = install_demo(auditor);

    Wire array_w;
    array_w.u32(3).u32(10).u32(20).u32(30);
    std::vector<std::uint8_t> array_stub = array_w.take();
    AuditReport r1 = auditor.audit_stub(demo.u32_conf, NdrSyntax::Ndr32,
                                        array_stub.data(), array_stub.size());
    RPC_CHECK(r1.alerts.empty());

    // "hello\0": MaxCount=6 code units including terminator.
    Wire string_w;
    string_w.u32(6).raw(std::vector<std::uint8_t>{'h', 'e', 'l', 'l', 'o', 0});
    std::vector<std::uint8_t> string_stub = string_w.take();
    AuditReport r2 = auditor.audit_stub(demo.ascii_string, NdrSyntax::Ndr32,
                                        string_stub.data(), string_stub.size());
    RPC_CHECK(r2.alerts.empty());

    // u16 then 2 zero padding octets then u32.
    Wire pad_w;
    pad_w.u16(0x1234).align(4).u32(0xDEADBEEFu);
    std::vector<std::uint8_t> pad_stub = pad_w.take();
    AuditReport r3 = auditor.audit_stub(demo.pad_req, NdrSyntax::Ndr32,
                                        pad_stub.data(), pad_stub.size());
    RPC_CHECK(r3.alerts.empty());

    // NDR64 64-bit scalar with 8-byte alignment.
    const Type* qword = auditor.schema().uint64("qword");
    Wire q_w(true);
    q_w.u64(0x123456789abcdef0ULL);
    std::vector<std::uint8_t> q_stub = q_w.take();
    AuditReport r4 = auditor.audit_stub(qword, NdrSyntax::Ndr64,
                                        q_stub.data(), q_stub.size());
    RPC_CHECK(r4.alerts.empty());
}

RPC_TEST(ndr_count_product_wrap_32bit) {
    RpcAuditor auditor;
    DemoSchema demo = install_demo(auditor);

    // MaxCount = 2^28, BigPoint stride = 16 -> product = 2^32, wraps 32-bit.
    Wire w;
    w.u32(0x10000000u);
    std::vector<std::uint8_t> stub = w.take();

    AuditReport report =
        auditor.audit_stub(demo.big_conf, NdrSyntax::Ndr32, stub.data(),
                           stub.size());
    RPC_CHECK_ALERT(report, AlertCode::CountSizeWrap);
    RPC_CHECK_ALERT(report, AlertCode::BufferOverrun);
    const Alert* wrap = find_alert(report, AlertCode::CountSizeWrap);
    RPC_CHECK(wrap != nullptr);
    RPC_CHECK(wrap->message.find("32-bit") != std::string::npos);
    RPC_CHECK(wrap->message.find("wrapped 0") != std::string::npos);
}

RPC_TEST(ndr_count_product_wrap_64bit) {
    RpcAuditor auditor;
    DemoSchema demo = install_demo(auditor);

    // NDR64 count slot is 8 bytes: 2^60 * elem_size(16) = 2^64 -> wrap.
    Wire w(true);
    w.u64(0x1000000000000000ULL);
    std::vector<std::uint8_t> stub = w.take();

    AuditReport report =
        auditor.audit_stub(demo.big_conf, NdrSyntax::Ndr64, stub.data(),
                           stub.size());
    RPC_CHECK_ALERT(report, AlertCode::CountSizeWrap);
    const Alert* wrap = find_alert(report, AlertCode::CountSizeWrap);
    RPC_CHECK(wrap != nullptr);
    RPC_CHECK(wrap->message.find("64-bit") != std::string::npos);
}

RPC_TEST(ndr_offset_plus_actual_exceeds_max) {
    RpcAuditor auditor;
    DemoSchema demo = install_demo(auditor);

    Wire w;
    w.u32(4)   // MaxCount
        .u32(3)   // Offset
        .u32(3);  // ActualCount -> 3 + 3 = 6 > 4
    for (int i = 0; i < 3; ++i) w.u32(static_cast<std::uint32_t>(i)).u32(7);
    std::vector<std::uint8_t> stub = w.take();

    AuditReport report =
        auditor.audit_stub(demo.point_cv, NdrSyntax::Ndr32, stub.data(),
                           stub.size());
    RPC_CHECK_ALERT(report, AlertCode::ArrayBoundsViolation);
    const Alert* bounds = find_alert(report, AlertCode::ArrayBoundsViolation);
    RPC_CHECK(bounds != nullptr);
    RPC_CHECK(bounds->message.find("Offset=3") != std::string::npos);
    RPC_CHECK(bounds->message.find("ActualCount=3") != std::string::npos);
    RPC_CHECK(bounds->message.find("MaxCount=4") != std::string::npos);
}

RPC_TEST(ndr_array_exceeds_remaining_buffer) {
    RpcAuditor auditor;
    DemoSchema demo = install_demo(auditor);

    Wire w;
    w.u32(10)  // MaxCount claims 10 u32 elements
        .u32(1).u32(2);  // only 2 elements present
    std::vector<std::uint8_t> stub = w.take();

    AuditReport report =
        auditor.audit_stub(demo.u32_conf, NdrSyntax::Ndr32, stub.data(),
                           stub.size());
    RPC_CHECK_ALERT(report, AlertCode::BufferOverrun);
}

RPC_TEST(ndr_string_missing_terminator) {
    RpcAuditor auditor;
    DemoSchema demo = install_demo(auditor);

    Wire w;
    w.u32(5).raw(std::vector<std::uint8_t>{'h', 'e', 'l', 'l', 'o'});
    std::vector<std::uint8_t> stub = w.take();

    AuditReport report =
        auditor.audit_stub(demo.ascii_string, NdrSyntax::Ndr32, stub.data(),
                           stub.size());
    RPC_CHECK_ALERT(report, AlertCode::StringMissingTerminator);
    const Alert* term = find_alert(report, AlertCode::StringMissingTerminator);
    RPC_CHECK(term != nullptr);
    RPC_CHECK_EQ(term->offset, 8u);  // terminator candidate offset

    Wire zero_w;
    zero_w.u32(0);
    std::vector<std::uint8_t> zero_stub = zero_w.take();
    AuditReport r2 = auditor.audit_stub(demo.ascii_string, NdrSyntax::Ndr32,
                                        zero_stub.data(), zero_stub.size());
    RPC_CHECK_ALERT(r2, AlertCode::StringMissingTerminator);
}

RPC_TEST(ndr_nonzero_alignment_padding_flagged) {
    RpcAuditor auditor;
    DemoSchema demo = install_demo(auditor);

    Wire w;
    w.u16(0x1234)
        .u8(0xAA)   // padding octet (offsets 2,3)
        .u8(0xAA)
        .u32(0x11223344u);
    std::vector<std::uint8_t> stub = w.take();

    AuditReport report =
        auditor.audit_stub(demo.pad_req, NdrSyntax::Ndr32, stub.data(),
                           stub.size());
    RPC_CHECK_ALERT(report, AlertCode::AlignmentPaddingNonZero);
    const Alert* pad = find_alert(report, AlertCode::AlignmentPaddingNonZero);
    RPC_CHECK(pad != nullptr);
    RPC_CHECK_EQ(pad->offset, 2u);
}

RPC_TEST(ndr_trailing_bytes_flagged) {
    RpcAuditor auditor;
    DemoSchema demo = install_demo(auditor);

    Wire w;
    w.u32(1).u8(0xEE);  // one trailing byte after the root struct
    std::vector<std::uint8_t> stub = w.take();

    AuditReport report =
        auditor.audit_stub(demo.trail_req, NdrSyntax::Ndr32, stub.data(),
                           stub.size());
    RPC_CHECK_ALERT(report, AlertCode::TrailingBytes);
    const Alert* trail = find_alert(report, AlertCode::TrailingBytes);
    RPC_CHECK(trail != nullptr);
    RPC_CHECK_EQ(trail->offset, 4u);

    Wire clean;
    clean.u32(1);
    std::vector<std::uint8_t> clean_stub = clean.take();
    AuditReport r2 = auditor.audit_stub(demo.trail_req, NdrSyntax::Ndr32,
                                        clean_stub.data(), clean_stub.size());
    RPC_CHECK(r2.alerts.empty());
}

RPC_TEST(ndr_union_discriminant_validation) {
    RpcAuditor auditor;
    DemoSchema demo = install_demo(auditor);

    Wire bad;
    bad.u32(99);  // no arm for 99 and no default
    std::vector<std::uint8_t> bad_stub = bad.take();
    AuditReport r1 = auditor.audit_stub(demo.union_body, NdrSyntax::Ndr32,
                                        bad_stub.data(), bad_stub.size());
    RPC_CHECK_ALERT(r1, AlertCode::BadDiscriminant);
    const Alert* disc = find_alert(r1, AlertCode::BadDiscriminant);
    RPC_CHECK(disc != nullptr);
    RPC_CHECK_EQ(disc->offset, 0u);

    Wire scalar_arm;
    scalar_arm.u32(0).u32(7);  // tag=0 -> scalar arm
    std::vector<std::uint8_t> s_stub = scalar_arm.take();
    AuditReport r2 = auditor.audit_stub(demo.union_body, NdrSyntax::Ndr32,
                                        s_stub.data(), s_stub.size());
    RPC_CHECK(r2.alerts.empty());

    Wire pair_arm;
    pair_arm.u32(1).u32(10).u32(20);  // tag=1 -> Pair arm
    std::vector<std::uint8_t> p_stub = pair_arm.take();
    AuditReport r3 = auditor.audit_stub(demo.union_body, NdrSyntax::Ndr32,
                                        p_stub.data(), p_stub.size());
    RPC_CHECK(r3.alerts.empty());
}

RPC_TEST(ndr_illegal_enum_value) {
    RpcAuditor auditor;
    DemoSchema demo = install_demo(auditor);

    Wire w;
    w.u32(9);
    std::vector<std::uint8_t> stub = w.take();
    AuditReport report =
        auditor.audit_stub(demo.color_enum, NdrSyntax::Ndr32, stub.data(),
                           stub.size());
    RPC_CHECK_ALERT(report, AlertCode::InvalidEnumValue);
}

RPC_TEST(ndr64_pointer_slots_and_alignment_walk) {
    RpcAuditor auditor;
    DemoSchema demo = install_demo(auditor);

    // Same 1->2->1 cycle as the NDR32 graph test but with 8-byte referent
    // slots and 4-byte inter-field alignment padding.
    Wire w(true);
    w.u64(1)       // GraphReq.head referent
        .u32(10)   // Node1.id
        .align(8)  // padding before 8-byte next pointer
        .u64(2)    // Node1.next
        .u32(20)   // Node2.id
        .align(8)  // padding
        .u64(1);   // Node2.next -> back to referent 1
    std::vector<std::uint8_t> stub = w.take();

    AuditReport report =
        auditor.audit_stub(demo.graph_req, NdrSyntax::Ndr64, stub.data(),
                           stub.size());
    RPC_CHECK_ALERT(report, AlertCode::PointerCycle);
    RPC_CHECK(!has_alert(report, AlertCode::AlignmentPaddingNonZero));
}

}  // namespace rpc_tests
