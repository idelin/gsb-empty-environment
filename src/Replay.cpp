#include "s3boot_guard/Replay.hpp"

#include <algorithm>
#include <sstream>
#include <utility>

namespace s3bs {

namespace {

std::string HexU64Local(std::uint64_t value) {
  std::ostringstream out;
  out << "0x" << std::hex << value;
  return out.str();
}

}  // namespace

// ---------------------------------------------------------------------------
// SandboxBus
// ---------------------------------------------------------------------------

std::uint64_t SandboxBus::ReadMemory(std::uint64_t address, Width width) {
  const std::size_t wb = WidthBytes(width);
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < wb; ++i) {
    const auto it = memory_.find(address + i);
    const std::uint8_t byte = (it == memory_.end()) ? 0 : it->second;
    value |= static_cast<std::uint64_t>(byte) << (8 * i);
  }
  if (record_trace) {
    trace.push_back(Access{Access::Kind::MemoryRead, address, width, value});
  }
  return value;
}

void SandboxBus::WriteMemory(std::uint64_t address, Width width,
                             std::uint64_t value) {
  const std::size_t wb = WidthBytes(width);
  for (std::size_t i = 0; i < wb; ++i) {
    memory_[address + i] =
        static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU);
  }
  if (record_trace) {
    trace.push_back(Access{Access::Kind::MemoryWrite, address, width, value});
  }
}

std::uint64_t SandboxBus::ReadIo(std::uint16_t port, Width width) {
  const std::size_t wb = WidthBytes(width);
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < wb; ++i) {
    const std::size_t index = static_cast<std::size_t>(port) + i;
    const std::uint8_t byte =
        index < io_.size() ? io_[index] : static_cast<std::uint8_t>(0);
    value |= static_cast<std::uint64_t>(byte) << (8 * i);
  }
  if (record_trace) {
    trace.push_back(Access{Access::Kind::IoRead, port, width, value});
  }
  return value;
}

void SandboxBus::WriteIo(std::uint16_t port, Width width,
                         std::uint64_t value) {
  const std::size_t wb = WidthBytes(width);
  for (std::size_t i = 0; i < wb; ++i) {
    const std::size_t index = static_cast<std::size_t>(port) + i;
    if (index < io_.size()) {
      io_[index] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU);
    }
  }
  if (record_trace) {
    trace.push_back(Access{Access::Kind::IoWrite, port, width, value});
  }
}

std::uint64_t SandboxBus::ReadPciConfig(std::uint8_t bus, std::uint8_t device,
                                        std::uint8_t function,
                                        std::uint16_t reg, Width width) {
  const std::size_t wb = WidthBytes(width);
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < wb; ++i) {
    const auto it = pci_.find(PciKey(bus, device, function,
                                     static_cast<std::uint16_t>(reg + i)));
    const std::uint8_t byte = (it == pci_.end()) ? 0 : it->second;
    value |= static_cast<std::uint64_t>(byte) << (8 * i);
  }
  if (record_trace) {
    trace.push_back(Access{Access::Kind::PciRead,
                            EncodePciAddress(bus, device, function, reg), width,
                            value});
  }
  return value;
}

void SandboxBus::WritePciConfig(std::uint8_t bus, std::uint8_t device,
                                std::uint8_t function, std::uint16_t reg,
                                Width width, std::uint64_t value) {
  const std::size_t wb = WidthBytes(width);
  for (std::size_t i = 0; i < wb; ++i) {
    pci_[PciKey(bus, device, function,
                static_cast<std::uint16_t>(reg + i))] =
        static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU);
  }
  if (record_trace) {
    trace.push_back(Access{Access::Kind::PciWrite,
                           EncodePciAddress(bus, device, function, reg), width,
                           value});
  }
}

void SandboxBus::MemLoad(std::uint64_t address, const std::uint8_t* bytes,
                         std::size_t length) {
  for (std::size_t i = 0; i < length; ++i) {
    memory_[address + i] = bytes[i];
  }
}

void SandboxBus::MemStoreBytes(std::uint64_t address,
                               const std::vector<std::uint8_t>& bytes) {
  MemLoad(address, bytes.data(), bytes.size());
}

std::uint8_t SandboxBus::MemPeek8(std::uint64_t address) const {
  const auto it = memory_.find(address);
  return it == memory_.end() ? 0 : it->second;
}

std::uint32_t SandboxBus::MemPeek32(std::uint64_t address) const {
  std::uint32_t value = 0;
  for (int i = 0; i < 4; ++i) {
    const auto it = memory_.find(address + static_cast<std::uint64_t>(i));
    const std::uint8_t byte = (it == memory_.end()) ? 0 : it->second;
    value |= static_cast<std::uint32_t>(byte) << (8 * i);
  }
  return value;
}

std::uint64_t SandboxBus::MemPeek64(std::uint64_t address) const {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    const auto it = memory_.find(address + static_cast<std::uint64_t>(i));
    const std::uint8_t byte = (it == memory_.end()) ? 0 : it->second;
    value |= static_cast<std::uint64_t>(byte) << (8 * i);
  }
  return value;
}

std::uint8_t SandboxBus::IoPeek8(std::uint16_t port) const {
  return io_[port];
}

std::uint32_t SandboxBus::IoPeek32(std::uint16_t port) const {
  std::uint32_t value = 0;
  for (int i = 0; i < 4; ++i) {
    value |= static_cast<std::uint32_t>(io_[static_cast<std::size_t>(port) + i])
             << (8 * i);
  }
  return value;
}

std::uint8_t SandboxBus::PciPeek8(std::uint8_t bus, std::uint8_t device,
                                  std::uint8_t function,
                                  std::uint16_t reg) const {
  const auto it = pci_.find(PciKey(bus, device, function, reg));
  return it == pci_.end() ? 0 : it->second;
}

std::uint32_t SandboxBus::PciPeek32(std::uint8_t bus, std::uint8_t device,
                                    std::uint8_t function,
                                    std::uint16_t reg) const {
  std::uint32_t value = 0;
  for (int i = 0; i < 4; ++i) {
    const auto it =
        pci_.find(PciKey(bus, device, function,
                         static_cast<std::uint16_t>(reg + i)));
    const std::uint8_t byte = (it == pci_.end()) ? 0 : it->second;
    value |= static_cast<std::uint32_t>(byte) << (8 * i);
  }
  return value;
}

// ---------------------------------------------------------------------------
// Replayer
// ---------------------------------------------------------------------------

namespace {

void FailReplay(ReplayResult& result, std::size_t index, std::uint8_t opcode,
                IssueCode status, const std::string& message) {
  result.runtime_status = status;
  result.runtime_message = message;
  result.steps.push_back(ReplayStep{index, opcode, status, message});
}

}  // namespace

ReplayResult ReplayTable(const VerificationReport& report,
                         const Policy& policy, IExecutionBus& bus,
                         ReplayOptions options) {
  ReplayResult result;

  if (options.require_verified && !report.valid) {
    result.policy_blocked = true;
    if (!report.issues.empty()) {
      result.block_issue = report.issues.front();
    }
    result.runtime_status = IssueCode::ReportNotVerified;
    result.runtime_message =
        "refusing to replay a table that failed verification";
    result.steps.push_back(
        ReplayStep{0, kTableOpcode, IssueCode::ReportNotVerified,
                   result.runtime_message});
    return result;
  }

  const std::vector<Record>& records = report.table.records;

  for (std::size_t index = 0; index < records.size(); ++index) {
    const Record& record = records[index];

    // Defense-in-depth: re-run the policy immediately before execution.
    std::vector<Issue> policyIssues = CheckRecordPolicy(record, policy);
    if (!policyIssues.empty()) {
      result.policy_blocked = true;
      result.block_issue = policyIssues.front();
      result.steps.push_back(ReplayStep{index, record.opcode,
                                        policyIssues.front().code,
                                        policyIssues.front().message});
      return result;
    }

    std::string detail;
    bool abort = false;

    switch (static_cast<Opcode>(record.opcode)) {
    case Opcode::MemWrite:
    case Opcode::IoWrite:
    case Opcode::PciConfigWrite: {
      const auto* op = std::get_if<WriteOperands>(&record.payload);
      if (op == nullptr) {
        FailReplay(result, index, record.opcode, IssueCode::ReplayBusError,
                   "write record has no decoded operands");
        abort = true;
        break;
      }
      const std::size_t wb = WidthBytes(op->width);
      for (std::uint32_t i = 0; i < op->count; ++i) {
        const std::size_t elementOffset = static_cast<std::size_t>(i) * wb;
        if (elementOffset + wb > op->data.size()) {
          FailReplay(result, index, record.opcode, IssueCode::ReplayBusError,
                     "operand data shorter than Count*Width");
          abort = true;
          break;
        }
        const std::uint64_t value = LeReadWidth(op->data.data() + elementOffset, wb);
        const std::uint64_t target =
            op->address + static_cast<std::uint64_t>(i) * wb;
        if (target < op->address) {
          FailReplay(result, index, record.opcode, IssueCode::IntegerOverflow,
                     "write target address overflow");
          abort = true;
          break;
        }

        if (record.Is(Opcode::MemWrite)) {
          bus.WriteMemory(target, op->width, value);
        } else if (record.Is(Opcode::IoWrite)) {
          if (target + wb > 0x10000ULL) {
            FailReplay(result, index, record.opcode,
                       IssueCode::ReplayBusError,
                       "I/O write span exceeds 16-bit port space at " +
                           HexU64Local(target));
            abort = true;
            break;
          }
          bus.WriteIo(static_cast<std::uint16_t>(target), op->width, value);
        } else {
          const PciAddress pci = DecodePciAddress(op->address);
          const std::uint64_t reg64 =
              static_cast<std::uint64_t>(pci.reg) +
              static_cast<std::uint64_t>(i) * wb;
          if (reg64 + wb > 0x1000ULL) {
            FailReplay(result, index, record.opcode,
                       IssueCode::ReplayBusError,
                       "PCI config write span exceeds 4 KiB config space at reg " +
                           HexU64Local(reg64));
            abort = true;
            break;
          }
          bus.WritePciConfig(pci.bus, pci.device, pci.function,
                             static_cast<std::uint16_t>(reg64), op->width, value);
        }
      }
      if (!abort) {
        detail = "wrote " + std::to_string(op->count) + " x " +
                 std::to_string(WidthBytes(op->width)) + "-byte element(s) at " +
                 HexU64Local(op->address);
      }
      break;
    }

    case Opcode::MemReadWrite:
    case Opcode::IoReadWrite:
    case Opcode::PciConfigReadWrite: {
      const auto* op = std::get_if<ReadWriteOperands>(&record.payload);
      if (op == nullptr) {
        FailReplay(result, index, record.opcode, IssueCode::ReplayBusError,
                   "read-write record has no decoded operands");
        abort = true;
        break;
      }
      const std::uint64_t current =
          record.Is(Opcode::MemReadWrite)
              ? bus.ReadMemory(op->address, op->width)
              : record.Is(Opcode::IoReadWrite)
                    ? bus.ReadIo(static_cast<std::uint16_t>(op->address),
                                 op->width)
                    : [&] {
                        const PciAddress pci = DecodePciAddress(op->address);
                        return bus.ReadPciConfig(pci.bus, pci.device,
                                                  pci.function, pci.reg,
                                                  op->width);
                      }();
      const std::uint64_t updated = (current & op->mask) | op->data;
      if (record.Is(Opcode::MemReadWrite)) {
        bus.WriteMemory(op->address, op->width, updated);
      } else if (record.Is(Opcode::IoReadWrite)) {
        bus.WriteIo(static_cast<std::uint16_t>(op->address), op->width, updated);
      } else {
        const PciAddress pci = DecodePciAddress(op->address);
        bus.WritePciConfig(pci.bus, pci.device, pci.function, pci.reg,
                           op->width, updated);
      }
      std::ostringstream detailStream;
      detailStream << "RMW at " << HexU64Local(op->address) << ": read="
                   << HexU64Local(current) << " mask=" << HexU64Local(op->mask)
                   << " data=" << HexU64Local(op->data) << " wrote="
                   << HexU64Local(updated);
      detail = detailStream.str();
      break;
    }

    case Opcode::MemPoll: {
      const auto* op = std::get_if<MemPollOperands>(&record.payload);
      if (op == nullptr) {
        FailReplay(result, index, record.opcode, IssueCode::ReplayBusError,
                   "MEM_POLL record has no decoded operands");
        abort = true;
        break;
      }
      bool ready = false;
      std::uint64_t iteration = 0;
      const std::uint64_t limit =
          std::min(op->loop_times, options.max_poll_iterations);
      for (; iteration < limit; ++iteration) {
        const std::uint64_t current = bus.ReadMemory(op->address, op->width);
        bool observerReady = false;
        if (options.poll_observer) {
          observerReady = options.poll_observer(record, current, iteration);
        }
        if (observerReady || ((current & op->mask) == op->value)) {
          ready = true;
          break;
        }
      }
      if (!ready) {
        FailReplay(result, index, record.opcode, IssueCode::ReplayPollTimeout,
                   "MEM_POLL at " + HexU64Local(op->address) +
                       " did not reach (value & mask)==expected within " +
                       std::to_string(limit) + " iteration(s)");
        return result;
      }
      detail = "poll ready after " + std::to_string(iteration + 1) +
               " access(es) at " + HexU64Local(op->address);
      break;
    }

    case Opcode::Dispatch:
    case Opcode::Dispatch2: {
      std::uint64_t entry = 0;
      std::uint64_t context = 0;
      if (record.Is(Opcode::Dispatch)) {
        const auto* op = std::get_if<DispatchOperands>(&record.payload);
        if (op == nullptr) {
          FailReplay(result, index, record.opcode, IssueCode::ReplayBusError,
                     "DISPATCH record has no decoded operands");
          abort = true;
          break;
        }
        entry = op->entry_point;
      } else {
        const auto* op = std::get_if<Dispatch2Operands>(&record.payload);
        if (op == nullptr) {
          FailReplay(result, index, record.opcode, IssueCode::ReplayBusError,
                     "DISPATCH_2 record has no decoded operands");
          abort = true;
          break;
        }
        entry = op->entry_point;
        context = op->context;
      }
      result.dispatch_calls.push_back(DispatchCall{index, entry, context});
      if (options.dispatch_handler && !options.dispatch_handler(entry, context)) {
        FailReplay(result, index, record.opcode,
                   IssueCode::ReplayDispatchHandlerFailed,
                   "host dispatch handler rejected entry " + HexU64Local(entry));
        return result;
      }
      detail = "dispatched approved entry " + HexU64Local(entry) +
               (record.Is(Opcode::Dispatch2)
                    ? (" context " + HexU64Local(context))
                    : std::string{});
      break;
    }

    case Opcode::Information: {
      const auto* op = std::get_if<InformationOperands>(&record.payload);
      detail = std::string("information: ") +
               (op != nullptr ? op->AsString() : std::string{});
      break;
    }

    default:
      FailReplay(result, index, record.opcode, IssueCode::UnsupportedOpcode,
                 "replay encountered unsupported opcode");
      return result;
    }

    if (abort) {
      return result;
    }
    result.executed_records = index + 1;
    result.steps.push_back(ReplayStep{index, record.opcode, IssueCode::Ok,
                                      std::move(detail)});
  }

  result.completed = true;
  return result;
}

ReplayResult VerifyAndReplay(const std::vector<std::uint8_t>& table,
                            const Policy& policy, IExecutionBus& bus,
                            ReplayOptions options) {
  VerificationReport report = VerifyTable(table, policy);
  return ReplayTable(report, policy, bus, std::move(options));
}

}  // namespace s3bs
