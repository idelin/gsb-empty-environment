// Explicit prototype nesting stack used by the iterative bytecode walker.
//
// The LuaJIT dump nests child prototypes inline inside KGC_CHILD constants:
// encountering BCDUMP_KGC_CHILD pushes a child body; the child's self-delimited
// body is followed by a return to the parent's KGC loop. Keeping the stack as
// an explicit data structure (instead of C++ recursion) gives us hard depth
// limits against nesting bombs and makes underflow/residual states observable
// and unit-testable.

#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "ljbcscan/ljbc_scan.hpp"

namespace ljbcscan::detail {

// Sink abstraction so the stack guard does not depend on ScanReport.
class FindingSink {
public:
  virtual ~FindingSink() = default;
  virtual void add(Finding finding) = 0;
};

struct ProtoStackFrame {
  uint32_t depth = 0;
  std::string path;
};

// Stack guard with balance counters. The scanner wires the underflow
// diagnostic into its Finding sink; the unit tests exercise it directly.
class ProtoStack {
public:
  explicit ProtoStack(Severity severity = Severity::Error)
      : severity_(severity) {}

  void push(uint32_t depth, std::string path) {
    frames_.push_back(ProtoStackFrame{depth, std::move(path)});
    ++push_count_;
    if (depth > max_depth_) max_depth_ = depth;
  }

  // Returns false and reports ProtoStackUnderflow when popping an empty stack.
  bool pop(FindingSink* sink = nullptr, uint64_t offset = 0) {
    if (frames_.empty()) {
      ++underflow_count_;
      if (sink != nullptr) {
        Finding finding;
        finding.code = Code::ProtoStackUnderflow;
        finding.severity = severity_;
        finding.code_name = code_name(Code::ProtoStackUnderflow);
        finding.message =
            "prototype stack pop without a matching BCDUMP_KGC_CHILD push";
        finding.offset = offset;
        sink->add(std::move(finding));
      }
      return false;
    }
    frames_.pop_back();
    ++pop_count_;
    return true;
  }

  bool empty() const { return frames_.empty(); }
  size_t size() const { return frames_.size(); }
  const ProtoStackFrame& back() const { return frames_.back(); }
  const std::vector<ProtoStackFrame>& frames() const { return frames_; }

  uint64_t push_count() const { return push_count_; }
  uint64_t pop_count() const { return pop_count_; }
  uint32_t max_depth() const { return max_depth_; }
  uint64_t underflow_count() const { return underflow_count_; }

private:
  Severity severity_;
  std::vector<ProtoStackFrame> frames_;
  uint64_t push_count_ = 0;
  uint64_t pop_count_ = 0;
  uint64_t underflow_count_ = 0;
  uint32_t max_depth_ = 0;
};

} // namespace ljbcscan::detail
