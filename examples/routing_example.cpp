#include "gsb/log_prob_metrics.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

namespace lpm = gsb::lpm;

using Entry = lpm::LogEntry<int>;

int main() {
    const std::vector<Entry> expert_fast = {
        {0, std::log(0.80)}, {1, std::log(0.15)}, {2, std::log(0.05)}};
    const std::vector<Entry> expert_safe = {
        {0, std::log(0.20)}, {1, std::log(0.30)}, {2, std::log(0.50)}};
    const std::vector<Entry> reference = {
        {0, std::log(0.50)}, {1, std::log(0.25)}, {2, std::log(0.25)}};

    lpm::RoutingMerger<int> router;
    router.add_expert_fragment(lpm::Span<const Entry>(expert_fast),
                               std::log(0.65));
    router.add_expert_fragment(lpm::Span<const Entry>(expert_safe),
                               std::log(0.35));

    const std::vector<Entry> expert_route_shard = {
        {0, std::log(0.10)}, {1, std::log(0.20)}, {2, std::log(0.70)}};

    // A shard/router can be built independently and merged tree-wise.
    lpm::RoutingMerger<int> shard_router;
    shard_router.add_expert_fragment(lpm::Span<const Entry>(expert_route_shard),
                                   std::log(0.10));
    router.merge(shard_router);

    const lpm::RoutingResult<int> mixture = router.finish();
    const lpm::PairInformation divergence =
        lpm::compare_log_entries(lpm::Span<const Entry>(mixture.normalized_log_weights),
                                  lpm::Span<const Entry>(reference));

    std::printf("Merged normalized log weights:\n");
    for (const Entry& entry : mixture.normalized_log_weights) {
        std::printf("  key=%d log_p=% .12f p=%.9f\n", entry.key, entry.log_value,
                    std::exp(entry.log_value));
    }
    std::printf("H(mixture)=%.12f nats (%.6f bits)\n", mixture.entropy,
                lpm::nats_to_bits(mixture.entropy));
    std::printf("H(token|expert)=%.12f\n", mixture.conditional_entropy);
    std::printf("Routing information gain=%.12f\n", mixture.routing_information);
    std::printf("H(reference)=%.12f\n", divergence.entropy_p);
    std::printf("Cross entropy H(mixture,reference)=%.12f\n",
                divergence.cross_entropy);
    std::printf("KL(mixture||reference)=%.12f\n", divergence.kl_divergence);
    return 0;
}
