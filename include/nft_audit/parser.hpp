#pragma once

#include "nft_audit/audit.hpp"
#include "nft_audit/model.hpp"

#include <string>

namespace nft_audit {

struct ParseResult {
    PolicyModel model;
    AuditReport diagnostics;

    bool ok() const {
        return diagnostics.structural_valid && !diagnostics.hasErrors();
    }
};

// Parses the small, explicitly supported nftables-style audit DSL.
// The in-memory PolicyModel API is also the preferred embedding interface.
ParseResult parseNftAuditText(const std::string& text);

} // namespace nft_audit
