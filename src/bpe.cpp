#include "bpe/bpe.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bpe {

namespace {

constexpr int32_t kNoLink = -1;
constexpr int32_t kDead = -2;

uint64_t mixKey(uint64_t x) noexcept {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

uint64_t packPair(uint32_t left, uint32_t right) noexcept {
    return (static_cast<uint64_t>(left) << 32) | static_cast<uint64_t>(right);
}

// One rule reference in a per-token component inverted list. `other` is the
// other component id; rank/result identify the merge to queue.
struct RuleRef {
    uint32_t other = 0;
    uint32_t rank = 0;
    uint32_t result = 0;
};

// Flat open-addressing pair table: packed (left,right) -> (rank,result).
// Load factor stays <= 0.5 for fast probes and cache-friendly access.
class PairTable {
public:
    void reserve(size_t ruleCount) {
        size_t capacity = 1;
        while (capacity < ruleCount * 2 + 16) {
            capacity <<= 1;
        }
        keys_.assign(capacity, 0);
        occupied_.assign(capacity, 0);
        ranks_.assign(capacity, 0);
        results_.assign(capacity, 0);
        mask_ = static_cast<uint32_t>(capacity - 1);
    }

    void insert(uint32_t left, uint32_t right,
                uint32_t rank, uint32_t result) {
        const uint64_t key = packPair(left, right);
        size_t slot = static_cast<size_t>(mixKey(key) & mask_);
        while (occupied_[slot]) {
            if (keys_[slot] == key) {
                ranks_[slot] = rank;
                results_[slot] = result;
                return;
            }
            slot = (slot + 1) & mask_;
        }
        occupied_[slot] = 1;
        keys_[slot] = key;
        ranks_[slot] = rank;
        results_[slot] = result;
    }

    bool find(uint32_t left, uint32_t right,
              uint32_t& rank, uint32_t& result) const {
        const uint64_t key = packPair(left, right);
        size_t slot = static_cast<size_t>(mixKey(key) & mask_);
        while (occupied_[slot]) {
            if (keys_[slot] == key) {
                rank = ranks_[slot];
                result = results_[slot];
                return true;
            }
            slot = (slot + 1) & mask_;
        }
        return false;
    }

private:
    std::vector<uint64_t> keys_;
    std::vector<uint8_t> occupied_;
    std::vector<uint32_t> ranks_;
    std::vector<uint32_t> results_;
    uint32_t mask_ = 0;
};

bool isDecimalInteger(const std::string& field) {
    if (field.empty()) return false;
    for (char ch : field) {
        if (ch < '0' || ch > '9') return false;
    }
    return true;
}

uint32_t parseDecimal(const std::string& field, const std::string& what,
                      int lineNumber) {
    uint64_t value = 0;
    for (char ch : field) {
        value = value * 10 + static_cast<uint64_t>(ch - '0');
        if (value > std::numeric_limits<uint32_t>::max()) {
            throw std::runtime_error(
                "bpe vocab line " + std::to_string(lineNumber) +
                ": " + what + " exceeds uint32 range");
        }
    }
    return static_cast<uint32_t>(value);
}

void appendUtf8(std::string& out, uint32_t codepoint) {
    if (codepoint < 0x80) {
        out.push_back(static_cast<char>(codepoint));
    } else if (codepoint < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else if (codepoint < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else if (codepoint <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else {
        throw std::runtime_error("bpe vocab: invalid unicode escape codepoint");
    }
}

int hexDigitValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Decode one token-literal field. Supports \n \r \t \0 \\ and \xHH byte
// escapes plus \uXXXX (UTF-8, with surrogate pairing). Raw UTF-8 bytes pass
// through unchanged.
std::string decodeLiteral(const std::string& field, int lineNumber) {
    std::string bytes;
    bytes.reserve(field.size());
    for (size_t i = 0; i < field.size();) {
        char ch = field[i];
        if (ch != '\\' || i + 1 >= field.size()) {
            bytes.push_back(ch);
            ++i;
            continue;
        }
        char esc = field[i + 1];
        if (esc == 'n') {
            bytes.push_back('\n');
            i += 2;
        } else if (esc == 'r') {
            bytes.push_back('\r');
            i += 2;
        } else if (esc == 't') {
            bytes.push_back('\t');
            i += 2;
        } else if (esc == '0') {
            bytes.push_back('\0');
            i += 2;
        } else if (esc == '\\') {
            bytes.push_back('\\');
            i += 2;
        } else if (esc == 'x') {
            if (i + 3 >= field.size()) {
                throw std::runtime_error(
                    "bpe vocab line " + std::to_string(lineNumber) +
                    ": malformed \\xHH escape");
            }
            int high = hexDigitValue(field[i + 2]);
            int low = hexDigitValue(field[i + 3]);
            if (high < 0 || low < 0) {
                throw std::runtime_error(
                    "bpe vocab line " + std::to_string(lineNumber) +
                    ": malformed \\xHH escape");
            }
            bytes.push_back(static_cast<char>((high << 4) | low));
            i += 4;
        } else if (esc == 'u') {
            if (i + 5 > field.size()) {
                throw std::runtime_error(
                    "bpe vocab line " + std::to_string(lineNumber) +
                    ": malformed \\uXXXX escape");
            }
            uint32_t codepoint = 0;
            for (size_t k = 0; k < 4; ++k) {
                int digit = hexDigitValue(field[i + 2 + k]);
                if (digit < 0) {
                    throw std::runtime_error(
                        "bpe vocab line " + std::to_string(lineNumber) +
                        ": malformed \\uXXXX escape");
                }
                codepoint = (codepoint << 4) | static_cast<uint32_t>(digit);
            }
            i += 6;
            if (codepoint >= 0xD800 && codepoint <= 0xDBFF &&
                i + 6 <= field.size() && field[i] == '\\' &&
                field[i + 1] == 'u') {
                uint32_t lowSurrogate = 0;
                for (size_t k = 0; k < 4; ++k) {
                    int digit = hexDigitValue(field[i + 2 + k]);
                    if (digit < 0) {
                        throw std::runtime_error(
                            "bpe vocab line " + std::to_string(lineNumber) +
                            ": malformed \\uXXXX escape");
                    }
                    lowSurrogate =
                        (lowSurrogate << 4) | static_cast<uint32_t>(digit);
                }
                if (lowSurrogate >= 0xDC00 && lowSurrogate <= 0xDFFF) {
                    codepoint = 0x10000 + ((codepoint - 0xD800) << 10) +
                                 (lowSurrogate - 0xDC00);
                    i += 6;
                }
            }
            appendUtf8(bytes, codepoint);
        } else {
            // Lenient: unknown escape keeps the escaped character.
            bytes.push_back(esc);
            i += 2;
        }
    }
    return bytes;
}

std::vector<std::string> splitFields(const std::string& line) {
    std::vector<std::string> fields;
    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() &&
               std::isspace(static_cast<unsigned char>(line[i]))) {
            ++i;
        }
        if (i >= line.size()) break;
        size_t begin = i;
        while (i < line.size() &&
               !std::isspace(static_cast<unsigned char>(line[i]))) {
            ++i;
        }
        fields.emplace_back(line.substr(begin, i - begin));
    }
    return fields;
}

} // namespace

struct Vocab::Impl {
    std::vector<Rule> rules;
    PairTable table;
    // Dense direct index for initial byte-atom pairs:
    // index = (leftByte << 8) | rightByte, value = (rank << 32) | result.
    // UINT64_MAX means "no byte-pair rule".
    std::vector<uint64_t> bytePairInfo;
    // CSR inverted indexes: for token id t, rules where t is the left /
    // right component occupy [offset[t], offset[t+1]) in the data arrays.
    std::vector<uint32_t> leftOffset;
    std::vector<uint32_t> rightOffset;
    std::vector<RuleRef> leftRules;
    std::vector<RuleRef> rightRules;
    bool csrReady = false;
    uint32_t byteTokenId[256];
    std::string source;
    bool monotonic = false;

    Impl() {
        for (uint32_t b = 0; b < 256; ++b) byteTokenId[b] = b;
    }
};

// Build the pair hash index, the dense byte-pair table and the monotonic
// hierarchy flag. Shared by the rule-vector and file loaders.
void buildVocabIndexes(Vocab::Impl& impl) {
    const uint32_t ruleCount = static_cast<uint32_t>(impl.rules.size());
    impl.table.reserve(ruleCount);
    impl.bytePairInfo.assign(65536, std::numeric_limits<uint64_t>::max());

    std::unordered_map<uint32_t, uint32_t> resultRank;
    resultRank.reserve(ruleCount * 2 + 256);
    std::unordered_set<uint64_t> uniquePairs;
    uniquePairs.reserve(ruleCount * 2 + 16);
    bool monotonic = true;

    for (uint32_t rank = 0; rank < ruleCount; ++rank) {
        const Rule& rule = impl.rules[rank];
        impl.table.insert(rule.left, rule.right, rank, rule.result);
        if (rule.left < 256 && rule.right < 256) {
            const uint32_t index = (rule.left << 8) | rule.right;
            impl.bytePairInfo[index] =
                (static_cast<uint64_t>(rank) << 32) | rule.result;
        }
        if (!uniquePairs.insert(packPair(rule.left, rule.right)).second) {
            monotonic = false;
        }
        // Strict canonical BPE hierarchy: fresh merged ids live in the >=256
        // namespace, result ids are unique, and every non-byte component is
        // the result of an earlier (higher-priority) rule. This is exactly the
        // property that makes the ascending-rank slot sweep equivalent to the
        // per-round full-scan reference. Anything else uses the heap scheduler.
        if (rule.result < 256) monotonic = false;
        if (!resultRank.emplace(rule.result, rank).second) {
            monotonic = false; // result id reused by an earlier rule
        }
    }
    for (uint32_t rank = 0; rank < ruleCount; ++rank) {
        const Rule& rule = impl.rules[rank];
        for (uint32_t component : {rule.left, rule.right}) {
            if (component < 256) continue;
            auto it = resultRank.find(component);
            if (it == resultRank.end() || it->second >= rank) {
                monotonic = false;
            }
        }
    }

    // Compact per-token component inverted lists (CSR). Dense id indexing is
    // used for the canonical <= few-million-id vocabulary scale.
    uint32_t maxId = 255;
    for (const Rule& rule : impl.rules) {
        maxId = std::max(maxId, std::max(rule.left, rule.right));
        maxId = std::max(maxId, rule.result);
    }
    if (maxId <= 4000000u) {
        std::vector<uint32_t> leftCount(maxId + 1, 0);
        std::vector<uint32_t> rightCount(maxId + 1, 0);
        for (const Rule& rule : impl.rules) {
            ++leftCount[rule.left];
            ++rightCount[rule.right];
        }
        impl.leftOffset.assign(static_cast<size_t>(maxId) + 2, 0);
        impl.rightOffset.assign(static_cast<size_t>(maxId) + 2, 0);
        for (uint32_t id = 0; id <= maxId; ++id) {
            impl.leftOffset[id + 1] = impl.leftOffset[id] + leftCount[id];
            impl.rightOffset[id + 1] =
                impl.rightOffset[id] + rightCount[id];
        }
        impl.leftRules.resize(ruleCount);
        impl.rightRules.resize(ruleCount);
        std::vector<uint32_t> leftCursor = impl.leftOffset;
        std::vector<uint32_t> rightCursor = impl.rightOffset;
        for (uint32_t rank = 0; rank < ruleCount; ++rank) {
            const Rule& rule = impl.rules[rank];
            uint32_t& leftSlot = leftCursor[rule.left];
            impl.leftRules[leftSlot++] =
                RuleRef{rule.right, rank, rule.result};
            uint32_t& rightSlot = rightCursor[rule.right];
            impl.rightRules[rightSlot++] =
                RuleRef{rule.left, rank, rule.result};
        }
        impl.csrReady = true;
    }
    impl.monotonic = monotonic;
}

Vocab::Vocab() : impl_(std::make_shared<Impl>()) {}

Vocab::Vocab(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}

Vocab Vocab::fromRules(std::vector<Rule> rules) {
    auto impl = std::make_shared<Impl>();
    impl->rules = std::move(rules);
    buildVocabIndexes(*impl);
    impl->source = "<rules>";
    return Vocab(std::move(impl));
}

Vocab Vocab::loadMergeFile(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("bpe: cannot open vocab file: " + path);
    }
    std::string content((std::istreambuf_iterator<char>(input)),
                        std::istreambuf_iterator<char>());
    if (input.fail() && !input.eof()) {
        throw std::runtime_error("bpe: cannot read vocab file: " + path);
    }

    auto impl = std::make_shared<Impl>();
    impl->source = path;

    // Byte-piece text -> token id. Seeded with the 256 single-byte atoms.
    std::unordered_map<std::string, uint32_t> pieceToId;
    pieceToId.reserve(256 + 2 * 100000 + 64);
    for (uint32_t b = 0; b < 256; ++b) {
        pieceToId.emplace(std::string(1, static_cast<char>(b)), b);
    }

    size_t lineStart = 0;
    int lineNumber = 0;
    while (lineStart <= content.size()) {
        size_t lineEnd = content.find('\n', lineStart);
        std::string line = content.substr(
            lineStart,
            lineEnd == std::string::npos ? std::string::npos
                                        : lineEnd - lineStart);
        ++lineNumber;
        if (!line.empty() && line.back() == '\r') line.pop_back();

        size_t prefix = 0;
        while (prefix < line.size() &&
               std::isspace(static_cast<unsigned char>(line[prefix]))) {
            ++prefix;
        }
        if (prefix == line.size() || line[prefix] == '#') {
            if (lineEnd == std::string::npos) break;
            lineStart = lineEnd + 1;
            continue;
        }

    std::vector<std::string> fields = splitFields(line);
    if (fields.empty()) {
        if (lineEnd == std::string::npos) break;
        lineStart = lineEnd + 1;
        continue;
    }

    const uint32_t rank = static_cast<uint32_t>(impl->rules.size());
    Rule rule{};

    const bool allNumeric3 =
        fields.size() == 3 && isDecimalInteger(fields[0]) &&
        isDecimalInteger(fields[1]) && isDecimalInteger(fields[2]);

    if (allNumeric3) {
        rule.left = parseDecimal(fields[0], "left id", lineNumber);
        rule.right = parseDecimal(fields[1], "right id", lineNumber);
        rule.result = parseDecimal(fields[2], "result id", lineNumber);
    } else if (fields.size() == 2 || fields.size() == 3) {
        std::string leftBytes = decodeLiteral(fields[0], lineNumber);
        std::string rightBytes = decodeLiteral(fields[1], lineNumber);
        auto leftIt = pieceToId.find(leftBytes);
        auto rightIt = pieceToId.find(rightBytes);

        if (leftIt != pieceToId.end() && rightIt != pieceToId.end()) {
            rule.left = leftIt->second;
            rule.right = rightIt->second;
            if (fields.size() == 3) {
                if (!isDecimalInteger(fields[2])) {
                    throw std::runtime_error(
                        "bpe vocab line " + std::to_string(lineNumber) +
                        ": optional result id must be a decimal integer");
                }
                rule.result =
                    parseDecimal(fields[2], "result id", lineNumber);
            } else {
                rule.result = 256u + rank;
            }
            std::string merged = leftBytes;
            merged += rightBytes;
            pieceToId.emplace(std::move(merged), rule.result);
        } else if (fields.size() == 2 &&
                   isDecimalInteger(fields[0]) &&
                   isDecimalInteger(fields[1])) {
            // Plain id-pair table: "<left-id> <right-id>", result is the
            // fresh token 256 + priority rank.
            rule.left = parseDecimal(fields[0], "left id", lineNumber);
            rule.right = parseDecimal(fields[1], "right id", lineNumber);
            rule.result = 256u + rank;
        } else {
            throw std::runtime_error(
                "bpe vocab line " + std::to_string(lineNumber) +
                ": cannot resolve token pieces on line " +
                std::to_string(lineNumber) + " ('" + fields[0] + "' '" +
                fields[1] + "'); components must be single bytes or pieces "
                "created by earlier lines");
        }
    } else {
        throw std::runtime_error(
            "bpe vocab line " + std::to_string(lineNumber) +
            ": expected 2 or 3 fields per merge rule");
    }

    impl->rules.push_back(rule);

    if (lineEnd == std::string::npos) break;
    lineStart = lineEnd + 1;
    }

    if (impl->rules.empty()) {
        throw std::runtime_error(
            "bpe vocab: no merge rules found in " + path);
    }

    buildVocabIndexes(*impl);
    return Vocab(std::move(impl));
}

uint32_t Vocab::ruleCount() const { return impl_->rules.size(); }

bool Vocab::monotonic() const { return impl_->monotonic; }

bool Vocab::lookup(uint32_t left, uint32_t right,
                   uint32_t& rank, uint32_t& result) const {
    return impl_->table.find(left, right, rank, result);
}

uint32_t Vocab::byteTokenId(uint8_t byte) const {
    return impl_->byteTokenId[byte];
}

const std::string& Vocab::source() const { return impl_->source; }

const char* version() noexcept { return "1.0.0"; }

// ---------------------------------------------------------------------------
// Encoder hot path
//
// Two exact schedulers share one compact node array (one 12-byte Node per
// input byte slot; live spans form a contiguous partition, so the next live
// slot equals Node.end):
//   * monotonic canonical BPE hierarchies -> ascending-rank slot sweep with
//     per-rank slot lists sorted ascending and component-id re-validation;
//   * arbitrary priority tables -> global min-heap of (rank, leftSlot) keys
//     with hash re-validation (the literal full-scan reference order).
// Neither path constructs temporary strings.
// ---------------------------------------------------------------------------

namespace {

uint64_t heapPackKey(uint32_t rank, uint32_t slot) noexcept {
    return (static_cast<uint64_t>(rank) << 32) |
           static_cast<uint64_t>(slot);
}

struct MinU64 {
    bool operator()(uint64_t left, uint64_t right) const noexcept {
        return left > right; // min-heap with std heap algorithms
    }
};

} // namespace

struct Node {
    uint32_t id = 0;
    uint32_t end = 0;  // exclusive span end; equals next alive slot or n
    int32_t prev = kNoLink; // previous alive slot; kDead (-2) once removed
};

struct Scratch::Data {
    std::vector<Node> nodes;
    std::vector<std::vector<uint32_t>> rankSlots;
    std::vector<uint64_t> heap;

    void ensure(size_t length, uint32_t rankCount) {
        nodes.resize(length);
        if (rankSlots.size() != rankCount) {
            rankSlots.assign(rankCount, std::vector<uint32_t>());
        } else {
            for (std::vector<uint32_t>& slots : rankSlots) slots.clear();
        }
        heap.clear();
    }
};

Scratch::Scratch() : data_(std::make_unique<Data>()) {}
Scratch::~Scratch() = default;
Scratch::Scratch(Scratch&&) noexcept = default;
Scratch& Scratch::operator=(Scratch&&) noexcept = default;

Encoder::Encoder(Vocab vocab) : vocab_(std::move(vocab)) {}

const Vocab& Encoder::vocab() const { return vocab_; }

void Encoder::encodeInto(const uint8_t* data, std::size_t length,
                         std::vector<Token>& output,
                         Scratch& scratch) const {
    output.clear();
    if (length > std::numeric_limits<uint32_t>::max()) {
        throw std::runtime_error(
            "bpe: input length exceeds uint32 offset range");
    }
    if (length == 0) return;

    Scratch::Data& d = *scratch.data_;
    const uint32_t n = static_cast<uint32_t>(length);
    const Vocab::Impl& impl = *vocab_.impl_;
    const uint32_t rankCount = static_cast<uint32_t>(impl.rules.size());
    d.ensure(n, rankCount);

    const uint32_t* byteToken = impl.byteTokenId;
    for (uint32_t i = 0; i < n; ++i) {
        d.nodes[i] = Node{byteToken[data[i]], i + 1u,
                           static_cast<int32_t>(i) - 1};
    }

    if (impl.monotonic) {
        // Dense direct index for the N-1 initial byte-pair adjacencies.
        const std::vector<uint64_t>& bytePairInfo = impl.bytePairInfo;
        for (uint32_t i = 0; i + 1 < n; ++i) {
            const uint32_t leftId = d.nodes[i].id;
            const uint32_t rightId = d.nodes[i + 1].id;
            const uint64_t packed =
                bytePairInfo[(leftId << 8) | rightId];
            if (packed != std::numeric_limits<uint64_t>::max()) {
                const uint32_t rank = static_cast<uint32_t>(packed >> 32);
                d.rankSlots[rank].push_back(i);
            }
        }

        // Queue a newly created adjacency through the compact per-token
        // inverted lists; fall back to the pair hash for exotic id ranges.
        auto queueCsr = [&](uint32_t tokenId, bool tokenOnLeft,
                            uint32_t leftSlot, uint32_t otherId) -> bool {
            if (!impl.csrReady) return false;
            if (tokenOnLeft) {
                if (tokenId + 1 >
                    static_cast<uint32_t>(impl.leftOffset.size())) {
                    return false;
                }
                for (uint32_t i = impl.leftOffset[tokenId];
                     i < impl.leftOffset[tokenId + 1]; ++i) {
                    const RuleRef& ref = impl.leftRules[i];
                    if (ref.other == otherId) {
                        d.rankSlots[ref.rank].push_back(leftSlot);
                        return true;
                    }
                }
            } else {
                if (tokenId + 1 >
                    static_cast<uint32_t>(impl.rightOffset.size())) {
                    return false;
                }
                for (uint32_t i = impl.rightOffset[tokenId];
                     i < impl.rightOffset[tokenId + 1]; ++i) {
                    const RuleRef& ref = impl.rightRules[i];
                    if (ref.other == otherId) {
                        d.rankSlots[ref.rank].push_back(leftSlot);
                        return true;
                    }
                }
            }
            return false;
        };

        auto queueHash = [&](uint32_t leftSlot) {
            const uint32_t rightSlot = d.nodes[leftSlot].end;
            if (rightSlot >= n) return;
            uint32_t rank = 0;
            uint32_t result = 0;
            if (impl.table.find(d.nodes[leftSlot].id,
                                d.nodes[rightSlot].id, rank, result)) {
                d.rankSlots[rank].push_back(leftSlot);
            }
        };

        // Ascending priority ranks; within a rank ascending left slot.
        for (uint32_t rank = 0; rank < rankCount; ++rank) {
            std::vector<uint32_t>& slots = d.rankSlots[rank];
            if (slots.empty()) continue;
            std::sort(slots.begin(), slots.end());

            const Rule& rule = impl.rules[rank];
            const uint32_t wantLeft = rule.left;
            const uint32_t wantRight = rule.right;
            const uint32_t resultId = rule.result;
            const size_t candidateCount = slots.size();

            for (size_t index = 0; index < candidateCount; ++index) {
                const uint32_t left = slots[index];
                if (index + 16 < candidateCount) {
                    __builtin_prefetch(&d.nodes[slots[index + 16]], 0, 1);
                }

                Node& leftNode = d.nodes[left];
                if (leftNode.prev == kDead || leftNode.end >= n) continue;
                const uint32_t right = leftNode.end;
                if (leftNode.id != wantLeft ||
                    d.nodes[right].id != wantRight) {
                    continue; // stale snapshot or overlapping occurrence
                }

                const int32_t predecessor = leftNode.prev;
                const uint32_t successor = d.nodes[right].end;

                // Merge the validated pair into the left node.
                leftNode.id = resultId;
                leftNode.end = d.nodes[right].end;
                d.nodes[right].prev = kDead;
                if (successor < n) {
                    d.nodes[successor].prev = static_cast<int32_t>(left);
                }

                // Two new adjacencies involve the freshly created token.
                if (successor < n) {
                    const uint32_t otherId = d.nodes[successor].id;
                    if (!queueCsr(resultId, true, left, otherId)) {
                        queueHash(left);
                    }
                }
                if (predecessor != kNoLink) {
                    const uint32_t predSlot =
                        static_cast<uint32_t>(predecessor);
                    const uint32_t otherId = d.nodes[predSlot].id;
                    if (!queueCsr(resultId, false, predSlot, otherId)) {
                        queueHash(predSlot);
                    }
                }
            }
            slots.clear();
        }
    } else {
        // General exact scheduler for arbitrary priority tables: always take
        // the minimum (rank, left slot) live adjacency; re-validate every
        // heap entry against the current pair table.
        auto pushHeapPair = [&](uint32_t leftSlot) {
            const uint32_t rightSlot = d.nodes[leftSlot].end;
            if (rightSlot >= n) return;
            uint32_t rank = 0;
            uint32_t result = 0;
            if (impl.table.find(d.nodes[leftSlot].id,
                                d.nodes[rightSlot].id, rank, result)) {
                d.heap.push_back(heapPackKey(rank, leftSlot));
                std::push_heap(d.heap.begin(), d.heap.end(), MinU64{});
            }
        };

        for (uint32_t i = 0; i + 1 < n; ++i) pushHeapPair(i);

        while (!d.heap.empty()) {
            std::pop_heap(d.heap.begin(), d.heap.end(), MinU64{});
            const uint64_t key = d.heap.back();
            d.heap.pop_back();

            const uint32_t rank = static_cast<uint32_t>(key >> 32);
            const uint32_t left = static_cast<uint32_t>(key);
            Node& leftNode = d.nodes[left];
            if (leftNode.prev == kDead || leftNode.end >= n) continue;

            const uint32_t right = leftNode.end;
            uint32_t currentRank = 0;
            uint32_t resultId = 0;
            if (!impl.table.find(leftNode.id, d.nodes[right].id,
                                 currentRank, resultId) ||
                currentRank != rank) {
                continue; // stale heap entry
            }

            const int32_t predecessor = leftNode.prev;
            const uint32_t successor = d.nodes[right].end;

            leftNode.id = resultId;
            leftNode.end = d.nodes[right].end;
            d.nodes[right].prev = kDead;
            if (successor < n) {
                d.nodes[successor].prev = static_cast<int32_t>(left);
            }

            if (successor < n) pushHeapPair(left);
            if (predecessor != kNoLink) {
                pushHeapPair(static_cast<uint32_t>(predecessor));
            }
        }
    }

    output.reserve(n);
    for (uint32_t slot = 0; slot < n; slot = d.nodes[slot].end) {
        const Node& node = d.nodes[slot];
        Token token;
        token.id = node.id;
        token.start = slot;
        token.end = node.end;
        output.push_back(token);
    }
}

std::vector<Token> Encoder::encode(const uint8_t* data,
                                  std::size_t length) const {
    Scratch scratch;
    std::vector<Token> tokens;
    encodeInto(data, length, tokens, scratch);
    return tokens;
}

std::vector<Token> Encoder::encode(const char* data,
                                  std::size_t length) const {
    return encode(reinterpret_cast<const uint8_t*>(data), length);
}

std::vector<Token> Encoder::encode(const std::string& text) const {
    return encode(reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

} // namespace bpe
