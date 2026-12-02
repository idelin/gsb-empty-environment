#include "s3boot_guard/Verifier.hpp"

#include <algorithm>
#include <sstream>
#include <utility>

namespace s3bs {

bool VerificationReport::Has(IssueCode code) const noexcept {
  for (const Issue& issue : issues) {
    if (issue.code == code) {
      return true;
    }
  }
  return false;
}

const Issue* VerificationReport::Find(IssueCode code) const noexcept {
  for (const Issue& issue : issues) {
    if (issue.code == code) {
      return &issue;
    }
  }
  return nullptr;
}

std::string VerificationReport::Summary() const {
  std::ostringstream out;
  out << (valid ? "VERIFIED" : "REJECTED") << ": " << issues.size()
      << " issue(s)";
  for (const Issue& issue : issues) {
    out << "\n  [" << IssueCodeName(issue.code) << "] offset=0x" << std::hex
        << issue.offset << std::dec << " opcode=0x" << std::hex
        << static_cast<unsigned>(issue.opcode) << std::dec << " - "
        << issue.message;
  }
  return out.str();
}

Sha256Digest DigestWholeTable(const std::uint8_t* data,
                              std::size_t tableLength) {
  return Sha256::Hash(data, tableLength);
}

Sha256Digest DigestOpcodeStream(const std::uint8_t* data,
                                std::size_t /*tableLength*/,
                                std::size_t terminatorOffset) {
  const std::size_t streamBegin = kHeaderSize;
  const std::size_t streamEnd = terminatorOffset + 1;  // Include 0xFF.
  return Sha256::Hash(data + streamBegin, streamEnd - streamBegin);
}

namespace {

void CheckMemoryWriteSpan(const Record& record, std::uint64_t address,
                          std::size_t spanBytes, const Policy& policy,
                          std::vector<Issue>& out) {
  for (const MemoryRange& range : policy.memory_deny_ranges) {
    if (!range.Valid()) {
      continue;
    }
    if (range.Overlaps(address, spanBytes)) {
      out.emplace_back(
          IssueCode::WriteToProtectedMemory, record.offset, record.opcode,
          "write span [0x" +
              [&] { std::ostringstream o; o << std::hex << address; return o.str(); }() +
              ", +" + std::to_string(spanBytes) +
              ") overlaps read-only/security-latch memory range '" + range.name +
              "' [0x" + [&] { std::ostringstream o; o << std::hex << range.base; return o.str(); }() +
              ",0x" + [&] { std::ostringstream o; o << std::hex << range.limit; return o.str(); }() + ")");
    }
  }

  if (!policy.memory_allow_ranges.empty()) {
    bool contained = false;
    for (const MemoryRange& range : policy.memory_allow_ranges) {
      if (range.Valid() && range.Contains(address, spanBytes)) {
        contained = true;
        break;
      }
    }
    if (!contained) {
      out.emplace_back(
          IssueCode::WriteToUnauthorizedMemory, record.offset, record.opcode,
          "write span [0x" +
              [&] { std::ostringstream o; o << std::hex << address; return o.str(); }() +
              ", +" + std::to_string(spanBytes) +
              ") is not fully contained in any host-authorized memory range");
    }
  }
}

void CheckIoWriteSpan(const Record& record, std::uint64_t port,
                      std::size_t spanBytes, const Policy& policy,
                      std::vector<Issue>& out) {
  for (const MemoryRange& range : policy.io_deny_ranges) {
    if (!range.Valid()) {
      continue;
    }
    if (range.Overlaps(port, spanBytes)) {
      out.emplace_back(IssueCode::WriteToDeniedIoPort, record.offset,
                      record.opcode,
                      "I/O write span port 0x" +
                          [&] { std::ostringstream o; o << std::hex << port; return o.str(); }() +
                          " +" + std::to_string(spanBytes) +
                          " overlaps denied I/O range '" + range.name + "'");
    }
  }
  if (!policy.io_allow_ranges.empty()) {
    bool contained = false;
    for (const MemoryRange& range : policy.io_allow_ranges) {
      if (range.Valid() && range.Contains(port, spanBytes)) {
        contained = true;
        break;
      }
    }
    if (!contained) {
      out.emplace_back(IssueCode::WriteToUnauthorizedIoPort, record.offset,
                      record.opcode,
                      "I/O write span port 0x" +
                          [&] { std::ostringstream o; o << std::hex << port; return o.str(); }() +
                          " is outside host-authorized I/O ranges");
    }
  }
}

void CheckPciWriteSpan(const Record& record, std::uint64_t packedAddress,
                       std::size_t spanBytes, const Policy& policy,
                       std::vector<Issue>& out) {
  const PciAddress pci = DecodePciAddress(packedAddress);
  const std::uint64_t regBase = pci.reg;
  for (const PciBlockRule& rule : policy.pci_blacklist) {
    if (rule.MatchesAccess(pci.bus, pci.device, pci.function, regBase,
                           spanBytes)) {
      out.emplace_back(
          IssueCode::PciRegisterBlocked, record.offset, record.opcode,
          "PCI config write to " +
              [&] {
                std::ostringstream o;
                o << "B" << static_cast<unsigned>(pci.bus) << ":D"
                  << static_cast<unsigned>(pci.device) << ":F"
                  << static_cast<unsigned>(pci.function) << " reg=0x"
                  << std::hex << regBase;
                return o.str();
              }() +
              " span +" + std::to_string(spanBytes) +
              " hits blacklist rule '" + rule.name +
              "' [reg 0x" + [&] { std::ostringstream o; o << std::hex << rule.register_start; return o.str(); }() +
              ",0x" + [&] { std::ostringstream o; o << std::hex << rule.register_end; return o.str(); }() + ")");
    }
  }
}

std::string HexU64(std::uint64_t value) {
  std::ostringstream out;
  out << "0x" << std::hex << value;
  return out.str();
}

}  // namespace

std::vector<Issue> CheckRecordPolicy(const Record& record,
                                     const Policy& policy) {
  std::vector<Issue> issues;

  switch (static_cast<Opcode>(record.opcode)) {
  case Opcode::MemWrite: {
    const auto* op = std::get_if<WriteOperands>(&record.payload);
    if (op != nullptr) {
      CheckMemoryWriteSpan(record, op->address, op->data.size(), policy,
                           issues);
    }
    break;
  }
  case Opcode::MemReadWrite: {
    const auto* op = std::get_if<ReadWriteOperands>(&record.payload);
    if (op != nullptr) {
      CheckMemoryWriteSpan(record, op->address, WidthBytes(op->width), policy,
                           issues);
    }
    break;
  }
  case Opcode::IoWrite: {
    const auto* op = std::get_if<WriteOperands>(&record.payload);
    if (op != nullptr) {
      CheckIoWriteSpan(record, op->address, op->data.size(), policy, issues);
    }
    break;
  }
  case Opcode::IoReadWrite: {
    const auto* op = std::get_if<ReadWriteOperands>(&record.payload);
    if (op != nullptr) {
      CheckIoWriteSpan(record, op->address, WidthBytes(op->width), policy,
                       issues);
    }
    break;
  }
  case Opcode::PciConfigWrite: {
    const auto* op = std::get_if<WriteOperands>(&record.payload);
    if (op != nullptr) {
      CheckPciWriteSpan(record, op->address, op->data.size(), policy, issues);
    }
    break;
  }
  case Opcode::PciConfigReadWrite: {
    const auto* op = std::get_if<ReadWriteOperands>(&record.payload);
    if (op != nullptr) {
      CheckPciWriteSpan(record, op->address, WidthBytes(op->width), policy,
                       issues);
    }
    break;
  }
  case Opcode::Dispatch: {
    const auto* op = std::get_if<DispatchOperands>(&record.payload);
    if (op != nullptr && !policy.IsDispatchAllowed(op->entry_point)) {
      issues.emplace_back(IssueCode::DispatchNotWhitelisted,
                          record.offset + 2, record.opcode,
                          "DISPATCH entry point " + HexU64(op->entry_point) +
                              " is not an exact match in the host signed "
                              "dispatch whitelist; arbitrary code execution "
                              "risk");
    }
    break;
  }
  case Opcode::Dispatch2: {
    const auto* op = std::get_if<Dispatch2Operands>(&record.payload);
    if (op != nullptr && !policy.IsDispatchAllowed(op->entry_point)) {
      issues.emplace_back(IssueCode::DispatchNotWhitelisted,
                          record.offset + 2, record.opcode,
                          "DISPATCH_2 entry point " + HexU64(op->entry_point) +
                              " (context " + HexU64(op->context) +
                              ") is not an exact match in the host signed "
                              "dispatch whitelist; arbitrary code execution "
                              "risk");
    }
    break;
  }
  case Opcode::MemPoll: {
    const auto* op = std::get_if<MemPollOperands>(&record.payload);
    if (op == nullptr) {
      break;
    }
    const std::size_t widthBytes = WidthBytes(op->width);
    if (policy.enforce_poll_alignment &&
        (op->address % static_cast<std::uint64_t>(widthBytes)) != 0) {
      issues.emplace_back(
          IssueCode::PollAlignmentViolation, record.offset + 3, record.opcode,
          "MEM_POLL address " + HexU64(op->address) + " is not " +
              std::to_string(widthBytes) +
              "-byte aligned for Width=" +
              std::to_string(static_cast<unsigned>(op->width)));
    }
    if (op->delay_us > policy.max_poll_delay_us) {
      issues.emplace_back(IssueCode::PollTimeoutExceeded, record.offset + 11,
                          record.opcode,
                          "MEM_POLL per-iteration delay " +
                              std::to_string(op->delay_us) + " us exceeds cap " +
                              std::to_string(policy.max_poll_delay_us));
    }
    if (op->loop_times > policy.max_poll_loop_times) {
      issues.emplace_back(IssueCode::PollLoopLimitExceeded, record.offset + 19,
                          record.opcode,
                          "MEM_POLL LoopTimes " +
                              std::to_string(op->loop_times) + " exceeds cap " +
                              std::to_string(policy.max_poll_loop_times));
    }
    std::uint64_t total = 0;
    bool overflow = false;
    if (op->delay_us != 0 &&
        op->loop_times > UINT64_MAX / op->delay_us) {
      overflow = true;
    } else {
      total = op->delay_us * op->loop_times;
    }
    if (overflow || total > policy.max_poll_total_timeout_us) {
      issues.emplace_back(
          IssueCode::PollTimeoutExceeded, record.offset + 11, record.opcode,
          "MEM_POLL worst-case blocking budget delay(" +
              std::to_string(op->delay_us) + ") * LoopTimes(" +
              std::to_string(op->loop_times) +
              (overflow ? ") overflows uint64" :
                          ") = " + std::to_string(total)) +
              " exceeds max poll timeout " +
              std::to_string(policy.max_poll_total_timeout_us) + " us");
    }
    break;
  }
  default:
    // Structural/unsupported opcodes are diagnosed by the decoder.
    break;
  }

  return issues;
}

VerificationReport VerifyTable(const std::uint8_t* data, std::size_t size,
                               const Policy& policy) {
  VerificationReport report;

  DecodeResult decoded = DecodeTable(data, size);
  report.table = std::move(decoded.table);

  for (Issue& issue : decoded.issues) {
    if (issue.code == IssueCode::TrailingBytesAfterTerminator &&
        !policy.reject_trailing_after_terminator) {
      continue;
    }
    report.issues.push_back(std::move(issue));
  }

  const std::uint32_t tableLength = report.table.header.table_length;
  if (policy.protected_buffer_limit != 0 &&
      static_cast<std::uint64_t>(tableLength) >
          policy.protected_buffer_limit) {
    report.issues.emplace_back(
        IssueCode::TableLengthExceedsPolicyLimit, 4, kTableOpcode,
        "TableLength=" + std::to_string(tableLength) +
            " exceeds host protected buffer limit " +
            std::to_string(policy.protected_buffer_limit));
  }

  // Policy evaluation over every decoded record.
  for (const Record& record : report.table.records) {
    std::vector<Issue> recordIssues = CheckRecordPolicy(record, policy);
    for (Issue& issue : recordIssues) {
      report.issues.push_back(std::move(issue));
    }
  }

  // Integrity digests + locked hash comparison.
  if (data != nullptr && tableLength != 0 &&
      static_cast<std::size_t>(tableLength) <= size) {
    report.digest_whole = DigestWholeTable(data, tableLength);
    report.digest_whole_computed = true;
    if (report.table.has_terminator) {
      report.digest_stream =
          DigestOpcodeStream(data, tableLength,
                             report.table.terminator_offset);
      report.digest_stream_computed = true;
    }

    if (policy.has_locked_hash) {
      const Sha256Digest& expected = policy.locked_sha256;
      const Sha256Digest& actual =
          policy.hash_scope == HashScope::WholeTable
              ? report.digest_whole
              : report.digest_stream;
      bool comparable = policy.hash_scope == HashScope::WholeTable ||
                         report.digest_stream_computed;
      if (!comparable ||
          !Sha256::ConstantTimeEqual(expected, actual)) {
        report.issues.emplace_back(
            IssueCode::DigestMismatch, 0, kTableOpcode,
            "SHA-256 " +
                std::string(policy.hash_scope == HashScope::WholeTable
                               ? "whole-table"
                               : "opcode-stream") +
                " digest does not match the boot-time locked hash");
      }
    }
  }

  report.valid = report.issues.empty();
  return report;
}

VerificationReport VerifyTable(const std::vector<std::uint8_t>& table,
                               const Policy& policy) {
  return VerifyTable(table.data(), table.size(), policy);
}

}  // namespace s3bs
