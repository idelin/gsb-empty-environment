#pragma once
#ifndef TMPM_TENSOR_MEMORY_PLANNER_HPP
#define TMPM_TENSOR_MEMORY_PLANNER_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tmpm {

using TensorId = std::uint32_t;
using OpId = std::uint32_t;
using GroupId = std::uint32_t;

inline constexpr TensorId kInvalidTensorId = UINT32_MAX;
inline constexpr GroupId kInvalidGroupId = UINT32_MAX;
inline constexpr std::uint64_t kInvalidOffset = UINT64_MAX;

// Where a tensor's storage lives. Arena tensors receive offsets in the single
// planner-managed arena. External tensors describe constants and boundaries
// whose storage is owned outside the planner.
enum class TensorStorage : std::uint8_t {
    Arena = 0,
    External = 1,
};

// Semantic role used for boundary lifetime handling.
enum class TensorRole : std::uint8_t {
    Temporary = 0,
    PersistentConstant = 1,
    GraphInput = 2,
    GraphOutput = 3,
};

// Operation kind. View/Slice operations implicitly alias their first input
// and first output. Explicit AliasRelation entries can express arbitrary
// multi-level view chains as well.
enum class OpKind : std::uint8_t {
    Generic = 0,
    View = 1,
    Slice = 2,
    Reshape = 3,
};

enum class PackingPolicy : std::uint8_t {
    // Deterministic size-descending class order and best-fit aligned offsets.
    SizeDescendingBestFit = 0,
};

struct TensorSpec {
    std::string name;
    std::uint64_t size_bytes = 0;
    std::uint32_t alignment = 1;
    TensorStorage storage = TensorStorage::Arena;
    TensorRole role = TensorRole::Temporary;

    // < 0 means that the planner creates a private alias group. A non-negative
    // value groups tensors that share one underlying buffer.
    std::int64_t alias_group = -1;

    // Byte displacement of this tensor from the origin of its alias backing
    // storage. This is the cumulative root-relative offset for View/Slice.
    std::uint64_t alias_offset = 0;

    // Keep the tensor alive through the last graph operation. GraphOutput has
    // the same effect by default.
    bool keep_until_graph_end = false;
};

struct AliasRelation {
    TensorId base = kInvalidTensorId;
    TensorId alias = kInvalidTensorId;

    // Root-relative byte offset of `alias` inside the shared backing buffer.
    std::uint64_t byte_offset = 0;
};

struct InPlacePair {
    TensorId input = kInvalidTensorId;
    TensorId output = kInvalidTensorId;
};

struct OpSpec {
    std::string name;
    std::vector<TensorId> inputs;
    std::vector<TensorId> outputs;
    OpKind kind = OpKind::Generic;

    // When true and no explicit pairs are supplied, the planner considers
    // inputs[0] -> outputs[0] as a candidate in-place reuse.
    bool in_place = false;

    // Explicit in-place candidates attached to this operation.
    std::vector<InPlacePair> in_place_pairs;
};

struct GraphSpec {
    std::string name;
    std::vector<TensorSpec> tensors;
    std::vector<OpSpec> ops;
    std::vector<AliasRelation> aliases;
    PackingPolicy packing_policy = PackingPolicy::SizeDescendingBestFit;
};

struct LifetimeInterval {
    OpId first_op = 0;
    OpId last_op = 0;
};

struct TensorAllocation {
    TensorId id = kInvalidTensorId;
    std::string name;
    TensorStorage storage = TensorStorage::Arena;
    TensorRole role = TensorRole::Temporary;

    // Final arena offset. kInvalidOffset for external tensors.
    std::uint64_t offset = kInvalidOffset;
    std::uint64_t size_bytes = 0;
    std::uint32_t alignment = 1;

    // Precise per-tensor closed lifetime derived from producers/consumers.
    LifetimeInterval lifetime{};

    // Original View/Slice alias cluster.
    GroupId alias_group = kInvalidGroupId;

    // Final physical sharing class: alias cluster plus certified in-place
    // reuse edges connected by weighted placement constraints.
    GroupId storage_group = kInvalidGroupId;

    bool alias_merged = false;
    bool in_place_reused = false;
};

struct ReuseDecision {
    OpId op = kInvalidTensorId;
    TensorId input = kInvalidTensorId;
    TensorId output = kInvalidTensorId;
    bool accepted = false;
    std::string reason;
};

struct CertificateReport {
    bool valid = false;
    std::uint64_t arena_size_bytes = 0;
    std::size_t arena_tensor_count = 0;
    std::size_t lifetime_pair_checks = 0;
    std::size_t intentional_sharing_exemptions = 0;

    // Empty when valid. Machine-readable enough for tests and CI.
    std::vector<std::string> errors;
    std::vector<std::string> notes;
};

struct PlanResult {
    bool ok = false;
    std::string error;

    // One entry per GraphSpec::tensors entry, in tensor-id order.
    std::vector<TensorAllocation> allocations;
    std::vector<ReuseDecision> reuse_decisions;
    CertificateReport certificate;

    std::uint64_t arena_size_bytes = 0;

    // Deterministic bump-allocator cost if every arena tensor is allocated
    // independently in id order with its own alignment.
    std::uint64_t sequential_baseline_bytes = 0;
};

// Validate graph structure and topological producer/consumer ordering.
std::vector<std::string> validateGraph(const GraphSpec& graph);

// Derive lifetimes, alias groups, safe in-place reuse, and pack all arena
// tensors into one deterministic arena. The returned certificate is checked
// before planGraph returns success.
PlanResult planGraph(const GraphSpec& graph);

// Independent formal certificate checker. It recomputes lifetimes and sharing
// relations from the graph and verifies alignment plus pairwise disjointness.
CertificateReport verifyCertificate(const GraphSpec& graph, const PlanResult& plan);

std::string formatCertificate(const CertificateReport& certificate);

// Small construction helpers for tests, examples, and embedders.
TensorSpec makeTensor(std::string name,
                     std::uint64_t size_bytes,
                     std::uint32_t alignment = 1);
TensorSpec makePersistentConstant(std::string name,
                                  std::uint64_t size_bytes,
                                  std::uint32_t alignment = 1);
TensorSpec makeGraphInput(std::string name,
                          std::uint64_t size_bytes,
                          std::uint32_t alignment = 1);
TensorSpec makeGraphOutput(std::string name,
                           std::uint64_t size_bytes,
                           std::uint32_t alignment = 1);

}  // namespace tmpm

#endif
