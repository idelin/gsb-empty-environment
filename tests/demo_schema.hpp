#pragma once

#include "gsb/rpc_audit.hpp"
#include "packet_builder.hpp"

namespace rpc_test {

using namespace gsb::rpc;

inline const char* demo_interface_string() {
    return "12345678-1234-4567-89ab-cdef01234567";
}

inline gsb::rpc::Uuid demo_interface_uuid() {
    return gsb::rpc::Uuid::parse(demo_interface_string());
}

struct DemoSchema {
    const gsb::rpc::Type* echo_req = nullptr;
    const gsb::rpc::Type* point = nullptr;
    const gsb::rpc::Type* point_cv = nullptr;
    const gsb::rpc::Type* array_req = nullptr;
    const gsb::rpc::Type* big_point = nullptr;
    const gsb::rpc::Type* big_conf = nullptr;
    const gsb::rpc::Type* u32_conf = nullptr;
    const gsb::rpc::Type* ascii_string = nullptr;
    const gsb::rpc::Type* node = nullptr;
    const gsb::rpc::Type* graph_req = nullptr;
    const gsb::rpc::Type* node_a = nullptr;
    const gsb::rpc::Type* node_b = nullptr;
    const gsb::rpc::Type* alias_req = nullptr;
    const gsb::rpc::Type* leaf = nullptr;
    const gsb::rpc::Type* bomb_req = nullptr;
    const gsb::rpc::Type* handle_req = nullptr;
    const gsb::rpc::Type* union_body = nullptr;
    const gsb::rpc::Type* pad_req = nullptr;
    const gsb::rpc::Type* trail_req = nullptr;
    const gsb::rpc::Type* color_enum = nullptr;
};

inline DemoSchema build_demo_schema(gsb::rpc::NdrSchema& schema) {
    using namespace gsb::rpc;
    DemoSchema demo;

    demo.echo_req = schema.structure("EchoReq", {
        NdrSchema::field("seq", schema.uint32("seq")),
        NdrSchema::field("value", schema.uint32("value")),
    });

    demo.point = schema.structure("Point", {
        NdrSchema::field("x", schema.int32("x")),
        NdrSchema::field("y", schema.int32("y")),
    });
    demo.point_cv =
        schema.conformant_varying_array(demo.point, "PointConformantVarying");
    demo.array_req = schema.structure("ArrayReq", {
        NdrSchema::field("tag", schema.uint32("tag")),
        NdrSchema::field("points", demo.point_cv),
    });

    demo.big_point = schema.structure("BigPoint", {
        NdrSchema::field("a", schema.uint32("a")),
        NdrSchema::field("b", schema.uint32("b")),
        NdrSchema::field("c", schema.uint32("c")),
        NdrSchema::field("d", schema.uint32("d")),
    });
    demo.big_conf = schema.conformant_array(demo.big_point, "BigPointConformant");
    demo.u32_conf = schema.conformant_array(schema.uint32("u32"), "U32Conformant");
    demo.ascii_string = schema.string8("CString");

    // Recursive Full-Pointer node: Node { uint32 id; FullPtr<Node> next; }.
    Type* node = schema.store(std::make_unique<Type>());
    node->kind = TypeKind::Struct;
    node->name = "Node";
    const Type* node_next = schema.full_pointer(node, "NodeNextPtr");
    node->fields = {
        NdrSchema::field("id", schema.uint32("id")),
        NdrSchema::field("next", node_next),
    };
    demo.node = node;
    demo.graph_req = schema.structure("GraphReq", {
        NdrSchema::field("head", schema.full_pointer(node, "NodeHeadPtr")),
    });

    demo.node_a = schema.structure("NodeA", {
        NdrSchema::field("kind", schema.uint32("kind")),
        NdrSchema::field("value", schema.uint32("value")),
    });
    demo.node_b = schema.structure("NodeB", {
        NdrSchema::field("x", schema.uint32("x")),
        NdrSchema::field("y", schema.uint32("y")),
        NdrSchema::field("z", schema.uint32("z")),
    });
    demo.alias_req = schema.structure("AliasReq", {
        NdrSchema::field("a", schema.full_pointer(demo.node_a, "PtrA")),
        NdrSchema::field("b", schema.full_pointer(demo.node_b, "PtrB")),
    });

    demo.leaf = schema.structure("Leaf", {
        NdrSchema::field("value", schema.uint32("value")),
    });
    const Type* leaf_ptr_array =
        schema.conformant_array(schema.full_pointer(demo.leaf, "LeafPtr"),
                                "LeafPtrConformant");
    demo.bomb_req = schema.structure("BombReq", {
        NdrSchema::field("items", leaf_ptr_array),
    });

    demo.handle_req = schema.structure("HandleReq", {
        NdrSchema::field("flags", schema.uint32("flags")),
        NdrSchema::field("handle", schema.context_handle("RpcContextHandle")),
    });

    const Type* arm_u32 = schema.uint32("disc0_value");
    const Type* arm_pair = schema.structure("Pair", {
        NdrSchema::field("first", schema.uint32("first")),
        NdrSchema::field("second", schema.uint32("second")),
    });
    demo.union_body = schema.union_type(
        "TagUnion",
        {NdrSchema::arm(0, arm_u32, "scalar"),
         NdrSchema::arm(1, arm_pair, "pair")},
        4, 0, false);

    demo.pad_req = schema.structure("PadReq", {
        NdrSchema::field("a", schema.uint16("a")),
        NdrSchema::field("b", schema.uint32("b")),
    });
    demo.trail_req = schema.structure("TrailReq", {
        NdrSchema::field("x", schema.uint32("x")),
    });

    demo.color_enum =
        schema.enumeration("Color", {0, 1, 2, 3}, 4);
    return demo;
}

inline DemoSchema install_demo(RpcAuditor& auditor) {
    DemoSchema demo = build_demo_schema(auditor.schema());
    const Uuid iface = demo_interface_uuid();
    auditor.register_operation(iface, 0, demo.echo_req, nullptr, "Echo");
    auditor.register_operation(iface, 1, demo.array_req, nullptr, "ArrayOp");
    auditor.register_operation(iface, 2, demo.graph_req, nullptr, "GraphOp");
    auditor.register_operation(iface, 3, demo.alias_req, nullptr, "AliasOp");
    auditor.register_operation(iface, 4, demo.bomb_req, nullptr, "BombOp");
    auditor.register_operation(iface, 5, demo.handle_req, nullptr, "HandleOp");
    auditor.register_operation(iface, 6, demo.union_body, nullptr, "UnionOp");
    auditor.register_operation(iface, 7, demo.pad_req, nullptr, "PadOp");
    auditor.register_operation(iface, 8, demo.trail_req, nullptr, "TrailOp");
    auditor.register_operation(iface, 42, demo.echo_req, nullptr, "DangerousOp");
    return demo;
}

inline gsb::rpc::AuditReport audit_all(
    RpcAuditor& auditor,
    const std::vector<std::vector<std::uint8_t>>& pdus) {
    gsb::rpc::AuditReport aggregate;
    for (const auto& pdu : pdus) {
        gsb::rpc::AuditReport report = auditor.audit_pdu(pdu);
        aggregate.pdu_count += report.pdu_count;
        aggregate.fragment_count += report.fragment_count;
        aggregate.alerts.insert(aggregate.alerts.end(), report.alerts.begin(),
                                report.alerts.end());
    }
    return aggregate;
}

inline ContextSpec demo_context(
    std::uint16_t cont_id, const gsb::rpc::Uuid& syntax) {
    ContextSpec spec;
    spec.cont_id = cont_id;
    spec.abstract_syntax = demo_interface_uuid();
    spec.transfer_syntax = syntax;
    spec.transfer_version = syntax == gsb::rpc::NDR64_SYNTAX ? 1u : 2u;
    return spec;
}

}  // namespace rpc_test
