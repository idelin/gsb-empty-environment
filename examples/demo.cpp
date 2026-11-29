#include <mig/mig.hpp>

#include <cstdint>
#include <iostream>

int main() {
  mig::Cluster cluster = mig::Cluster::uniform(2);

  for (int i = 0; i < 3; ++i) {
    const mig::ClusterPlacementResult result =
        cluster.place(mig::ProfileId::G1_10GB, true, false);
    if (!result.ok) {
      std::cerr << "placement failed\n";
      return 1;
    }
    std::cout << "1g placed on GPU " << result.gpu_index << " at offset "
              << static_cast<int>(result.start) << " damage="
              << result.damage << '\n';
  }

  const mig::Capability capability = cluster.gpu(0).capability();
  std::cout << "GPU 0 remaining: 4g=" << static_cast<int>(capability.g4)
            << " 3g=" << static_cast<int>(capability.g3)
            << " 2g=" << static_cast<int>(capability.g2)
            << " 1g+me=" << static_cast<int>(capability.g1me) << '\n';

  const mig::ClusterPlacementResult large =
      cluster.place(mig::ProfileId::G4_40GB, false, true);
  if (!large.ok) {
    std::cerr << "4g placement failed\n";
    return 1;
  }
  std::cout << "4g placed on GPU " << large.gpu_index << " at offset "
            << static_cast<int>(large.start) << '\n';

  mig::ReconfigurationRequest request;
  request.profile = mig::ProfileId::G3_40GB;
  const mig::ReconfigurationPlan plan =
      mig::plan_reconfiguration(cluster, request);
  if (!plan.feasible) {
    std::cout << "no 3g plan without touching active GIs\n";
    return 0;
  }
  std::cout << "3g plan: relocations=" << plan.relocated_count
            << " total_steps=" << plan.total_steps << '\n';
  return mig::apply_reconfiguration_plan(cluster, plan).ok() ? 0 : 1;
}
