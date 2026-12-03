// SPDX-License-Identifier: MIT

#include "doe/whitelist.hpp"

#include <sstream>

namespace doe {

ProtocolWhitelist ProtocolWhitelist::secureDefaults() {
    ProtocolWhitelist list;
    list.allow(ProtocolId{spec::kPciSigVendorId, spec::kTypeDiscovery});
    list.allow(ProtocolId{spec::kPciSigVendorId, spec::kTypeSpdm});
    list.allow(ProtocolId{spec::kPciSigVendorId, spec::kTypeCma});
    return list;
}

void ProtocolWhitelist::allow(ProtocolId id) {
    entries_.insert(id.key());
    vendors_.insert(id.vendor_id);
}

bool ProtocolWhitelist::revoke(ProtocolId id) {
    const bool removed = entries_.erase(id.key()) > 0;
    if (removed) {
        bool vendor_still_used = false;
        for (std::uint32_t key : entries_) {
            if (ProtocolId::fromKey(key).vendor_id == id.vendor_id) {
                vendor_still_used = true;
                break;
            }
        }
        if (!vendor_still_used) {
            vendors_.erase(id.vendor_id);
        }
    }
    return removed;
}

bool ProtocolWhitelist::allows(ProtocolId id) const {
    return entries_.find(id.key()) != entries_.end();
}

bool ProtocolWhitelist::hasVendor(std::uint16_t vendor_id) const {
    return vendors_.find(vendor_id) != vendors_.end();
}

std::vector<ProtocolId> ProtocolWhitelist::entries() const {
    std::vector<ProtocolId> result;
    result.reserve(entries_.size());
    for (std::uint32_t key : entries_) {
        result.push_back(ProtocolId::fromKey(key));
    }
    return result;
}

Status ProtocolWhitelist::checkProtocol(ProtocolId id) const {
    if (entries_.empty()) {
        return Status::failure(ErrorCode::WhitelistEmpty,
                               "DOE protocol whitelist is empty; refusing all "
                               "Vendor/Protocol negotiation");
    }
    if (allows(id)) {
        return Status::success();
    }
    std::ostringstream oss;
    if (!hasVendor(id.vendor_id)) {
        oss << "DOE Vendor ID 0x" << std::hex
            << static_cast<unsigned>(id.vendor_id)
            << " is not in the authorized vendor whitelist (protocol "
            << id.str() << ")";
        return Status::failure(ErrorCode::VendorNotAllowed, oss.str());
    }
    oss << "DOE Protocol ID " << id.str()
        << " (Vendor 0x" << std::hex
        << static_cast<unsigned>(id.vendor_id)
        << ") is not authorized for this security agent";
    return Status::failure(ErrorCode::ProtocolNotAllowed, oss.str());
}

Status SecurityPolicy::inspectHeader(const DoeHeader& header,
                                    Direction direction) const {
    const char* side = (direction == Direction::Request) ? "request" : "response";

    if (header.length_dwords < spec::kMinLengthDwords) {
        return Status::failure(
            ErrorCode::LengthTooSmall,
            std::string("DOE ") + side +
                " declares length below the 2-DW header minimum");
    }
    if (header.length_dwords > limits.max_total_dwords) {
        return Status::failure(
            ErrorCode::LengthTooLarge,
            "DOE " + std::string(side) + " length " +
                std::to_string(header.length_dwords) +
                " DWs exceeds configured policy limit " +
                std::to_string(limits.max_total_dwords) + " DWs");
    }

    Status protocol_status = whitelist.checkProtocol(header.protocol);
    if (!protocol_status.ok()) {
        protocol_status.message =
            std::string("Blocked DOE ") + side + ": " + protocol_status.message;
        return protocol_status;
    }
    return Status::success();
}

Status SecurityPolicy::inspectObject(const DoeDataObject& object,
                                    Direction direction) const {
    // The parser guarantees payload.size() == (length - 2) * 4; verify the
    // invariant here as a defense-in-depth boundary check.
    if (object.payload.size() != object.header.payloadBytes()) {
        return Status::failure(
            ErrorCode::LengthMismatch,
            "DOE object payload size does not match header length");
    }
    return inspectHeader(object.header, direction);
}

} // namespace doe
