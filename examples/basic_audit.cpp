// Embedding example for gsb_rpc_audit.  Demonstrates schema registration,
// direct NDR stub auditing and a stateful PDU session with a blocklist.
// Build via the project CMake target `basic_audit`.
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "gsb/rpc_audit.hpp"

using namespace gsb::rpc;

namespace {

struct ByteWriter {
    std::vector<std::uint8_t> bytes;
    bool little = true;

    ByteWriter& u8(std::uint8_t value) {
        bytes.push_back(value);
        return *this;
    }
    ByteWriter& u16(std::uint16_t value) {
        if (little) {
            bytes.push_back(static_cast<std::uint8_t>(value & 0xff));
            bytes.push_back(static_cast<std::uint8_t>((value >> 8) & 0xff));
        } else {
            bytes.push_back(static_cast<std::uint8_t>((value >> 8) & 0xff));
            bytes.push_back(static_cast<std::uint8_t>(value & 0xff));
        }
        return *this;
    }
    ByteWriter& u32(std::uint32_t value) {
        for (int i = 0; i < 4; ++i) {
            const int shift = little ? 8 * i : 24 - 8 * i;
            bytes.push_back(static_cast<std::uint8_t>((value >> shift) & 0xff));
        }
        return *this;
    }
    ByteWriter& uuid(const Uuid& value) {
        bytes.insert(bytes.end(), value.bytes.begin(), value.bytes.end());
        return *this;
    }
};

std::vector<std::uint8_t> pdu_header(PduType ptype, std::uint8_t flags,
                                    std::uint32_t call_id,
                                    std::uint16_t frag_length,
                                    std::uint16_t auth_length = 0) {
    ByteWriter w;
    w.u8(5).u8(0).u8(static_cast<std::uint8_t>(ptype)).u8(flags);
    w.u8(0x10).u8(0).u8(0).u8(0);  // packed_drep: little-endian
    w.u16(frag_length).u16(auth_length).u32(call_id);
    return w.bytes;
}

std::vector<std::uint8_t> bind_body(const Uuid& interface) {
    ByteWriter w;
    w.u16(5840).u16(5840).u32(1);          // max xmit/recv, assoc group
    w.u16(1).u16(0);                       // one context element
    w.u16(1).u8(1).u8(0);                  // cont_id=1, one transfer syntax
    w.uuid(interface).u32(1);             // abstract syntax + version
    w.uuid(NDR32_SYNTAX).u32(2);           // NDR32 transfer syntax + version
    return w.bytes;
}

void print_report(const char* title, const AuditReport& report) {
    std::printf("== %s: %zu alert(s), clean=%s\n", title, report.alerts.size(),
                report.clean() ? "yes" : "no");
    for (const Alert& alert : report.alerts) {
        std::printf("   [%-8s %-28s] offset=%llu %s\n",
                     severity_name(alert.severity), alert.code_name.c_str(),
                     static_cast<unsigned long long>(alert.offset),
                     alert.message.c_str());
    }
}

}  // namespace

int main() {
    const Uuid interface_uuid = Uuid::parse("aaaaaaaa-1111-2222-3333-444444444444");

    AuditPolicy policy;
    policy.block_operation(interface_uuid, 7, "high-risk admin RPC opnum");
    RpcAuditor auditor(policy);

    NdrSchema& schema = auditor.schema();
    const Type* row = schema.structure("Row", {
        NdrSchema::field("id", schema.uint32("id")),
        NdrSchema::field("value", schema.uint32("value")),
    });
    const Type* rows = schema.conformant_array(row, "Rows");
    const Type* query = schema.structure("QueryReq", {
        NdrSchema::field("kind", schema.uint32("kind")),
        NdrSchema::field("rows", rows),
    });
    auditor.register_operation(interface_uuid, 1, query, nullptr, "Query");
    auditor.register_operation(interface_uuid, 7, query, nullptr, "Admin");

    // Attack: kind=0, MaxCount=2^29 with 8-byte Row stride -> product wraps
    // the 32-bit size arithmetic (2^29 * 8 = 2^32).
    ByteWriter attack;
    attack.u32(0).u32(0x20000000u);
    AuditReport attack_report = auditor.audit_stub(
        query, NdrSyntax::Ndr32, attack.bytes.data(), attack.bytes.size());
    print_report("malicious Query stub (size wrap)", attack_report);

    // Legal: MaxCount=2 followed by two Row records.
    ByteWriter legal;
    legal.u32(1).u32(2).u32(1).u32(10).u32(2).u32(20);
    AuditReport legal_report = auditor.audit_stub(
        query, NdrSyntax::Ndr32, legal.bytes.data(), legal.bytes.size());
    print_report("legal Query stub", legal_report);

    // Stateful PDU session: Bind NDR32, then a blocked opnum=7 request.
    std::vector<std::uint8_t> bind = bind_body(interface_uuid);
    std::vector<std::uint8_t> bind_pdu =
        pdu_header(PduType::Bind, PFC_FIRST_FRAG | PFC_LAST_FRAG, 1,
                   static_cast<std::uint16_t>(16 + bind.size()));
    bind_pdu.insert(bind_pdu.end(), bind.begin(), bind.end());
    print_report("Bind PDU", auditor.audit_pdu(bind_pdu));

    ByteWriter request_body;
    request_body.u32(0x1000)   // alloc_hint
        .u16(1)                // p_cont_id
        .u16(7);               // opnum = blocked admin operation
    request_body.bytes.insert(request_body.bytes.end(), legal.bytes.begin(),
                              legal.bytes.end());
    std::vector<std::uint8_t> request_pdu =
        pdu_header(PduType::Request, PFC_FIRST_FRAG | PFC_LAST_FRAG, 2,
                   static_cast<std::uint16_t>(16 + request_body.bytes.size()));
    request_pdu.insert(request_pdu.end(), request_body.bytes.begin(),
                       request_body.bytes.end());
    print_report("blocked Request PDU (opnum 7)", auditor.audit_pdu(request_pdu));

    std::printf("\nEmbedding smoke demo finished.\n");
    return 0;
}
