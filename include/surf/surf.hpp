#ifndef SURF_SURF_HPP
#define SURF_SURF_HPP

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace surf {

enum class SuffixMode {
  kNone,  // SuRF-Base: shortest unique prefixes only.
  kHash,  // SuRF-Hash: n least-significant hash bits per key at leaves.
  kReal,  // SuRF-Real: the next n real key bytes at leaves.
};

struct Options {
  SuffixMode mode = SuffixMode::kNone;
  // Number of stored hash bits for SuRF-Hash (1..64).
  std::uint32_t hash_suffix_bits = 8U;
  // Number of real suffix bytes for SuRF-Real (>= 1).
  std::uint32_t real_suffix_len = 2U;
  // Size ratio R used to choose the LOUDS-Dense / LOUDS-Sparse cut-off:
  // cutoff is the largest l with DenseSize(l) * R <= SparseSize(l).
  std::uint32_t sparse_dense_ratio = 64U;
};

// A static SuRF filter over a strictly sorted, duplicate-free set of binary
// keys.  Keys may contain arbitrary bytes, including 0x00 and 0xFF.  The filter
// has no false negatives for point lookups or non-empty range membership tests.
class SuRF {
 public:
  explicit SuRF(std::vector<std::string> keys, const Options& options = Options());
  ~SuRF();

  SuRF(SuRF&&) noexcept;
  SuRF& operator=(SuRF&&) noexcept;

  SuRF(const SuRF&) = delete;
  SuRF& operator=(const SuRF&) = delete;

  // Exact-match filtering.  Returns false only if the key is definitely absent.
  bool LookupKey(const std::string& key) const;

  // Finds a filter key that is a prefix of the smallest stored key >= (or >)
  // the query.  The returned string can be shorter than the real key because
  // SuRF stores truncated keys; for SuRF-Real the known real suffix bytes are
  // appended.  Returns false if no stored key is >= (or >) the query.
  bool MoveToKeyGreaterThan(const std::string& key, bool inclusive,
                            std::string* result) const;
  std::optional<std::string> MoveToKeyGreaterThan(const std::string& key,
                                                  bool inclusive) const;

  // Returns true if the (possibly empty) interval definitely contains a stored
  // key.  A true result may be a false positive; a false result is exact.
  bool LookupRange(const std::string& lo, bool lo_inclusive,
                   const std::string& hi, bool hi_inclusive) const;
  bool LookupRange(const std::string& lo, const std::string& hi) const {
    return LookupRange(lo, true, hi, true);
  }

  // Approximate number of keys in the closed interval [lo, hi].  The count is
  // exact when the interval boundaries do not fall inside truncated suffixes.
  std::uint64_t ApproximateCount(const std::string& lo,
                                 const std::string& hi) const;

  std::size_t size() const;
  bool empty() const;
  std::uint32_t cutoffLevel() const;
  std::uint32_t maxDepth() const;
  std::uint32_t sparseDenseRatio() const;
  const Options& options() const;
  std::size_t memoryUsage() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

using RangeFilter = SuRF;

}  // namespace surf

#endif  // SURF_SURF_HPP
