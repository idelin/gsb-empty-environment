#include "gsb/rpc_audit.hpp"
#include "rpc_audit_internal.hpp"

#include <utility>

namespace gsb::rpc {

namespace {

class HandleRegistry : public internal::IHandleResolver {
public:
    std::uint64_t session_id = 0;
    std::unordered_map<Uuid, std::uint64_t, UuidHash> owners;

    internal::HandleCheck check_handle(const Uuid& handle_uuid) const override {
        if (handle_uuid.is_nil()) return internal::HandleCheck::Nil;
        auto it = owners.find(handle_uuid);
        if (it == owners.end()) return internal::HandleCheck::Unknown;
        return it->second == session_id ? internal::HandleCheck::Ok
                                         : internal::HandleCheck::CrossSession;
    }
};

void append_report(AuditReport& destination, AuditReport&& source) {
    destination.pdu_count += source.pdu_count;
    destination.fragment_count += source.fragment_count;
    destination.alerts.insert(destination.alerts.end(),
                              std::make_move_iterator(source.alerts.begin()),
                              std::make_move_iterator(source.alerts.end()));
}

}  // namespace

struct RpcAuditor::Impl {
    AuditPolicy policy;
    NdrSchema schema;
    std::unordered_map<Uuid,
                       std::unordered_map<std::uint16_t, OperationBinding>,
                       UuidHash>
        operations;
    HandleRegistry handles;
    internal::PduSession pdu_session;

    explicit Impl(AuditPolicy policy_)
        : policy(std::move(policy_)), pdu_session(policy) {}

    void audit_message(const internal::CompletedMessage& message,
                       AuditReport& report);
};

RpcAuditor::RpcAuditor() : RpcAuditor(AuditPolicy{}) {}

RpcAuditor::RpcAuditor(AuditPolicy policy)
    : impl_(std::make_unique<Impl>(std::move(policy))) {}

RpcAuditor::~RpcAuditor() = default;

AuditPolicy& RpcAuditor::policy() { return impl_->policy; }
const AuditPolicy& RpcAuditor::policy() const { return impl_->policy; }

NdrSchema& RpcAuditor::schema() { return impl_->schema; }

void RpcAuditor::register_operation(const Uuid& interface_uuid,
                                   std::uint16_t opnum,
                                   const Type* request_type,
                                   const Type* response_type,
                                   std::string name) {
    OperationBinding binding;
    binding.interface_uuid = interface_uuid;
    binding.opnum = opnum;
    binding.name = std::move(name);
    binding.request = request_type;
    binding.response = response_type;
    impl_->operations[interface_uuid][opnum] = std::move(binding);
}

const OperationBinding* RpcAuditor::find_operation(const Uuid& interface_uuid,
                                                  std::uint16_t opnum) const {
    auto interface_it = impl_->operations.find(interface_uuid);
    if (interface_it == impl_->operations.end()) return nullptr;
    auto op_it = interface_it->second.find(opnum);
    if (op_it == interface_it->second.end()) return nullptr;
    return &op_it->second;
}

void RpcAuditor::set_session(std::uint64_t session_id) {
    impl_->handles.session_id = session_id;
}

std::uint64_t RpcAuditor::session() const { return impl_->handles.session_id; }

void RpcAuditor::learn_context_handle(const Uuid& handle_uuid,
                                      std::uint64_t session_id) {
    const std::uint64_t owner =
        (session_id == UINT64_MAX) ? impl_->handles.session_id : session_id;
    impl_->handles.owners[handle_uuid] = owner;
}

void RpcAuditor::forget_context_handle(const Uuid& handle_uuid) {
    impl_->handles.owners.erase(handle_uuid);
}

void RpcAuditor::reset_session() {
    impl_->pdu_session.reset();
    impl_->handles.owners.clear();
    impl_->handles.session_id = 0;
}

const std::unordered_map<std::uint16_t, RpcAuditor::ContextEntry>&
RpcAuditor::contexts() const {
    return impl_->pdu_session.contexts();
}

void RpcAuditor::Impl::audit_message(const internal::CompletedMessage& message,
                                     AuditReport& report) {
    const std::vector<std::uint8_t>& body = message.body;
    if (body.size() < 8) {
        internal::add_alert(report.alerts, AlertCode::PduBodyTooShort,
                            std::string(pdu_type_name(message.ptype)) +
                                " body must contain alloc_hint(4)+p_cont_id(2)+opnum(2), "
                                "got " +
                                std::to_string(body.size()) + " bytes",
                            0, "request_header", "pdu.body");
        return;
    }

    internal::WireReader reader(body.data(), body.size(), message.little_endian);
    reader.read_u32();  // alloc_hint
    const std::uint16_t cont_id = reader.read_u16();
    const std::uint16_t opnum = reader.read_u16();

    std::size_t stub_offset = 8;
    if ((message.flags & PFC_OBJECT_UUID) != 0) {
        if (body.size() < 24) {
            internal::add_alert(report.alerts, AlertCode::PduBodyTooShort,
                                "PFC_OBJECT_UUID set but body lacks 16-byte object UUID",
                                8, "object_uuid", "pdu.body");
            return;
        }
        stub_offset = 24;
    }

    const auto& contexts = pdu_session.contexts();
    auto context_it = contexts.find(cont_id);
    if (context_it == contexts.end()) {
        Alert alert = internal::make_alert(
            AlertCode::UnknownContextId,
            "request references unknown presentation context id " +
                std::to_string(cont_id) +
                " (no preceding Bind/Alter_Context)",
            4, "p_cont_id", "pdu.request");
        alert.call_id = message.call_id;
        alert.context_id = cont_id;
        report.alerts.push_back(std::move(alert));
        return;
    }

    const RpcAuditor::ContextEntry& context = context_it->second;
    NdrSyntax syntax = NdrSyntax::Ndr32;
    if (!syntax_from_uuid(context.transfer_syntax, syntax)) {
        internal::add_alert(report.alerts, AlertCode::NdrSyntaxUnknown,
                            "context " + std::to_string(cont_id) +
                                " negotiates unknown transfer syntax " +
                                context.transfer_syntax.to_string() +
                                "; defaulting audit walker to NDR32",
                            0, "transfer_syntax", "pdu.context");
    }

    if (policy.is_blocked(context.abstract_syntax, opnum)) {
        Alert alert = internal::make_alert(
            AlertCode::BlockedInterfaceOpnum,
            "blocked high-risk operation interface=" +
                context.abstract_syntax.to_string() + " opnum=" +
                std::to_string(opnum) + " (call_id " +
                std::to_string(message.call_id) + ")",
            6, "opnum", "pdu.request");
        alert.call_id = message.call_id;
        alert.context_id = cont_id;
        report.alerts.push_back(std::move(alert));
    }

    const OperationBinding* binding =
        [&]() -> const OperationBinding* {
            auto interface_it = operations.find(context.abstract_syntax);
            if (interface_it == operations.end()) return nullptr;
            auto op_it = interface_it->second.find(opnum);
            return op_it == interface_it->second.end() ? nullptr
                                                        : &op_it->second;
        }();

    const Type* root = nullptr;
    std::string layer_path;
    if (message.ptype == PduType::Request && binding != nullptr) {
        root = binding->request;
        layer_path = "request.stub" +
                      (binding->name.empty() ? "" : "(" + binding->name + ")");
    } else if (message.ptype == PduType::Response && binding != nullptr) {
        root = binding->response;
        layer_path = "response.stub" +
                     (binding->name.empty() ? "" : "(" + binding->name + ")");
    }
    if (root == nullptr) return;

    const std::uint8_t* stub = body.data() + stub_offset;
    const std::size_t stub_len = body.size() - stub_offset;
    std::vector<Alert> ndr_alerts;
    internal::walk_ndr(root, syntax, stub, stub_len, policy, layer_path,
                       message.little_endian, &handles, ndr_alerts);
    for (Alert& alert : ndr_alerts) {
        alert.call_id = message.call_id;
        alert.context_id = cont_id;
        report.alerts.push_back(std::move(alert));
    }
}

AuditReport RpcAuditor::audit_pdu(const std::uint8_t* data, std::size_t len) {
    AuditReport report;
    std::vector<internal::CompletedMessage> completed =
        impl_->pdu_session.process(data, len, report.alerts);
    // Each audit_pdu() call consumes exactly one raw fragment buffer.
    report.fragment_count = 1;
    // Stamp the fragment call_id onto every PDU-layer alert emitted for this
    // buffer (NDR alerts are stamped later with the completed message).
    if (data != nullptr && len >= 16) {
        const bool little_endian = (data[4] & 0x10) != 0;
        internal::WireReader header(data, len, little_endian);
        header.seek(12);
        const std::uint32_t fragment_call_id = header.read_u32();
        for (Alert& alert : report.alerts) {
            if (alert.call_id == 0) alert.call_id = fragment_call_id;
        }
    }
    for (const internal::CompletedMessage& message : completed) {
        ++report.pdu_count;
        if (message.ptype == PduType::Request || message.ptype == PduType::Response) {
            impl_->audit_message(message, report);
        }
    }
    return report;
}

AuditReport RpcAuditor::audit_pdu(const std::vector<std::uint8_t>& pdu) {
    return audit_pdu(pdu.empty() ? nullptr : pdu.data(), pdu.size());
}

AuditReport RpcAuditor::audit_capture(const std::uint8_t* data, std::size_t len) {
    AuditReport aggregate;
    std::size_t offset = 0;
    while (offset < len) {
        if (len - offset < 16) {
            aggregate.alerts.push_back(internal::make_alert(
                AlertCode::PduTruncated,
                "capture ends with " + std::to_string(len - offset) +
                    " byte(s); incomplete 16-byte PDU header at stream offset " +
                    std::to_string(offset),
                offset, "rpc_header", "capture"));
            break;
        }
        const bool little_endian = (data[offset + 4] & 0x10) != 0;
        internal::WireReader header(data + offset, len - offset, little_endian);
        header.seek(8);
        const std::uint16_t frag_length = header.read_u16();
        if (frag_length < 16) {
            aggregate.alerts.push_back(internal::make_alert(
                AlertCode::FragLengthUnderflow,
                "capture PDU at offset " + std::to_string(offset) +
                    " declares frag_length=" + std::to_string(frag_length) +
                    " (< 16)",
                offset + 8, "frag_length", "capture"));
            break;
        }
        const std::size_t pdu_length = frag_length;
        if (offset + pdu_length > len) {
            append_report(aggregate, audit_pdu(data + offset, len - offset));
            break;
        }
        append_report(aggregate, audit_pdu(data + offset, pdu_length));
        offset += pdu_length;
    }
    return aggregate;
}

AuditReport RpcAuditor::audit_capture(const std::vector<std::uint8_t>& blob) {
    return audit_capture(blob.empty() ? nullptr : blob.data(), blob.size());
}

AuditReport RpcAuditor::audit_stub(const Type* root, NdrSyntax syntax,
                                   const std::uint8_t* stub, std::size_t len,
                                   const std::string& root_path,
                                   bool little_endian) {
    AuditReport report;
    internal::walk_ndr(root, syntax, stub, len, impl_->policy, root_path,
                       little_endian, &impl_->handles, report.alerts);
    return report;
}

AuditReport RpcAuditor::audit_request_stub(const Uuid& interface_uuid,
                                          std::uint16_t opnum, NdrSyntax syntax,
                                          const std::uint8_t* stub,
                                          std::size_t len) {
    AuditReport report;
    const OperationBinding* binding = find_operation(interface_uuid, opnum);
    if (binding == nullptr || binding->request == nullptr) {
        report.alerts.push_back(internal::make_alert(
            AlertCode::UnknownContextId,
            "no request schema registered for interface " +
                interface_uuid.to_string() + " opnum " + std::to_string(opnum),
            0, "operation", "stub"));
        return report;
    }
    internal::walk_ndr(binding->request, syntax, stub, len, impl_->policy,
                       "request.stub(" + binding->name + ")", true,
                       &impl_->handles, report.alerts);
    return report;
}

AuditReport audit_pdu_buffer(const std::vector<std::uint8_t>& pdu,
                            const AuditPolicy& policy) {
    RpcAuditor auditor(policy);
    return auditor.audit_pdu(pdu);
}

}  // namespace gsb::rpc
