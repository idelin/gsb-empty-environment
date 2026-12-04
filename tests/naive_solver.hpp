#ifndef PTAN_NAIVE_SOLVER_HPP
#define PTAN_NAIVE_SOLVER_HPP

#include "ptan/Program.h"

#include <algorithm>
#include <cstdint>
#include <set>
#include <vector>

namespace ptan_test {

// Independent oracle: a textbook chaotic fixed-point solver. It keeps
// dense ordered sets and repeatedly performs full scans of every
// constraint (including dynamic Load/Store/GEP/Call rules) until a
// complete round adds no bit. No worklist, sparse bitmap, SCC or DSU
// is involved, so exact set equality against ptan::Analysis is a strong
// differential correctness check.
class NaiveSolver {
public:
  explicit NaiveSolver(ptan::Program &program)
      : program_(program), points_(program.nodeCount()) {}

  void run() {
    for (const ptan::AddressOfConstraint &c :
         program_.addressOfConstraints()) {
      points_[c.dst].insert(c.target);
    }

    bool changed = true;
    while (changed) {
      changed = false;
      ensureCapacity();

      for (const ptan::AddressOfConstraint &c :
           program_.addressOfConstraints()) {
        if (points_[c.dst].insert(c.target).second) {
          changed = true;
        }
      }

      for (const ptan::CopyConstraint &c : program_.copyConstraints()) {
        mergeInto(points_[c.src], points_[c.dst], changed);
      }

      for (const ptan::LoadConstraint &c : program_.loadConstraints()) {
        for (ptan::NodeId object : points_[c.ptr]) {
          ensureCapacity();
          mergeInto(points_[object], points_[c.dst], changed);
        }
      }

      for (const ptan::StoreConstraint &c : program_.storeConstraints()) {
        for (ptan::NodeId object : points_[c.ptr]) {
          mergeInto(points_[c.src], points_[object], changed);
        }
      }

      for (const ptan::GepConstraint &c : program_.gepConstraints()) {
        // Snapshot bases: interning a GEP slot may grow the program and
        // resize the outer points vector, which must not happen while
        // iterating the base set's own range-for.
        std::vector<ptan::NodeId> bases(points_[c.basePtr].begin(),
                                       points_[c.basePtr].end());
        for (ptan::NodeId base : bases) {
          ptan::NodeId target =
              program_.internField(base, c.fieldIndex, c.arrayFold);
          ensureCapacity();
          if (points_[c.dst].insert(target).second) {
            changed = true;
          }
        }
      }

      for (const ptan::CallConstraint &c : program_.callConstraints()) {
        for (ptan::NodeId function_node : points_[c.callee]) {
          const ptan::FunctionInfo *info =
              program_.findFunction(function_node);
          if (info == nullptr) {
            continue;
          }
          const std::size_t count =
              std::min(c.args.size(), info->params.size());
          for (std::size_t i = 0; i < count; ++i) {
            mergeInto(points_[c.args[i]], points_[info->params[i]], changed);
          }
          mergeInto(points_[info->ret], points_[c.result], changed);
        }
      }

      ++rounds_;
    }
  }

  const std::set<ptan::NodeId> &pointsTo(ptan::NodeId node) const {
    return points_[node];
  }

  std::vector<ptan::NodeId> list(ptan::NodeId node) const {
    return std::vector<ptan::NodeId>(points_[node].begin(),
                                     points_[node].end());
  }

  uint64_t rounds() const { return rounds_; }

private:
  void ensureCapacity() {
    const uint32_t count = program_.nodeCount();
    if (points_.size() < static_cast<std::size_t>(count)) {
      points_.resize(count);
    }
  }

  static void mergeInto(const std::set<ptan::NodeId> &source,
                        std::set<ptan::NodeId> &destination, bool &changed) {
    for (ptan::NodeId node : source) {
      if (destination.insert(node).second) {
        changed = true;
      }
    }
  }

  ptan::Program &program_;
  std::vector<std::set<ptan::NodeId>> points_;
  uint64_t rounds_ = 0;
};

} // namespace ptan_test

#endif // PTAN_NAIVE_SOLVER_HPP
