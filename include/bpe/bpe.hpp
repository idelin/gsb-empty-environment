// SPDX-License-Identifier: MIT
//
// bpe/bpe.hpp - Pure standard-library C++17 byte-level BPE merge engine.
//
// The engine implements the reference semantics literally:
//   * the initial sequence is one token per raw input byte (id == byte value);
//   * each round scans every adjacent pair and selects the pair with the
//     smallest merge priority rank (line order in the vocab file, 0 = highest);
//     ties between several occurrences of the same pair resolve to the
//     leftmost occurrence (smallest byte offset);
//   * exactly that one occurrence is merged into the rule's result token and
//     the next round restarts;
//   * every emitted token carries the half-open byte range [start, end) of
//     the original UTF-8 / raw byte stream it covers.
//
// The hot encode path only touches integer arrays owned by a reusable Scratch
// object; it never constructs temporary std::string / heap string objects.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bpe {

/// One encoded token. Offsets are byte offsets into the exact input buffer
/// passed to Encoder::encode* (half-open interval [start, end)).
struct Token {
    uint32_t id = 0;     ///< Integer token id from the vocab.
    uint32_t start = 0;  ///< First byte offset (inclusive).
    uint32_t end = 0;    ///< One-past-last byte offset (exclusive).
};

/// An explicit priority-ordered merge rule. Rank is the rule's index in the
/// Vocab (0-based, 0 = highest priority).
struct Rule {
    uint32_t left = 0;
    uint32_t right = 0;
    uint32_t result = 0;
};

/// Ordered merge-priority vocabulary plus its pair -> (rank, result) index.
/// Instances are cheap to copy/share (the index is held via shared state).
class Vocab {
public:
    /// Internal implementation type; its full definition is private to
    /// bpe.cpp. Exposed as a forward declaration for the engine TU.
    struct Impl;

    Vocab();

    /// Build a vocabulary from explicit id-level rules. `rules[i]` has rank i.
    static Vocab fromRules(std::vector<Rule> rules);

    /// Load the ordered merge file. See docs/FORMAT.md for the accepted
    /// syntax. Throws std::runtime_error on I/O or parse errors.
    static Vocab loadMergeFile(const std::string& path);

    /// Number of ordered merge rules (rank domain is [0, ruleCount)).
    uint32_t ruleCount() const;

    /// True when the table is a well-formed ordered BPE merge hierarchy:
    /// every rule pair is unique and every token referenced by a rule is
    /// either a raw byte or the result of an earlier (higher-priority) rule.
    /// Such tables admit the linear rank-sweep fast path; arbitrary priority
    /// maps still use the exact general heap scheduler.
    bool monotonic() const;

    /// Look up an adjacent token-id pair. Returns true and fills rank/result
    /// when the pair has a merge rule.
    bool lookup(uint32_t left, uint32_t right,
                uint32_t& rank, uint32_t& result) const;

    /// The raw byte -> initial token id map. Default convention is identity
    /// (byte value 0..255).
    uint32_t byteTokenId(uint8_t byte) const;

    /// Human-readable description of the load origin (for diagnostics).
    const std::string& source() const;

private:
    std::shared_ptr<Impl> impl_;

    explicit Vocab(std::shared_ptr<Impl> impl);
    friend class Encoder;
};

/// Reusable working storage for Encoder::encodeInto. All arrays are reused
/// across calls (batch loops / streaming hosts) to keep the hot path
/// allocation-free apart from result growth.
class Scratch {
public:
    Scratch();
    ~Scratch();
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    Scratch(Scratch&&) noexcept;
    Scratch& operator=(Scratch&&) noexcept;

private:
    struct Data;
    std::unique_ptr<Data> data_;
    friend class Encoder;
};

/// The BPE encoder. Thread-safety: one Encoder may be used concurrently from
/// multiple threads only with per-thread Scratch/output; the Vocab itself is
/// immutable and safe for concurrent reads.
class Encoder {
public:
    explicit Encoder(Vocab vocab);

    const Vocab& vocab() const;

    /// One-shot encode of a raw byte buffer. Convenience wrapper around
    /// encodeInto with a private Scratch.
    std::vector<Token> encode(const uint8_t* data, std::size_t length) const;
    std::vector<Token> encode(const char* data, std::size_t length) const;
    std::vector<Token> encode(const std::string& text) const;

    /// Core batch entry point. `out` is cleared and receives tokens in stream
    /// order; `scratch` retains capacity for reuse. On success every output
    /// token satisfies end > start and the token spans partition [0, length).
    void encodeInto(const uint8_t* data, std::size_t length,
                    std::vector<Token>& out, Scratch& scratch) const;

private:
    Vocab vocab_;
};

/// Library version string (e.g. "1.0.0").
const char* version() noexcept;

} // namespace bpe
