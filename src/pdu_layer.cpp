#include "rpc_audit_internal.hpp"

#include <algorithm>
#include <cstring>
#include <sstream>

namespace gsb::rpc::internal {

PduSession::PduSession(const AuditPolicy& policy) : policy_(policy) {}

void PduSession::reset() {
    groups_.clear();
    contexts_.clear();
    has_open_call_ = false;
    open_call_id_ = 0;
    peak_auth_level_ = 0;
    fragment_count_ = 0;
    completed_count_ = 0;
}

void PduSession::observe_auth(const AuthObservation& auth, Group& group,
                             std::uint32_t call_id, std::uint8_t ptype_raw,
                             std::uint64_t offset, std::vector<Alert>& alerts) {
    if (!auth.present) return;

    if (auth.auth_level > 6) {
        add_alert(alerts, AlertCode::AuthLevelUnknown,
                  "auth_level " + std::to_string(auth.auth_level) +
                      " is not a defined RPC_C_AUTHN_LEVEL_* value",
                  offset + 1, "sec_trailer", "pdu.auth");
    }

    if (group.auth_level_known && group.auth_level != auth.auth_level) {
        add_alert(alerts, AlertCode::AuthLevelFragmentMismatch,
                  "fragment of call_id " + std::to_string(call_id) +
                      " carries auth_level " +
                      std::to_string(group.auth_level) + " (" +
                      auth_level_name(group.auth_level) +
                      ") but a later fragment carries " +
                      std::to_string(auth.auth_level) + " (" +
                      auth_level_name(auth.auth_level) +
                      "); MS-RPCE requires identical auth_level across fragments",
                  offset + 1, "sec_trailer", "pdu.auth");
    }

    const bool level_known = auth.auth_level >= 1 && auth.auth_level <= 6;
    if (policy_.track_auth_downgrade && level_known && peak_auth_level_ != 0 &&
        auth.auth_level < peak_auth_level_) {
        add_alert(alerts, AlertCode::AuthDowngrade,
                  std::string("authentication protection downgrade on ") +
                      pdu_type_name(ptype_raw) + " PDU call_id " +
                      std::to_string(call_id) + ": session peak " +
                      std::to_string(peak_auth_level_) + " (" +
                      auth_level_name(peak_auth_level_) + ") -> " +
                      std::to_string(auth.auth_level) + " (" +
                      auth_level_name(auth.auth_level) + ")",
                  offset + 1, "sec_trailer.auth_level", "pdu.auth");
    }
    if (level_known) {
        peak_auth_level_ = std::max(peak_auth_level_, auth.auth_level);
    }

    if (policy_.min_auth_level != 0 && level_known &&
        auth.auth_level < policy_.min_auth_level) {
        add_alert(alerts, AlertCode::AuthLevelTooLow,
                  "auth_level " + std::to_string(auth.auth_level) + " (" +
                      auth_level_name(auth.auth_level) + ") below policy minimum " +
                      std::to_string(policy_.min_auth_level) + " (" +
                      auth_level_name(policy_.min_auth_level) + ")",
                  offset + 1, "sec_trailer.auth_level", "pdu.auth");
    }

    group.auth_level_known = true;
    group.auth_level = auth.auth_level;
}

std::vector<CompletedMessage> PduSession::process(const std::uint8_t* data,
                                                 std::size_t len,
                                                 std::vector<Alert>& alerts) {
    std::vector<CompletedMessage> completed;
    ++fragment_count_;

    if (data == nullptr || len < 16) {
        add_alert(alerts, AlertCode::PduTruncated,
                  "DCE/RPC header is 16 bytes but only " + std::to_string(len) +
                      " byte(s) available",
                  0, "rpc_header", "pdu");
        return completed;
    }

    // packed_drep is four bytes at offset 4; the endianness bit is itself
    // byte-addressed, so the header can be decoded before any multi-byte read.
    const std::array<std::uint8_t, 4> drep{data[4], data[5], data[6], data[7]};
    const bool little_endian = (drep[0] & 0x10) != 0;

    const std::uint8_t rpc_vers = data[0];
    const std::uint8_t rpc_vers_minor = data[1];
    const std::uint8_t ptype_raw = data[2];
    const std::uint8_t flags = data[3];

    WireReader header(data, len, little_endian);
    header.seek(8);
    const std::uint16_t frag_length = header.read_u16();
    const std::uint16_t auth_length = header.read_u16();
    const std::uint32_t call_id = header.read_u32();

    if (rpc_vers != 5) {
        add_alert(alerts, AlertCode::BadRpcVersion,
                  "rpc_vers=" + std::to_string(rpc_vers) + " (expected 5)", 0,
                  "rpc_vers", "pdu.header");
    }
    if (rpc_vers_minor != 0) {
        add_alert(alerts, AlertCode::BadRpcMinorVersion,
                  "rpc_vers_minor=" + std::to_string(rpc_vers_minor) +
                      " (expected 0)",
                  1, "rpc_vers_minor", "pdu.header");
    }
    const PduType ptype = pdu_type_from_byte(ptype_raw);
    if (ptype == PduType::Unknown) {
        add_alert(alerts, AlertCode::UnknownPtype,
                  "ptype=" + std::to_string(ptype_raw) +
                      " is not a supported MS-RPCE PDU type",
                  2, "ptype", "pdu.header");
    }
    if ((flags & 0x08u) != 0) {
        add_alert(alerts, AlertCode::PfcReservedFlags,
                  "pfc_flags reserved bit 0x08 is set (flags=0x" +
                      [&] { char b[4]; std::snprintf(b, sizeof(b), "%02x", flags); return std::string(b); }() +
                      ")",
                  3, "pfc_flags", "pdu.header");
    }
    if (drep[1] != 0 || drep[2] != 0 || drep[3] != 0) {
        add_alert(alerts, AlertCode::DrepReservedBytesNonZero,
                  "packed_drep reserved octets are non-zero: " +
                      std::to_string(drep[1]) + "," + std::to_string(drep[2]) + "," +
                      std::to_string(drep[3]),
                  5, "packed_drep", "pdu.header");
    }

    // Core underflow guard: the declared fragment must always cover the 16
    // byte header plus the authentication verifier.
    const bool underflow =
        static_cast<std::uint64_t>(frag_length) < 16ull + auth_length;
    if (underflow) {
        add_alert(alerts, AlertCode::FragLengthUnderflow,
                  "frag_length=" + std::to_string(frag_length) +
                      " < header_size(16) + auth_length=" +
                      std::to_string(auth_length) + " = " +
                      std::to_string(16u + auth_length) +
                      "; arithmetic underflow / header-auth overlap",
                  8, "frag_length", "pdu.header");
        return completed;
    }

    if (static_cast<std::uint64_t>(frag_length) > len) {
        add_alert(alerts, AlertCode::FragLengthExceedsBuffer,
                  "declared frag_length=" + std::to_string(frag_length) +
                      " exceeds captured buffer length " + std::to_string(len),
                  8, "frag_length", "pdu.header");
    }
    if (auth_length != 0 && auth_length < 8) {
        add_alert(alerts, AlertCode::AuthLengthInvalid,
                  "auth_length=" + std::to_string(auth_length) +
                      " is smaller than the 8-byte sec_trailer common header",
                  10, "auth_length", "pdu.header");
    }

    // Locate the authentication verifier at the fragment tail.  Layout:
    // [16 header][logical body chunk][auth_pad octets][sec_trailer+token]
    AuthObservation auth;
    std::size_t trailer_offset = 0;
    std::uint8_t auth_pad_length = 0;
    if (auth_length != 0) {
        trailer_offset = static_cast<std::size_t>(frag_length) - auth_length;
        if (trailer_offset + 8 <= len) {
            WireReader auth_reader(data + trailer_offset, len - trailer_offset,
                                  little_endian);
            auth.present = true;
            auth.auth_type = auth_reader.read_u8();
            auth.auth_level = auth_reader.read_u8();
            auth.auth_pad_length = auth_reader.read_u8();
            auth.auth_reserved = auth_reader.read_u8();
            auth.auth_context_id = auth_reader.read_u32();
            auth.trailer_offset = trailer_offset;
            auth_pad_length = auth.auth_pad_length;
        } else {
            add_alert(alerts, AlertCode::AuthVerifierTruncated,
                      "authentication verifier at offset " +
                          std::to_string(trailer_offset) + " needs 8 common-header "
                          "bytes but only " +
                          std::to_string(len > trailer_offset ? len - trailer_offset : 0) +
                          " remain",
                      trailer_offset, "sec_trailer", "pdu.auth");
        }
    }

    const std::size_t body_start = 16;
    // Every range copied from the input must be intersected with the bytes
    // actually captured: a declared frag_length may exceed the buffer (an
    // alert is emitted above), so declared tail offsets are never trusted as
    // copy bounds.
    const std::size_t extent =
        std::min<std::size_t>(static_cast<std::size_t>(frag_length), len);
    std::size_t body_end = extent;
    if (auth_length != 0 && trailer_offset != 0 && auth.present) {
        std::size_t trimmed_end = trailer_offset;
        if (auth_pad_length <= trailer_offset - body_start) {
            trimmed_end = trailer_offset - auth_pad_length;
        }
        body_end = std::min(body_end, trimmed_end);
    }
    body_end = std::min(body_end, len);
    if (body_end < body_start) body_end = body_start;

    // ---- Reassembly group keyed by call_id --------------------------------
    auto group_it = groups_.find(call_id);
    if (group_it == groups_.end()) {
        Group group;
        group.call_id = call_id;
        group_it = groups_.emplace(call_id, std::move(group)).first;
    }
    Group& group = group_it->second;

    if (!group.drep_set) {
        group.drep = drep;
        group.drep_set = true;
        group.ptype_raw = ptype_raw;
    } else if (group.drep != drep) {
        add_alert(alerts, AlertCode::PackedDrepMutation,
                  "packed_drep mutated between fragments of call_id " +
                      std::to_string(call_id) + ": first fragment drep=" +
                      [&] {
                          char b[16];
                          std::snprintf(b, sizeof(b), "%02x%02x%02x%02x",
                                        group.drep[0], group.drep[1],
                                        group.drep[2], group.drep[3]);
                          return std::string(b);
                      }() + " but this fragment drep=" +
                      [&] {
                          char b[16];
                          std::snprintf(b, sizeof(b), "%02x%02x%02x%02x", drep[0],
                                        drep[1], drep[2], drep[3]);
                          return std::string(b);
                      }(),
                  4, "packed_drep", "pdu.header");
    }

    const bool first_fragment = (flags & PFC_FIRST_FRAG) != 0;
    const bool last_fragment = (flags & PFC_LAST_FRAG) != 0;

    // Strict in-order reassembly: a fragment for a different call_id while a
    // group is still open is the classic interleaved call_id smuggling pattern.
    if (policy_.strict_call_order && has_open_call_ && open_call_id_ != call_id) {
        add_alert(alerts, AlertCode::CallIdInterleave,
                  "call_id " + std::to_string(call_id) +
                      " fragment interleaves with still-open call_id " +
                      std::to_string(open_call_id_) +
                      " (first=" + std::to_string(first_fragment) +
                      ", last=" + std::to_string(last_fragment) + ")",
                  12, "call_id", "pdu.header");
    }

    if (first_fragment) {
        if (group.has_first) {
            if (group.closed) {
                add_alert(alerts, AlertCode::CallIdReuse,
                          "call_id " + std::to_string(call_id) +
                              " reused for a new first fragment after the previous "
                              "call completed",
                          12, "call_id", "pdu.header");
                group.body.clear();
                group.budget_failed = false;
                group.auth_level_known = false;
                group.auths.clear();
            } else {
                add_alert(alerts, AlertCode::DuplicateFirstFragment,
                          "call_id " + std::to_string(call_id) +
                              " received a second PFC_FIRST_FRAG while reassembly "
                              "was already active",
                          3, "pfc_flags", "pdu.header");
            }
        }
        group.has_first = true;
        group.closed = false;
        has_open_call_ = true;
        open_call_id_ = call_id;
    } else {
        if (!group.has_first) {
            add_alert(alerts, AlertCode::FragmentWithoutFirst,
                      "fragment of call_id " + std::to_string(call_id) +
                          " has no PFC_FIRST_FRAG and no preceding first fragment "
                          "in the reassembly state",
                      3, "pfc_flags", "pdu.header");
        }
        if (group.closed) {
            add_alert(alerts, AlertCode::FragmentAfterLast,
                      "trailing fragment of call_id " + std::to_string(call_id) +
                          " arrived after PFC_LAST_FRAG completed the call",
                      3, "pfc_flags", "pdu.header");
        }
    }

    // Append the logical body chunk (headers and auth padding stripped).
    if (!group.budget_failed && body_end > body_start) {
        const std::size_t chunk_len = body_end - body_start;
        if (static_cast<std::uint64_t>(group.body.size()) + chunk_len >
            policy_.max_reassembly_bytes) {
            add_alert(alerts, AlertCode::ReassemblyBudgetExceeded,
                      "reassembled body for call_id " + std::to_string(call_id) +
                          " would exceed budget " +
                          std::to_string(policy_.max_reassembly_bytes) + " bytes",
                      group.body.size(), "reassembly", "pdu.reassembly");
            group.budget_failed = true;
        } else {
            group.body.insert(group.body.end(), data + body_start, data + body_end);
        }
    }

    if (auth.present) {
        group.auths.push_back(auth);
        observe_auth(auth, group, call_id, ptype_raw, auth.trailer_offset, alerts);
    }

    if (last_fragment) {
        group.closed = true;
        if (has_open_call_ && open_call_id_ == call_id) {
            has_open_call_ = false;
            open_call_id_ = 0;
        }
        if (group.has_first) {
            CompletedMessage message;
            message.ptype_raw = ptype_raw;
            message.ptype = ptype;
            message.flags = flags;
            message.little_endian = little_endian;
            message.call_id = call_id;
            message.body = group.body;
            message.auths = group.auths;
            ++completed_count_;
            if (ptype == PduType::Bind || ptype == PduType::AlterContext) {
                apply_context_pdu(message, alerts);
            }
            completed.push_back(std::move(message));
        }
    }

    return completed;
}

void PduSession::apply_context_pdu(const CompletedMessage& message,
                                   std::vector<Alert>& alerts) {
    const std::vector<std::uint8_t>& body = message.body;
    if (body.size() < 12) {
        add_alert(alerts, AlertCode::BindContextMalformed,
                  std::string(pdu_type_name(message.ptype)) +
                      " context list needs at least 12 bytes (fixed header + "
                      "context count), got " + std::to_string(body.size()),
                  0, "p_context_list", "pdu.context");
        return;
    }

    WireReader reader(body.data(), body.size(), message.little_endian);
    reader.read_u16();  // max_xmit_frag
    reader.read_u16();  // max_recv_frag
    reader.read_u32();  // assoc_group_id
    const std::uint16_t context_count = reader.read_u16();
    reader.read_u16();  // reserved

    if (message.ptype == PduType::Bind) {
        contexts_.clear();
    }

    for (std::uint16_t index = 0; index < context_count; ++index) {
        const std::size_t context_offset = reader.pos();
        // p_cont_id(2) + n_transfer_syn(1) + reserved(1) + abstract UUID(16)
        // + abstract version(4) = 24 bytes before transfer syntaxes.
        if (reader.remaining() < 24) {
            add_alert(alerts, AlertCode::BindContextMalformed,
                      "context element " + std::to_string(index) +
                          " truncated at offset " + std::to_string(context_offset),
                      context_offset, "p_context_elem", "pdu.context");
            return;
        }
        const std::uint16_t cont_id = reader.read_u16();
        const std::uint8_t transfer_count = reader.read_u8();
        reader.read_u8();  // reserved
        Uuid abstract_syntax;
        reader.read_bytes(abstract_syntax.bytes.data(), 16);
        reader.read_u32();  // abstract syntax version

        if (transfer_count == 0) {
            add_alert(alerts, AlertCode::BindContextMalformed,
                      "context id " + std::to_string(cont_id) +
                          " declares zero transfer syntaxes",
                      context_offset + 2, "n_transfer_syn", "pdu.context");
            continue;
        }
        if (reader.remaining() < 20) {
            add_alert(alerts, AlertCode::BindContextMalformed,
                      "context id " + std::to_string(cont_id) +
                          " transfer syntax truncated",
                      reader.pos(), "p_context_elem", "pdu.context");
            return;
        }
        Uuid transfer_syntax;
        reader.read_bytes(transfer_syntax.bytes.data(), 16);
        const std::uint32_t transfer_version = reader.read_u32();
        for (std::uint8_t t = 1; t < transfer_count; ++t) {
            if (!reader.skip(20)) {
                add_alert(alerts, AlertCode::BindContextMalformed,
                          "context id " + std::to_string(cont_id) +
                              " additional transfer syntax truncated",
                          reader.pos(), "p_context_elem", "pdu.context");
                return;
            }
        }

        if (abstract_syntax.is_nil()) {
            add_alert(alerts, AlertCode::ZeroUuid,
                      std::string(pdu_type_name(message.ptype)) +
                          " context id " + std::to_string(cont_id) +
                          " carries a nil abstract interface UUID",
                      context_offset + 4, "abstract_syntax", "pdu.context");
        }

        auto existing = contexts_.find(cont_id);
        if (message.ptype == PduType::AlterContext && existing != contexts_.end() &&
            existing->second.transfer_syntax != transfer_syntax) {
            NdrSyntax old_syntax = NdrSyntax::Ndr32;
            NdrSyntax new_syntax = NdrSyntax::Ndr32;
            const bool old_known =
                syntax_from_uuid(existing->second.transfer_syntax, old_syntax);
            const bool new_known = syntax_from_uuid(transfer_syntax, new_syntax);
            add_alert(alerts, AlertCode::AlterContextSyntaxSwitch,
                      "Alter_Context switches presentation context " +
                          std::to_string(cont_id) + " transfer syntax from " +
                          existing->second.transfer_syntax.to_string() + " (" +
                          (old_known ? ndr_syntax_name(old_syntax) : "unknown") +
                          ") to " + transfer_syntax.to_string() + " (" +
                          (new_known ? ndr_syntax_name(new_syntax) : "unknown") +
                          "); syntax switching can mask downgrade/smuggling",
                      context_offset + 24, "transfer_syntax", "pdu.context");
        }

        RpcAuditor::ContextEntry entry;
        entry.cont_id = cont_id;
        entry.abstract_syntax = abstract_syntax;
        entry.transfer_syntax = transfer_syntax;
        entry.transfer_version = transfer_version;
        entry.altered = message.ptype == PduType::AlterContext ||
                        (existing != contexts_.end() && existing->second.altered);
        contexts_[cont_id] = entry;
    }
}

}  // namespace gsb::rpc::internal
