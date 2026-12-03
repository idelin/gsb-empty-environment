// tss.hpp — Embeddable C++17 Tuple Space Search (TSS) classifier with
// safe Megaflow mask derivation. Standard library only.
//
// Concepts implemented here:
//   * Rules carry a fixed-width 128-bit match key plus an arbitrary
//     wildcard mask (1 bit = exact match, 0 bit = wildcard) and a priority.
//   * Rules are automatically grouped into independent mask subtables
//     ("Tuples") keyed by the full mask fingerprint.
//   * Tuples are scanned in descending order of their current maximum
//     priority, with the mandated early-stop pruning: once the best hit
//     priority is >= the highest priority still reachable in unscanned
//     tuples, scanning terminates.
//   * Megaflow derivation walks a bit-level prefix trie over the packet and
//     records, for every strictly higher-priority rule, the staged bit mask
//     that must be retained to prove that rule cannot match any packet in
//     the cached region. A redundancy-elimination pass (and an optional exact
//     cardinality minimizer) yields the minimal sufficient mask.
//   * TssClassifier keeps a staged rule table and publishes immutable
//     TssSnapshot versions; readers acquire a snapshot through an atomic
//     shared_ptr swap (RCU-style visibility).

#pragma once

#include <atomic>
#include <array>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <unordered_map>
#include <vector>

namespace tss {

// ---------------------------------------------------------------------------
// Fixed-width bit vector (128 bits = 2 x uint64).
//
// Bit position `p` is ordered MSB-first inside the whole 128-bit sequence:
//   word index = p / 64, bit shift = 63 - (p % 64).
// This makes positions 0..N-1 behave like the leftmost N characters of a
// binary string, so prefixes are contiguous and lexicographic ordering of
// the words matches bit-position ordering.
// ---------------------------------------------------------------------------
class Bits128 {
public:
    static constexpr size_t kBits = 128;
    static constexpr size_t kWords = kBits / 64;

    Bits128() = default;

    static Bits128 bitMask(size_t pos) {
        Bits128 result;
        result.setBit(pos);
        return result;
    }

    static Bits128 fromWords(uint64_t firstWord, uint64_t secondWord) {
        Bits128 result;
        result.words_[0] = firstWord;
        result.words_[1] = secondWord;
        return result;
    }

    // Parse a binary string whose character at index i maps to bit position i.
    // Characters other than '0'/'1' are rejected.
    static Bits128 fromBitString(const std::string& text) {
        if (text.size() > kBits) {
            throw std::invalid_argument("tss::Bits128::fromBitString: string exceeds 128 bits");
        }
        Bits128 result;
        for (size_t i = 0; i < text.size(); ++i) {
            if (text[i] == '1') {
                result.setBit(i);
            } else if (text[i] != '0') {
                throw std::invalid_argument("tss::Bits128::fromBitString: only 0/1 allowed");
            }
        }
        return result;
    }

    bool get(size_t pos) const {
        return (words_[pos >> 6] >> (63U - (pos & 63U))) & 1ULL;
    }

    void set(size_t pos, bool value) {
        if (value) {
            setBit(pos);
        } else {
            clearBit(pos);
        }
    }

    void setBit(size_t pos) {
        words_[pos >> 6] |= 1ULL << (63U - (pos & 63U));
    }

    void clearBit(size_t pos) {
        words_[pos >> 6] &= ~(1ULL << (63U - (pos & 63U)));
    }

    bool any() const { return (words_[0] | words_[1]) != 0ULL; }
    bool none() const { return (words_[0] | words_[1]) == 0ULL; }

    size_t popcount() const {
        return static_cast<size_t>(__builtin_popcountll(words_[0])) +
               static_cast<size_t>(__builtin_popcountll(words_[1]));
    }

    Bits128 operator&(const Bits128& other) const {
        Bits128 result;
        result.words_[0] = words_[0] & other.words_[0];
        result.words_[1] = words_[1] & other.words_[1];
        return result;
    }

    Bits128 operator|(const Bits128& other) const {
        Bits128 result;
        result.words_[0] = words_[0] | other.words_[0];
        result.words_[1] = words_[1] | other.words_[1];
        return result;
    }

    Bits128 operator^(const Bits128& other) const {
        Bits128 result;
        result.words_[0] = words_[0] ^ other.words_[0];
        result.words_[1] = words_[1] ^ other.words_[1];
        return result;
    }

    Bits128& operator&=(const Bits128& other) {
        words_[0] &= other.words_[0];
        words_[1] &= other.words_[1];
        return *this;
    }

    Bits128& operator|=(const Bits128& other) {
        words_[0] |= other.words_[0];
        words_[1] |= other.words_[1];
        return *this;
    }

    bool operator==(const Bits128& other) const {
        return words_[0] == other.words_[0] && words_[1] == other.words_[1];
    }

    bool operator!=(const Bits128& other) const { return !(*this == other); }

    // Lexicographic order over bit positions (MSB-first), used for a
    // deterministic tie-break when tuple priorities are equal.
    bool operator<(const Bits128& other) const {
        if (words_[0] != other.words_[0]) {
            return words_[0] < other.words_[0];
        }
        return words_[1] < other.words_[1];
    }

    uint64_t word(size_t index) const { return words_[index]; }

    std::string toBitString(size_t length = kBits) const {
        if (length > kBits) {
            throw std::invalid_argument("tss::Bits128::toBitString: length exceeds 128");
        }
        std::string text(length, '0');
        for (size_t p = 0; p < length; ++p) {
            if (get(p)) {
                text[p] = '1';
            }
        }
        return text;
    }

    std::string toHex() const {
        static const char kDigits[] = "0123456789abcdef";
        std::string text(32, '0');
        for (size_t w = 0; w < kWords; ++w) {
            const uint64_t value = words_[w];
            for (size_t nibble = 0; nibble < 16; ++nibble) {
                const unsigned shift = static_cast<unsigned>(60 - nibble * 4);
                const size_t digit = static_cast<size_t>((value >> shift) & 0xFULL);
                text[w * 16 + nibble] = kDigits[digit];
            }
        }
        return text;
    }

private:
    std::array<uint64_t, kWords> words_{};
};

struct Bits128Hash {
    size_t operator()(const Bits128& bits) const noexcept {
        uint64_t hash = 0x9e3779b97f4a7c15ULL;
        auto mixWord = [&hash](uint64_t value) {
            value ^= value >> 30;
            value *= 0xbf58476d1ce4e5b9ULL;
            value ^= value >> 27;
            value *= 0x94d049bb133111ebULL;
            value ^= value >> 31;
            hash ^= value + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
        };
        mixWord(bits.word(0));
        mixWord(bits.word(1));
        return static_cast<size_t>(hash);
    }
};

// ---------------------------------------------------------------------------
// Classic IPv4 five-tuple layout inside the 128-bit key (104 used bits).
//
//   positions  0..31  source IPv4 address   (field MSB at position 0)
//   positions 32..63  destination IPv4
//   positions 64..71  IP protocol
//   positions 72..87  source transport port
//   positions 88..103 destination transport port
//   positions 104..127 reserved (always zero in this adapter)
//
// Field mask values use the ordinary integer bit order (1 = exact), e.g.
// 0xFFFFFF00 is a /24 prefix mask for an IPv4 field.
// ---------------------------------------------------------------------------
constexpr size_t kSrcIpOffset = 0;
constexpr size_t kDstIpOffset = 32;
constexpr size_t kProtoOffset = 64;
constexpr size_t kSrcPortOffset = 72;
constexpr size_t kDstPortOffset = 88;

inline void encodeField(Bits128& bits, size_t offset, size_t width, uint64_t value) {
    for (size_t bit = 0; bit < width; ++bit) {
        const bool on = ((value >> bit) & 1ULL) != 0;
        bits.set(offset + width - 1U - bit, on);
    }
}

inline uint64_t decodeField(const Bits128& bits, size_t offset, size_t width) {
    uint64_t value = 0;
    for (size_t bit = 0; bit < width; ++bit) {
        if (bits.get(offset + width - 1U - bit)) {
            value |= 1ULL << bit;
        }
    }
    return value;
}

struct FiveTuple {
    uint32_t srcIp = 0;
    uint32_t dstIp = 0;
    uint8_t proto = 0;
    uint16_t srcPort = 0;
    uint16_t dstPort = 0;
};

struct FiveTupleMask {
    uint32_t srcIpMask = 0xFFFFFFFFU;
    uint32_t dstIpMask = 0xFFFFFFFFU;
    uint8_t protoMask = 0xFFU;
    uint16_t srcPortMask = 0xFFFFU;
    uint16_t dstPortMask = 0xFFFFU;
};

inline Bits128 encodeFiveTuple(const FiveTuple& tuple) {
    Bits128 key;
    encodeField(key, kSrcIpOffset, 32, static_cast<uint64_t>(tuple.srcIp));
    encodeField(key, kDstIpOffset, 32, static_cast<uint64_t>(tuple.dstIp));
    encodeField(key, kProtoOffset, 8, static_cast<uint64_t>(tuple.proto));
    encodeField(key, kSrcPortOffset, 16, static_cast<uint64_t>(tuple.srcPort));
    encodeField(key, kDstPortOffset, 16, static_cast<uint64_t>(tuple.dstPort));
    return key;
}

inline Bits128 encodeFiveTupleMask(const FiveTupleMask& mask) {
    Bits128 result;
    encodeField(result, kSrcIpOffset, 32, static_cast<uint64_t>(mask.srcIpMask));
    encodeField(result, kDstIpOffset, 32, static_cast<uint64_t>(mask.dstIpMask));
    encodeField(result, kProtoOffset, 8, static_cast<uint64_t>(mask.protoMask));
    encodeField(result, kSrcPortOffset, 16, static_cast<uint64_t>(mask.srcPortMask));
    encodeField(result, kDstPortOffset, 16, static_cast<uint64_t>(mask.dstPortMask));
    return result;
}

// Host-order IPv4 prefix mask: prefixLength in [0, 32].
inline uint32_t ipv4PrefixMask(int prefixLength) {
    if (prefixLength <= 0) {
        return 0U;
    }
    if (prefixLength >= 32) {
        return 0xFFFFFFFFU;
    }
    return 0xFFFFFFFFU << (32 - prefixLength);
}

// ---------------------------------------------------------------------------
// Rule model. `id == 0` asks the classifier to assign a unique id.
// `sequence` is assigned by the classifier at insertion and defines the
// deterministic tie order among equal-priority rules (earlier insertion wins
// inside a bucket / scan position).
// ---------------------------------------------------------------------------
struct Rule {
    uint64_t id = 0;
    uint64_t sequence = 0;
    Bits128 key;
    Bits128 mask;
    int priority = 0;
    uint64_t action = 0;
    std::string tag;
};

// Exact OpenFlow-style match: (packet XOR rule.key) restricted to the
// rule's significant mask bits must be zero.
inline bool ruleMatchesPacket(const Rule& rule, const Bits128& packet) {
    return ((packet ^ rule.key) & rule.mask).none();
}

// ---------------------------------------------------------------------------
// Lookup diagnostics.
// ---------------------------------------------------------------------------
struct TupleScanInfo {
    Bits128 fingerprint;
    size_t ruleCount = 0;
    int maxPriority = -1;
    bool scanned = false;
    bool hit = false;
    uint64_t hitRuleId = 0;
    int hitPriority = -1;
};

struct LookupTrace {
    uint64_t version = 0;
    size_t tuplesTotal = 0;
    size_t tuplesScanned = 0;
    size_t tuplesSkipped = 0;
    bool earlyStopped = false;
    int bestPriority = -1;
    uint64_t bestRuleId = 0;
    std::vector<TupleScanInfo> tuples;
};

struct TupleView {
    Bits128 fingerprint;
    size_t ruleCount = 0;
    int maxPriority = -1;
    uint64_t minSequence = 0;
};

// ---------------------------------------------------------------------------
// Megaflow derivation diagnostics.
// ---------------------------------------------------------------------------
struct MegaflowOptions {
    // When true, the derivation always attempts exhaustive cardinality
    // minimization whenever the number of candidate optional bits is at most
    // exactMaxBits; the resulting mask is provably globally minimal.
    bool exactMinimum = false;
    size_t exactMaxBits = 16;
    // Even with exactMinimum == false, automatically run the exhaustive
    // optimizer for very small candidate spaces so the default result is
    // cardinality-minimal whenever that is cheap.
    bool autoExactForSmallSpaces = true;
    size_t autoExactMaxBits = 12;
};

// One staged decision for a single higher-priority blocker rule.
struct StageRecord {
    uint64_t ruleId = 0;
    std::string tag;
    int priority = 0;
    Bits128 ruleMask;
    // All bits at which the packet differs from the rule key while the rule
    // constrains the bit: D = (packet ^ key) & mask. Non-empty for every
    // blocker because the winner is the actual best match.
    Bits128 discriminating;
    // First diverging bit level encountered by the MSB-first prefix walk.
    size_t firstDiffLevel = Bits128::kBits;
    // The single-bit staged mask retained at that level to cut the rule's
    // trie branch.
    Bits128 stagedBit;
    size_t stageLevel = Bits128::kBits;
    bool prunedByTrie = false;
};

// A trie level at which one staged bit was retained and a set of blocker
// rules were proven unable to match the packet's cached region.
struct StagedLevel {
    size_t level = 0;
    Bits128 stagedMask;
    std::vector<uint64_t> prunedRuleIds;
};

struct MegaflowResult {
    bool found = false;
    uint64_t winnerId = 0;
    std::string winnerTag;
    int winnerPriority = 0;
    uint64_t winnerAction = 0;

    Bits128 packet;
    Bits128 winnerMask;

    // Mask accumulated by the staged prefix-trie walk (winner mask plus the
    // first-divergence staged bits).
    Bits128 stagedMask;

    // Final answer after redundancy elimination / exact minimization. Every
    // bit set here is significant in the dataplane megaflow match.
    Bits128 mask;

    bool exactMinimum = false;
    bool safetyProven = false;
    size_t blockersConsidered = 0;
    std::vector<size_t> redundantBitsRemoved;
    std::vector<StageRecord> stages;
    std::vector<StagedLevel> levels;
    LookupTrace lookupTrace;
};

struct MegaflowVerification {
    bool safe = false;
    bool maskContainsWinnerMask = false;
    bool inclusionMinimal = false;
    size_t blockerCount = 0;
    size_t uncoveredCount = 0;
    std::vector<uint64_t> uncoveredRuleIds;
    size_t maskPopcount = 0;
    // Bits that could be wildcarded without breaking the safety proof.
    std::vector<size_t> removableBits;
};

// Returns true iff candidate region packet `candidate` belongs to the cache
// region anchored at `packet` under mega mask `mask`: every significant bit
// (mask == 1) is equal.
inline bool inMegaflowRegion(const Bits128& packet, const Bits128& mask,
                              const Bits128& candidate) {
    return (candidate & mask) == (packet & mask);
}

// A higher-priority rule that must be proven non-matching inside the
// megaflow region, together with its set of discriminating bit positions.
struct MegaflowBlocker {
    const Rule* rule = nullptr;
    Bits128 discriminating;
};

// Safety proof contract for a candidate mega mask:
//   1. every bit of the winner rule's own mask is retained so the winner
//      still matches every packet in the cached region;
//   2. each higher-priority blocker has at least one retained discriminating
//      bit, so no blocker can match any packet in the region.
inline bool megaflowProofHolds(const Rule& winner, const Bits128& mask,
                               const std::vector<MegaflowBlocker>& blockers) {
    if ((mask & winner.mask) != winner.mask) {
        return false;
    }
    for (const MegaflowBlocker& blocker : blockers) {
        if ((mask & blocker.discriminating).none()) {
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// TssSnapshot — immutable, fully indexed classification state.
// Built by TssClassifier::publish() or directly via build() for tests.
// ---------------------------------------------------------------------------
class TssSnapshot {
public:
    static std::shared_ptr<TssSnapshot> build(std::vector<Rule> rules, uint64_t version) {
        return std::make_shared<TssSnapshot>(std::move(rules), version);
    }

    TssSnapshot(std::vector<Rule> rules, uint64_t version)
        : rules_(std::move(rules)), version_(version) {
        indexTuples();
    }

    uint64_t version() const noexcept { return version_; }
    size_t ruleCount() const noexcept { return rules_.size(); }
    size_t tupleCount() const noexcept { return tuples_.size(); }

    const Rule* ruleById(uint64_t id) const {
        for (const Rule& rule : rules_) {
            if (rule.id == id) {
                return &rule;
            }
        }
        return nullptr;
    }

    std::vector<TupleView> tupleViews() const {
        std::vector<TupleView> views;
        views.reserve(tuples_.size());
        for (const Tuple& tuple : tuples_) {
            views.push_back(TupleView{tuple.fingerprint, tuple.ruleIndices.size(),
                                     tuple.maxPriority, tuple.minSequence});
        }
        return views;
    }

    // TSS lookup with priority-descending tuple scan and early-stop pruning.
    // The returned pointer owns no memory; it is valid as long as this
    // snapshot is alive (callers should hold the shared_ptr).
    const Rule* lookup(const Bits128& packet, LookupTrace* trace = nullptr) const {
        LookupTrace storage;
        LookupTrace& tr = (trace != nullptr) ? *trace : storage;
        tr = LookupTrace{};
        tr.version = version_;
        tr.tuplesTotal = tuples_.size();
        tr.tuples.reserve(tuples_.size());

        const Rule* best = nullptr;

        for (size_t ti = 0; ti < tuples_.size(); ++ti) {
            const Tuple& tuple = tuples_[ti];

            TupleScanInfo info;
            info.fingerprint = tuple.fingerprint;
            info.ruleCount = tuple.ruleIndices.size();
            info.maxPriority = tuple.maxPriority;

            // Mandated early-stop: tuples are sorted by descending max
            // priority, so tuple[ti].maxPriority is the highest priority any
            // unscanned tuple can still offer. A tie at the same priority is
            // won by the earlier scan position (documented tie semantics).
            if (best != nullptr && best->priority >= tuple.maxPriority) {
                info.scanned = false;
                tr.tuples.push_back(info);
                tr.earlyStopped = true;
                tr.tuplesSkipped = tuples_.size() - ti;
                break;
            }

            info.scanned = true;
            const Bits128 lookupKey = packet & tuple.fingerprint;
            auto bucketIt = tuple.buckets.find(lookupKey);
            const Rule* candidate = nullptr;
            if (bucketIt != tuple.buckets.end()) {
                // Every rule in this bucket shares the tuple mask and the
                // same masked key, hence every bucket rule matches. Pick the
                // highest priority; the first vector entry wins ties (vector
                // order follows rule insertion/input order).
                for (size_t ruleIndex : bucketIt->second) {
                    const Rule& rule = rules_[ruleIndex];
                    if (candidate == nullptr || rule.priority > candidate->priority) {
                        candidate = &rule;
                    }
                }
            }

            if (candidate != nullptr) {
                info.hit = true;
                info.hitRuleId = candidate->id;
                info.hitPriority = candidate->priority;
                if (best == nullptr || candidate->priority > best->priority) {
                    best = candidate;
                }
                // On equal priority the earlier scanned tuple/bucket wins;
                // we deliberately do not replace `best`.
            }

            tr.tuples.push_back(info);
        }

        tr.tuplesScanned = 0;
        for (const TupleScanInfo& info : tr.tuples) {
            if (info.scanned) {
                ++tr.tuplesScanned;
            }
        }
        tr.bestPriority = (best != nullptr) ? best->priority : -1;
        tr.bestRuleId = (best != nullptr) ? best->id : 0;
        return best;
    }

    // Independent linear full-table reference scan. Selection key is
    // (priority descending, sequence ascending). For globally unique
    // priorities this is exactly the TSS result; it is the oracle used by
    // the cross-check tests.
    const Rule* lookupLinear(const Bits128& packet) const {
        const Rule* best = nullptr;
        for (const Rule& rule : rules_) {
            if (!ruleMatchesPacket(rule, packet)) {
                continue;
            }
            if (best == nullptr || rule.priority > best->priority ||
                (rule.priority == best->priority && rule.sequence < best->sequence)) {
                best = &rule;
            }
        }
        return best;
    }

    // Derive the safe minimal Megaflow mask for `packet`.
    MegaflowResult deriveMegaflow(const Bits128& packet,
                                  MegaflowOptions options = MegaflowOptions{}) const {
        MegaflowResult result;
        result.packet = packet;

        const Rule* winner = lookup(packet, &result.lookupTrace);
        if (winner == nullptr) {
            return result;
        }

        result.found = true;
        result.winnerId = winner->id;
        result.winnerTag = winner->tag;
        result.winnerPriority = winner->priority;
        result.winnerAction = winner->action;
        result.winnerMask = winner->mask;

        // Collect every strictly higher-priority rule as a blocker, in TSS
        // scan order (tuple priority desc, then rule/insertion order).
        std::vector<MegaflowBlocker> blockers;
        for (const Tuple& tuple : tuples_) {
            // Tuples are sorted by descending max priority. Once a tuple's
            // maximum is not above the winner's priority, no later tuple can
            // contain a strictly higher-priority blocker.
            if (tuple.maxPriority <= winner->priority) {
                break;
            }
            for (size_t ruleIndex : tuple.ruleIndices) {
                const Rule& rule = rules_[ruleIndex];
                if (rule.priority <= winner->priority) {
                    continue;
                }
                Bits128 diff = (packet ^ rule.key) & rule.mask;
                blockers.push_back(MegaflowBlocker{&rule, diff});
            }
        }
        result.blockersConsidered = blockers.size();

        // ---- Staged/Prefix Trie Pruning walk -----------------------------
        // Walk bit levels MSB-first. Maintain the set of blockers not yet
        // proven non-matching. At a level where an active blocker constrains
        // the bit and the packet differs from the rule key, that trie branch
        // is cut: stage the single bit into the mega mask and prune the
        // blocker. Blockers that match at the level (or do not constrain it)
        // remain active for later levels.
        Bits128 mask = winner->mask;
        std::vector<StageRecord> records(blockers.size());
        std::vector<size_t> active;
        active.reserve(blockers.size());
        for (size_t i = 0; i < blockers.size(); ++i) {
            const Rule& rule = *blockers[i].rule;
            records[i].ruleId = rule.id;
            records[i].tag = rule.tag;
            records[i].priority = rule.priority;
            records[i].ruleMask = rule.mask;
            records[i].discriminating = blockers[i].discriminating;
            active.push_back(i);
        }

        for (size_t level = 0; level < Bits128::kBits && !active.empty(); ++level) {
            const Bits128 levelBit = Bits128::bitMask(level);
            std::vector<size_t> stillActive;
            std::vector<uint64_t> prunedIds;
            bool stageAtLevel = false;

            for (size_t blockerIndex : active) {
                const MegaflowBlocker& blocker = blockers[blockerIndex];
                const Rule& rule = *blocker.rule;
                if (rule.mask.get(level) && blocker.discriminating.get(level)) {
                    // First diverging constrained bit for this blocker.
                    StageRecord& record = records[blockerIndex];
                    record.firstDiffLevel = level;
                    record.stageLevel = level;
                    record.stagedBit = levelBit;
                    record.prunedByTrie = true;
                    prunedIds.push_back(rule.id);
                    stageAtLevel = true;
                } else {
                    stillActive.push_back(blockerIndex);
                }
            }

            if (stageAtLevel) {
                mask |= levelBit;
                StagedLevel stagedLevel;
                stagedLevel.level = level;
                stagedLevel.stagedMask = levelBit;
                stagedLevel.prunedRuleIds = std::move(prunedIds);
                result.levels.push_back(std::move(stagedLevel));
            }
            active.swap(stillActive);
        }

        result.stages = std::move(records);
        result.stagedMask = mask;

        // ---- Redundancy elimination (inclusion minimality) ---------------
        // The trie walk may stage a bit that later stages also discriminate
        // the same blocker. Remove each non-winner bit whenever the safety
        // proof still holds without it. A single ordered pass already yields
        // an inclusion-minimal mask because safety is monotone under bit
        // removal; the outer loop is a defensive fixed-point.
        std::vector<size_t> optionalBits;
        for (size_t p = 0; p < Bits128::kBits; ++p) {
            if (mask.get(p) && !winner->mask.get(p)) {
                optionalBits.push_back(p);
            }
        }

        bool removedAny = true;
        while (removedAny) {
            removedAny = false;
            for (size_t p : optionalBits) {
                if (!mask.get(p)) {
                    continue;
                }
                Bits128 trial = mask;
                trial.clearBit(p);
                if (megaflowProofHolds(*winner, trial, blockers)) {
                    mask = trial;
                    result.redundantBitsRemoved.push_back(p);
                    removedAny = true;
                }
            }
        }

        // ---- Exact cardinality minimization (small candidate spaces) -----
        // Candidate optional bits are exactly the positions outside the
        // winner mask that appear in any blocker's discriminating set.
        std::vector<size_t> candidateBits;
        for (size_t p = 0; p < Bits128::kBits; ++p) {
            if (winner->mask.get(p)) {
                continue;
            }
            for (const MegaflowBlocker& blocker : blockers) {
                if (blocker.discriminating.get(p)) {
                    candidateBits.push_back(p);
                    break;
                }
            }
        }
        const size_t exactLimit = options.exactMinimum
                                       ? options.exactMaxBits
                                       : options.autoExactMaxBits;
        const bool exactRequested =
            options.exactMinimum || options.autoExactForSmallSpaces;
        if (exactRequested && candidateBits.size() <= exactLimit &&
            candidateBits.size() < 64U) {
            const size_t count = candidateBits.size();
            const size_t subsetCount = size_t(1) << count;
            Bits128 bestSelection;
            size_t bestPopcount = Bits128::kBits + 1U;
            for (size_t subset = 0; subset < subsetCount; ++subset) {
                Bits128 selection;
                size_t selectedCount = 0;
                for (size_t i = 0; i < count; ++i) {
                    if ((subset >> i) & 1ULL) {
                        selection.setBit(candidateBits[i]);
                        ++selectedCount;
                    }
                }
                Bits128 trial = winner->mask | selection;
                if (selectedCount >= bestPopcount) {
                    continue;
                }
                if (megaflowProofHolds(*winner, trial, blockers)) {
                    bestPopcount = selectedCount;
                    bestSelection = selection;
                }
            }
            mask = winner->mask | bestSelection;
            result.exactMinimum = true;
        }

        result.mask = mask;
        result.safetyProven = megaflowProofHolds(*winner, mask, blockers);
        return result;
    }

    // Independently verify a produced MegaflowResult against the proof
    // contract and check inclusion minimality of the final mask.
    MegaflowVerification verifyMegaflow(const MegaflowResult& result) const {
        MegaflowVerification verification;
        verification.maskPopcount = result.mask.popcount();
        if (!result.found) {
            return verification;
        }
        const Rule* winner = ruleById(result.winnerId);
        if (winner == nullptr) {
            return verification;
        }

        verification.maskContainsWinnerMask =
            (result.mask & winner->mask) == winner->mask;

        std::vector<Bits128> diffs;
        for (const Tuple& tuple : tuples_) {
            if (tuple.maxPriority <= winner->priority) {
                break;
            }
            for (size_t ruleIndex : tuple.ruleIndices) {
                const Rule& rule = rules_[ruleIndex];
                if (rule.priority <= winner->priority) {
                    continue;
                }
                Bits128 diff = (result.packet ^ rule.key) & rule.mask;
                diffs.push_back(diff);
                ++verification.blockerCount;
                if ((result.mask & diff).none()) {
                    ++verification.uncoveredCount;
                    verification.uncoveredRuleIds.push_back(rule.id);
                }
            }
        }

        verification.safe = verification.maskContainsWinnerMask &&
                            verification.uncoveredCount == 0;

        // Inclusion-minimality: every retained bit outside the winner's own
        // mandatory mask must be indispensable for the proof.
        verification.inclusionMinimal = true;
        for (size_t p = 0; p < Bits128::kBits; ++p) {
            if (!result.mask.get(p) || winner->mask.get(p)) {
                continue;
            }
            Bits128 trial = result.mask;
            trial.clearBit(p);
            bool stillSafe = (trial & winner->mask) == winner->mask;
            if (stillSafe) {
                for (const Bits128& diff : diffs) {
                    if ((trial & diff).none()) {
                        stillSafe = false;
                        break;
                    }
                }
            }
            if (stillSafe) {
                verification.inclusionMinimal = false;
                verification.removableBits.push_back(p);
            }
        }
        return verification;
    }

private:
    struct Tuple {
        Bits128 fingerprint;
        int maxPriority = -1;
        uint64_t minSequence = 0;
        std::vector<size_t> ruleIndices;
        std::unordered_map<Bits128, std::vector<size_t>, Bits128Hash> buckets;
    };

    void indexTuples() {
        std::unordered_map<Bits128, size_t, Bits128Hash> tupleByFingerprint;
        tupleByFingerprint.reserve(rules_.size() * 2U + 1U);

        for (size_t ruleIndex = 0; ruleIndex < rules_.size(); ++ruleIndex) {
            const Rule& rule = rules_[ruleIndex];
            auto inserted = tupleByFingerprint.emplace(rule.mask, tuples_.size());
            if (inserted.second) {
                Tuple tuple;
                tuple.fingerprint = rule.mask;
                tuple.maxPriority = rule.priority;
                tuple.minSequence = rule.sequence;
                tupleByFingerprint[rule.mask] = tuples_.size();
                tuples_.push_back(std::move(tuple));
            }
            const size_t tupleIndex = inserted.first->second;
            Tuple& tuple = tuples_[tupleIndex];
            tuple.ruleIndices.push_back(ruleIndex);
            tuple.maxPriority = std::max(tuple.maxPriority, rule.priority);
            tuple.minSequence = std::min(tuple.minSequence, rule.sequence);

            const Bits128 bucketKey = rule.key & rule.mask;
            tuple.buckets[bucketKey].push_back(ruleIndex);
        }

        std::sort(tuples_.begin(), tuples_.end(),
                  [](const Tuple& lhs, const Tuple& rhs) {
                      if (lhs.maxPriority != rhs.maxPriority) {
                          return lhs.maxPriority > rhs.maxPriority;
                      }
                      if (lhs.minSequence != rhs.minSequence) {
                          return lhs.minSequence < rhs.minSequence;
                      }
                      return lhs.fingerprint < rhs.fingerprint;
                  });
    }

    std::vector<Rule> rules_;
    std::vector<Tuple> tuples_;
    uint64_t version_ = 0;
};

// ---------------------------------------------------------------------------
// TssClassifier — mutable rule staging plus atomic version publication.
//
// Single writer (add/remove/publish are serialized by an internal mutex).
// Readers may call snapshot() concurrently and pin an immutable version with
// the returned shared_ptr; publish() atomically swaps in a new snapshot via
// atomic shared_ptr load/store (RCU-style visibility switch).
// ---------------------------------------------------------------------------
class TssClassifier {
public:
    TssClassifier() {
        active_ = TssSnapshot::build(std::vector<Rule>{}, 0);
    }

    // Insert a new rule or upsert by id. A zero id is auto-assigned.
    // Returns the effective rule id.
    uint64_t addRule(Rule rule) {
        std::lock_guard<std::mutex> lock(stagingMutex_);
        if (rule.id == 0) {
            rule.id = nextRuleId_++;
        } else if (rule.id >= nextRuleId_) {
            nextRuleId_ = rule.id + 1U;
        }

        auto existing = stagedRules_.find(rule.id);
        if (existing == stagedRules_.end()) {
            rule.sequence = nextSequence_++;
            stagedRules_.emplace(rule.id, rule);
            insertionOrder_.push_back(rule.id);
        } else {
            rule.sequence = existing->second.sequence;
            existing->second = rule;
        }
        return rule.id;
    }

    bool removeRule(uint64_t id) {
        std::lock_guard<std::mutex> lock(stagingMutex_);
        auto found = stagedRules_.find(id);
        if (found == stagedRules_.end()) {
            return false;
        }
        stagedRules_.erase(found);
        auto orderIt = std::find(insertionOrder_.begin(), insertionOrder_.end(), id);
        if (orderIt != insertionOrder_.end()) {
            insertionOrder_.erase(orderIt);
        }
        return true;
    }

    bool removeRuleByTag(const std::string& tag) {
        std::lock_guard<std::mutex> lock(stagingMutex_);
        for (auto it = stagedRules_.begin(); it != stagedRules_.end(); ++it) {
            if (it->second.tag == tag) {
                const uint64_t id = it->first;
                stagedRules_.erase(it);
                auto orderIt = std::find(insertionOrder_.begin(), insertionOrder_.end(), id);
                if (orderIt != insertionOrder_.end()) {
                    insertionOrder_.erase(orderIt);
                }
                return true;
            }
        }
        return false;
    }

    void clearStagedRules() {
        std::lock_guard<std::mutex> lock(stagingMutex_);
        stagedRules_.clear();
        insertionOrder_.clear();
    }

    // Build a new immutable snapshot from the staged rules and atomically
    // publish it. Returns the new monotonic version number.
    uint64_t publish() {
        std::vector<Rule> orderedRules;
        {
            std::lock_guard<std::mutex> lock(stagingMutex_);
            orderedRules.reserve(insertionOrder_.size());
            for (uint64_t id : insertionOrder_) {
                auto found = stagedRules_.find(id);
                if (found != stagedRules_.end()) {
                    orderedRules.push_back(found->second);
                }
            }
            const uint64_t newVersion = ++publishedVersion_;
            auto snapshot = TssSnapshot::build(std::move(orderedRules), newVersion);
            std::shared_ptr<const TssSnapshot> published = snapshot;
            std::atomic_store_explicit(&active_, published, std::memory_order_release);
            return newVersion;
        }
    }

    // Acquire the current published snapshot (atomic acquire). The returned
    // shared_ptr keeps that exact version alive even after later publishes.
    std::shared_ptr<const TssSnapshot> snapshot() const {
        return std::atomic_load_explicit(&active_, std::memory_order_acquire);
    }

    uint64_t publishedVersion() const noexcept {
        return publishedVersion_.load(std::memory_order_acquire);
    }

    size_t stagedRuleCount() const {
        std::lock_guard<std::mutex> lock(stagingMutex_);
        return stagedRules_.size();
    }

    // Convenience forwarders against the currently published snapshot.
    const Rule* lookup(const Bits128& packet, LookupTrace* trace = nullptr) const {
        return snapshot()->lookup(packet, trace);
    }

    MegaflowResult deriveMegaflow(const Bits128& packet,
                                  MegaflowOptions options = MegaflowOptions{}) const {
        return snapshot()->deriveMegaflow(packet, options);
    }

private:
    mutable std::mutex stagingMutex_;
    std::unordered_map<uint64_t, Rule> stagedRules_;
    std::vector<uint64_t> insertionOrder_;
    uint64_t nextRuleId_ = 1;
    uint64_t nextSequence_ = 0;
    std::atomic<uint64_t> publishedVersion_{0};
    std::shared_ptr<const TssSnapshot> active_;
};

} // namespace tss
