#ifndef PTP_DATASET_COMPARISON_HPP
#define PTP_DATASET_COMPARISON_HPP

#include "ptp/types.hpp"

namespace ptp {

/// IEEE 1588-2019 clause 9.3.4 dataset comparison algorithm.
///
/// Part 1 compares, in order:
///   grandmasterPriority1, clockClass, clockAccuracy,
///   offsetScaledLogVariance, grandmasterPriority2, grandmasterIdentity.
///
/// If both datasets describe the same grandmasterIdentity, part 2 breaks the
/// tie using topology information:
///   stepsRemoved, senderPortIdentity (clockIdentity then portNumber) and
///   finally receiverPortIdentity.
///
/// Results adjudicated purely by part 2 are reported with the corresponding
/// `*_BY_TOPOLOGY` value. `ERROR` is only returned when the two datasets are
/// bit-for-bit identical, including sender and receiver identities.
DatasetComparisonResult compare_datasets(const AnnounceDataset& a,
                                         const AnnounceDataset& b);

/// Convenience wrapper: is `a` strictly preferable to `b`?
bool dataset_a_is_better(const AnnounceDataset& a, const AnnounceDataset& b);

/// True iff the two datasets are indistinguishable by the comparison
/// algorithm (same GM, same topology position, same sender and receiver).
bool datasets_identical(const AnnounceDataset& a, const AnnounceDataset& b);

/// Spelling-friendly aliases.
inline DatasetComparisonResult compare_announce_datasets(
    const AnnounceDataset& a, const AnnounceDataset& b) {
  return compare_datasets(a, b);
}

inline DatasetComparisonResult dataset_compare(const AnnounceDataset& a,
                                               const AnnounceDataset& b) {
  return compare_datasets(a, b);
}

}  // namespace ptp

#endif  // PTP_DATASET_COMPARISON_HPP
