#pragma once

#include "s3boot_guard/Model.hpp"
#include "s3boot_guard/Policy.hpp"
#include "s3boot_guard/Sha256.hpp"

#include <string>
#include <vector>

namespace s3bs {

struct VerificationReport {
  bool valid = false;  // True iff no structural, policy or digest issue.
  std::vector<Issue> issues;
  ParsedTable table;

  // Digests computed when the header declared a walkable TableLength.
  bool digest_whole_computed = false;
  bool digest_stream_computed = false;
  Sha256Digest digest_whole{};
  Sha256Digest digest_stream{};

  bool Has(IssueCode code) const noexcept;
  const Issue* Find(IssueCode code) const noexcept;
  std::string Summary() const;
};

// Full preflight: header validation, structural decode of every record,
// host policy evaluation (memory/IO/PCI/dispatch/poll/tail) and optional
// locked-hash comparison.  Safe to call on untrusted/garbage buffers.
VerificationReport VerifyTable(const std::uint8_t* data, std::size_t size,
                               const Policy& policy);
VerificationReport VerifyTable(const std::vector<std::uint8_t>& table,
                               const Policy& policy);

// Evaluate the security policy against a single decoded record.  Returns
// zero or more issues.  Used by both preflight and the replay engine so the
// replay path enforces the same checks (defense in depth).
std::vector<Issue> CheckRecordPolicy(const Record& record, const Policy& policy);

// Compute the two canonical digests for a decoded/raw table.  Exposed for
// host boot-time hash locking (compute the lock value from a known-good
// table and install it via Policy::locked_sha256).
Sha256Digest DigestWholeTable(const std::uint8_t* data, std::size_t tableLength);
Sha256Digest DigestOpcodeStream(const std::uint8_t* data, std::size_t tableLength,
                                 std::size_t terminatorOffset);

}  // namespace s3bs
