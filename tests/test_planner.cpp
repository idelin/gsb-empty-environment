#include "tensor_memory_planner.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {

int g_test_failures = 0;
int g_test_checks = 0;

#define CHECK(condition)                                                  \
    do {                                                                  \
        ++g_test_checks;                                                  \
        if (!(condition)) {                                               \
            ++g_test_failures;                                            \
            std::cerr << "[FAIL] " << __FILE__ << ':' << __LINE__ << "  " \
                      << #condition << '\n';                              \
        }                                                                 \
    } while (0)

void printCertificateIfInvalid(const tmpm::PlanResult& plan) {
    if (!plan.ok || !plan.certificate.valid) {
        std::cerr << tmpm::formatCertificate(plan.certificate) << '\n';
        if (!plan.error.empty()) {
            std::cerr << "plan error: " << plan.error << '\n';
        }
    }
}

std::vector<tmpm::TensorId> chooseDistinct(
    const std::vector<tmpm::TensorId>& pool,
    std::size_t count,
    std::mt19937_64& rng) {
    std::vector<tmpm::TensorId> chosen = pool;
    std::shuffle(chosen.begin(), chosen.end(), rng);
    chosen.resize(count);
    return chosen;
}

std::uint64_t alignedCeil(std::uint64_t value, std::uint32_t alignment) {
    const std::uint64_t align = static_cast<std::uint64_t>(alignment);
    const std::uint64_t remainder = value % align;
    return remainder == 0 ? value : value + (align - remainder);
}

tmpm::GraphSpec makeRandomGraph(std::uint64_t seed, int op_count) {
    std::mt19937_64 rng(seed);
    tmpm::GraphSpec graph;
    graph.name = "random-branch-dag";

    graph.tensors.push_back(
        tmpm::makePersistentConstant("persistent-weights", 4096, 256));

    std::vector<tmpm::TensorId> available_inputs;
    std::vector<tmpm::TensorId> arena_tensors;
    const std::uint32_t alignments[] = {1, 16, 32, 64, 128, 256};
    const std::uint64_t sizes[] = {16, 32, 64, 128, 256, 512, 1024, 2048};

    for (int input_index = 0; input_index < 3; ++input_index) {
        const std::uint32_t alignment =
            alignments[static_cast<std::size_t>(rng() % 6)];
        const std::uint64_t size =
            sizes[static_cast<std::size_t>(rng() % 8)];
        graph.tensors.push_back(tmpm::makeGraphInput(
            "graph-input-" + std::to_string(input_index), size, alignment));
        available_inputs.push_back(
            static_cast<tmpm::TensorId>(graph.tensors.size() - 1));
    }

    for (int op_index = 0; op_index < op_count; ++op_index) {
        tmpm::OpSpec op;
        op.name = "op-" + std::to_string(op_index);

        const bool make_alias =
            !arena_tensors.empty() && (rng() % 5 == 0);
        if (make_alias) {
            const tmpm::TensorId base =
                arena_tensors[static_cast<std::size_t>(
                    rng() % arena_tensors.size())];
            op.inputs.push_back(base);
            op.kind = (rng() & 1U) != 0 ? tmpm::OpKind::View
                                        : tmpm::OpKind::Slice;

            const std::uint32_t alignment =
                alignments[static_cast<std::size_t>(rng() % 6)];
            const std::uint64_t size =
                sizes[static_cast<std::size_t>(rng() % 8)];
            tmpm::TensorSpec alias_tensor =
                tmpm::makeTensor("alias-" + std::to_string(op_index),
                                 size, alignment);
            // Every coordinate is a multiple of the largest tested alignment,
            // so nested View/Slice alignment constraints remain compatible.
            alias_tensor.alias_offset =
                static_cast<std::uint64_t>(rng() % 9) * 256ULL;

            const tmpm::TensorId id =
                static_cast<tmpm::TensorId>(graph.tensors.size());
            graph.tensors.push_back(alias_tensor);
            op.outputs.push_back(id);
            arena_tensors.push_back(id);
            available_inputs.push_back(id);
        } else {
            const std::size_t input_count = std::min<std::size_t>(
                3, available_inputs.size());
            const std::size_t wanted_inputs =
                1 + static_cast<std::size_t>(rng() % input_count);
            op.inputs = chooseDistinct(available_inputs, wanted_inputs, rng);

            const int output_count = 1 + static_cast<int>(rng() % 2);
            for (int output_index = 0; output_index < output_count;
                 ++output_index) {
                const std::uint32_t alignment =
                    alignments[static_cast<std::size_t>(rng() % 6)];
                const std::uint64_t size =
                    sizes[static_cast<std::size_t>(rng() % 8)];
                tmpm::TensorSpec output = tmpm::makeTensor(
                    "tensor-" + std::to_string(op_index) + "-" +
                        std::to_string(output_index),
                    size, alignment);
                if (rng() % 10 == 0) {
                    output.role = tmpm::TensorRole::GraphOutput;
                    output.keep_until_graph_end = true;
                }
                const tmpm::TensorId id =
                    static_cast<tmpm::TensorId>(graph.tensors.size());
                graph.tensors.push_back(output);
                op.outputs.push_back(id);
                arena_tensors.push_back(id);
                available_inputs.push_back(id);
            }

            if (op.inputs.size() == 1 && op.outputs.size() == 1 &&
                rng() % 3 == 0) {
                op.in_place = true;
            }
        }

        graph.ops.push_back(std::move(op));
    }

    return graph;
}

void test_lifetimes_multi_consumer_branch() {
    tmpm::GraphSpec graph;
    graph.name = "multi-consumer";
    graph.tensors = {
        tmpm::makeTensor("a", 256, 64),
        tmpm::makeTensor("b", 128, 64),
        tmpm::makeTensor("c", 128, 64),
        tmpm::makeTensor("d", 64, 64),
    };
    graph.ops = {
        {"produce-a", {}, {0}},
        {"branch-b", {0}, {1}},
        {"branch-c", {0}, {2}},
        {"join", {1, 2}, {3}},
    };

    tmpm::PlanResult plan = tmpm::planGraph(graph);
    printCertificateIfInvalid(plan);
    CHECK(plan.ok);
    CHECK(plan.certificate.valid);
    CHECK(plan.allocations[0].lifetime.first_op == 0);
    CHECK(plan.allocations[0].lifetime.last_op == 2);
    CHECK(plan.allocations[1].lifetime.first_op == 1);
    CHECK(plan.allocations[1].lifetime.last_op == 3);
    CHECK(plan.allocations[2].lifetime.first_op == 2);
    CHECK(plan.allocations[2].lifetime.last_op == 3);
    CHECK(plan.allocations[3].lifetime.first_op == 3);
    CHECK(plan.allocations[3].lifetime.last_op == 3);
    CHECK(plan.arena_size_bytes <= plan.sequential_baseline_bytes);
}

void test_safe_in_place_chain() {
    tmpm::GraphSpec graph;
    graph.tensors = {
        tmpm::makeTensor("input-buffer", 256, 64),
        tmpm::makeTensor("relu-output", 128, 64),
        tmpm::makeTensor("final", 64, 64),
    };
    graph.ops = {
        {"produce", {}, {0}},
        {"inplace-relu", {0}, {1}, tmpm::OpKind::Generic, true, {}},
        {"consume", {1}, {2}},
    };

    tmpm::PlanResult plan = tmpm::planGraph(graph);
    printCertificateIfInvalid(plan);
    CHECK(plan.ok);
    CHECK(plan.reuse_decisions.size() == 1);
    CHECK(plan.reuse_decisions[0].accepted);
    CHECK(plan.allocations[0].offset == plan.allocations[1].offset);
    CHECK(plan.allocations[0].storage_group ==
          plan.allocations[1].storage_group);
    CHECK(plan.allocations[1].in_place_reused);
    CHECK(plan.certificate.intentional_sharing_exemptions >= 1);
    CHECK(plan.certificate.valid);
}

void test_rejected_in_place_due_other_consumer() {
    tmpm::GraphSpec graph;
    graph.tensors = {
        tmpm::makeTensor("a", 256, 64),
        tmpm::makeTensor("b", 128, 64),
        tmpm::makeTensor("c", 128, 64),
        tmpm::makeTensor("d", 64, 64),
    };
    graph.ops = {
        {"produce-a", {}, {0}},
        {"inplace-b", {0}, {1}, tmpm::OpKind::Generic, true, {}},
        {"other-branch-c", {0}, {2}},
        {"join", {1, 2}, {3}},
    };

    tmpm::PlanResult plan = tmpm::planGraph(graph);
    printCertificateIfInvalid(plan);
    CHECK(plan.ok);
    CHECK(plan.reuse_decisions.size() == 1);
    CHECK(!plan.reuse_decisions[0].accepted);
    CHECK(plan.reuse_decisions[0].reason.find("another consumer") !=
          std::string::npos);
    CHECK(plan.allocations[0].storage_group !=
          plan.allocations[1].storage_group);
    CHECK(plan.certificate.valid);
    CHECK(plan.arena_size_bytes <= plan.sequential_baseline_bytes);
}

void test_multilevel_view_alias_layout() {
    tmpm::GraphSpec graph;
    tmpm::TensorSpec root = tmpm::makeTensor("root", 4096, 256);
    tmpm::TensorSpec view0 = tmpm::makeTensor("view0", 1024, 256);
    tmpm::TensorSpec slice1 = tmpm::makeTensor("slice1", 1024, 64);
    slice1.alias_offset = 256;
    tmpm::TensorSpec slice2 = tmpm::makeTensor("slice2", 512, 128);
    slice2.alias_offset = 1536;
    graph.tensors = {
        root,
        view0,
        slice1,
        slice2,
        tmpm::makeTensor("joined", 256, 64),
    };
    graph.ops = {
        {"produce-root", {}, {0}},
        {"view-root", {0}, {1}, tmpm::OpKind::View},
        {"slice-level-1", {1}, {2}, tmpm::OpKind::Slice},
        {"slice-level-2", {2}, {3}, tmpm::OpKind::Slice},
        {"consume-slices", {2, 3}, {4}},
    };

    tmpm::PlanResult plan = tmpm::planGraph(graph);
    printCertificateIfInvalid(plan);
    CHECK(plan.ok);
    CHECK(plan.certificate.valid);
    CHECK(plan.allocations[0].alias_group ==
          plan.allocations[1].alias_group);
    CHECK(plan.allocations[1].alias_group ==
          plan.allocations[2].alias_group);
    CHECK(plan.allocations[2].alias_group ==
          plan.allocations[3].alias_group);
    CHECK(plan.allocations[2].offset ==
          plan.allocations[0].offset + 256);
    CHECK(plan.allocations[3].offset ==
          plan.allocations[0].offset + 1536);
    CHECK(plan.allocations[2].offset % 64 == 0);
    CHECK(plan.allocations[3].offset % 128 == 0);
    CHECK(plan.allocations[4].offset + 256 <= plan.arena_size_bytes);
}

void test_alias_conflict_blocks_in_place() {
    tmpm::GraphSpec graph;
    tmpm::TensorSpec a_view = tmpm::makeTensor("a-view", 256, 64);
    tmpm::TensorSpec late_view = tmpm::makeTensor("late-view", 256, 64);
    late_view.alias_offset = 512;
    graph.tensors = {
        tmpm::makeTensor("root", 1024, 64),
        a_view,
        late_view,
        tmpm::makeTensor("inplace-output", 128, 64),
        tmpm::makeTensor("late-result", 64, 64),
    };
    graph.ops = {
        {"produce-root", {}, {0}},
        {"make-a-view", {0}, {1}, tmpm::OpKind::View},
        {"make-late-view", {0}, {2}, tmpm::OpKind::View},
        {"inplace-a", {1}, {3}, tmpm::OpKind::Generic, true, {}},
        {"consume-late-view", {2}, {4}},
    };

    tmpm::PlanResult plan = tmpm::planGraph(graph);
    printCertificateIfInvalid(plan);
    CHECK(plan.ok);
    CHECK(plan.reuse_decisions.size() == 1);
    CHECK(!plan.reuse_decisions[0].accepted);
    CHECK(plan.reuse_decisions[0].reason.find("alias") !=
          std::string::npos);
    CHECK(plan.certificate.valid);
}

void test_shifted_view_crt_alignment() {
    tmpm::GraphSpec graph;
    tmpm::TensorSpec root = tmpm::makeTensor("root", 512, 64);
    tmpm::TensorSpec shifted_view =
        tmpm::makeTensor("shifted-view", 128, 256);
    shifted_view.alias_offset = 64;
    graph.tensors = {
        root,
        shifted_view,
        tmpm::makeTensor("consumer-output", 32, 1),
    };
    graph.ops = {
        {"produce-root", {}, {0}},
        {"shift-slice", {0}, {1}, tmpm::OpKind::Slice},
        {"consume-view", {1}, {2}},
    };

    tmpm::PlanResult plan = tmpm::planGraph(graph);
    printCertificateIfInvalid(plan);
    CHECK(plan.ok);
    CHECK(plan.certificate.valid);
    CHECK(plan.allocations[0].offset == 192);
    CHECK(plan.allocations[1].offset == 256);
    CHECK(plan.allocations[1].offset % 256 == 0);
    CHECK(plan.allocations[0].offset % 64 == 0);
    CHECK(plan.arena_size_bytes == 704);
}

void test_size_mismatch_blocks_in_place() {
    tmpm::GraphSpec graph;
    graph.tensors = {
        tmpm::makeTensor("small-input", 64, 64),
        tmpm::makeTensor("large-output", 256, 64),
    };
    graph.ops = {
        {"produce", {}, {0}},
        {"bad-inplace", {0}, {1}, tmpm::OpKind::Generic, true, {}},
    };

    tmpm::PlanResult plan = tmpm::planGraph(graph);
    printCertificateIfInvalid(plan);
    CHECK(plan.ok);
    CHECK(!plan.reuse_decisions[0].accepted);
    CHECK(plan.reuse_decisions[0].reason.find("larger") !=
          std::string::npos);
    CHECK(plan.certificate.valid);
}

void test_certificate_detects_tampered_offset() {
    tmpm::GraphSpec graph;
    graph.tensors = {
        tmpm::makeTensor("a", 128, 64),
        tmpm::makeTensor("b", 128, 64),
    };
    graph.ops = {
        {"produce-a", {}, {0}},
        {"produce-b", {0}, {1}},
    };

    tmpm::PlanResult plan = tmpm::planGraph(graph);
    CHECK(plan.ok);
    CHECK(plan.certificate.valid);

    tmpm::PlanResult tampered = plan;
    tampered.allocations[1].offset =
        tampered.allocations[0].offset + 1;
    tmpm::CertificateReport certificate =
        tmpm::verifyCertificate(graph, tampered);
    CHECK(!certificate.valid);
    CHECK(!certificate.errors.empty());
}

void test_invalid_graphs_rejected() {
    {
        tmpm::GraphSpec graph;
        graph.tensors = {tmpm::makeTensor("a", 128, 64)};
        graph.ops.push_back({"bad-ref", {99}, {0}});
        CHECK(!tmpm::planGraph(graph).ok);
    }
    {
        tmpm::GraphSpec graph;
        graph.tensors = {
            tmpm::makeTensor("a", 128, 64),
            tmpm::makeTensor("b", 128, 64),
        };
        graph.ops = {
            {"op0", {}, {0, 1}},
            {"duplicate-producer", {}, {0}},
        };
        CHECK(!tmpm::planGraph(graph).ok);
    }
    {
        tmpm::GraphSpec graph;
        graph.tensors = {
            tmpm::makeTensor("a", 128, 64),
            tmpm::makeTensor("b", 128, 64),
        };
        graph.ops = {
            {"consume-before-produce", {1}, {0}},
            {"produce-b", {}, {1}},
        };
        CHECK(!tmpm::planGraph(graph).ok);
    }
    {
        tmpm::GraphSpec graph;
        graph.tensors = {tmpm::makeTensor("zero", 0, 64)};
        graph.ops.push_back({"produce-zero", {}, {0}});
        CHECK(!tmpm::planGraph(graph).ok);
    }
}

void test_compression_on_layered_chain() {
    tmpm::GraphSpec graph;
    constexpr int kTensors = 24;
    for (int i = 0; i < kTensors; ++i) {
        graph.tensors.push_back(
            tmpm::makeTensor("chain-" + std::to_string(i),
                              1024, 256));
    }
    for (int i = 0; i < kTensors; ++i) {
        if (i == 0) {
            graph.ops.push_back({"produce-0", {}, {0}});
        } else {
            graph.ops.push_back(
                {"chain-" + std::to_string(i),
                 {static_cast<tmpm::TensorId>(i - 1)},
                 {static_cast<tmpm::TensorId>(i)}});
        }
    }

    tmpm::PlanResult plan = tmpm::planGraph(graph);
    printCertificateIfInvalid(plan);
    CHECK(plan.ok);
    CHECK(plan.certificate.valid);
    const std::uint64_t raw_sum =
        static_cast<std::uint64_t>(kTensors) * 1024ULL;
    CHECK(plan.arena_size_bytes < raw_sum / 2);
    CHECK(plan.arena_size_bytes <= plan.sequential_baseline_bytes);
}

void test_random_complex_dags() {
    std::uint64_t total_arena = 0;
    std::uint64_t total_baseline = 0;
    std::uint64_t total_raw = 0;
    std::size_t total_accepted_reuses = 0;
    std::size_t total_alias_groups = 0;

    for (std::uint64_t seed = 1; seed <= 120; ++seed) {
        tmpm::GraphSpec graph = makeRandomGraph(seed, 36);
        tmpm::PlanResult plan = tmpm::planGraph(graph);
        if (!plan.ok || !plan.certificate.valid) {
            std::cerr << "random seed " << seed << " failed\n";
            printCertificateIfInvalid(plan);
            CHECK(plan.ok);
            continue;
        }

        tmpm::CertificateReport independent =
            tmpm::verifyCertificate(graph, plan);
        CHECK(independent.valid);

        tmpm::PlanResult repeated = tmpm::planGraph(graph);
        CHECK(repeated.ok);
        CHECK(repeated.arena_size_bytes == plan.arena_size_bytes);
        CHECK(repeated.reuse_decisions.size() ==
              plan.reuse_decisions.size());
        for (std::size_t i = 0; i < plan.allocations.size(); ++i) {
            CHECK(repeated.allocations[i].offset ==
                  plan.allocations[i].offset);
            CHECK(repeated.allocations[i].storage_group ==
                  plan.allocations[i].storage_group);
        }

        for (const tmpm::TensorAllocation& allocation : plan.allocations) {
            if (allocation.storage == tmpm::TensorStorage::Arena) {
                total_raw += allocation.size_bytes;
            }
        }
        std::uint64_t independent_aligned_upper_bound = 0;
        for (const tmpm::TensorSpec& tensor : graph.tensors) {
            if (tensor.storage == tmpm::TensorStorage::Arena) {
                independent_aligned_upper_bound +=
                    alignedCeil(tensor.size_bytes, tensor.alignment);
            }
        }
        CHECK(plan.arena_size_bytes <= independent_aligned_upper_bound);
        for (const tmpm::ReuseDecision& decision : plan.reuse_decisions) {
            if (decision.accepted) {
                ++total_accepted_reuses;
            }
        }
        for (const tmpm::TensorAllocation& allocation : plan.allocations) {
            total_alias_groups = std::max<std::size_t>(
                total_alias_groups,
                static_cast<std::size_t>(allocation.alias_group) + 1);
        }
        total_arena += plan.arena_size_bytes;
        total_baseline += plan.sequential_baseline_bytes;
    }

    std::cout << "random DAG aggregate: seeds=120 arena=" << total_arena
              << " baseline=" << total_baseline << " raw=" << total_raw
              << " accepted_reuses=" << total_accepted_reuses
              << " alias_groups_seen=" << total_alias_groups << '\n';
    CHECK(total_accepted_reuses > 0);
    CHECK(total_alias_groups > 1);
    CHECK(total_arena < total_raw);
}

void test_large_random_dag_smoke() {
    tmpm::GraphSpec graph = makeRandomGraph(987654321ULL, 140);
    tmpm::PlanResult plan = tmpm::planGraph(graph);
    printCertificateIfInvalid(plan);
    CHECK(plan.ok);
    CHECK(plan.certificate.valid);
    std::uint64_t upper_bound = 0;
    for (const tmpm::TensorSpec& tensor : graph.tensors) {
        if (tensor.storage == tmpm::TensorStorage::Arena) {
            upper_bound += alignedCeil(tensor.size_bytes, tensor.alignment);
        }
    }
    CHECK(plan.arena_size_bytes <= upper_bound);
}

}  // namespace

int main() {
    test_lifetimes_multi_consumer_branch();
    test_safe_in_place_chain();
    test_rejected_in_place_due_other_consumer();
    test_multilevel_view_alias_layout();
    test_shifted_view_crt_alignment();
    test_alias_conflict_blocks_in_place();
    test_size_mismatch_blocks_in_place();
    test_certificate_detects_tampered_offset();
    test_invalid_graphs_rejected();
    test_compression_on_layered_chain();
    test_random_complex_dags();
    test_large_random_dag_smoke();

    std::cout << "checks=" << g_test_checks
              << " failures=" << g_test_failures << '\n';
    if (g_test_failures != 0) {
        return 1;
    }
    std::cout << "All tensor memory planner tests passed.\n";
    return 0;
}
