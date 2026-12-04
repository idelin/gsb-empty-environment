// Ordered negotiation transcript with a hash chain. Both ends of a loopback
// exchange record the same ordered sequence of canonical wire datagrams, so
// their chain hashes must match; any tampered or reordered message breaks the
// chain and/or the per-message AUTH verification.
#pragma once

#include "pana/sha256.hpp"

#include <utility>
#include <vector>

namespace pana {

class Transcript {
public:
    void append(bool outbound, Bytes wire) {
        entries_.push_back(Entry{outbound, std::move(wire)});
        Bytes chainInput;
        chainInput.reserve(chain_.size() + entries_.back().wire.size());
        chainInput.insert(chainInput.end(), chain_.begin(), chain_.end());
        chainInput.insert(chainInput.end(), entries_.back().wire.begin(),
                          entries_.back().wire.end());
        chain_ = sha256(chainInput);
    }

    struct Entry {
        bool outbound;
        Bytes wire;
    };

    const std::vector<Entry>& entries() const { return entries_; }
    std::size_t size() const { return entries_.size(); }
    const Bytes& chainHash() const { return chain_; }

    // Recompute the chain from scratch and compare with the stored hash.
    bool verifyChain() const {
        Bytes chain;
        for (const Entry& entry : entries_) {
            Bytes input;
            input.reserve(chain.size() + entry.wire.size());
            input.insert(input.end(), chain.begin(), chain.end());
            input.insert(input.end(), entry.wire.begin(), entry.wire.end());
            chain = sha256(input);
        }
        return constantTimeEqual(chain, chain_);
    }

    void clear() {
        entries_.clear();
        chain_.clear();
    }

private:
    std::vector<Entry> entries_;
    Bytes chain_;
};

}  // namespace pana
