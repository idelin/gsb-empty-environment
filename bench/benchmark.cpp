#include "gsb/convolution.hpp"

#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include <thread>
#include <vector>

using Clock = std::chrono::steady_clock;

static double now_ms() {
    return std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count();
}

static uint64_t rng_state = 0x123456789abcdef0ULL;
static double random_double() {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (static_cast<double>(rng_state >> 11) / 9007199254740992.0 - 0.5) * 2.0;
}

static void fill(double* data, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) data[i] = random_double();
}

static gsb::ConvMode parse_mode(const std::string& text) {
    if (text == "full") return gsb::ConvMode::Full;
    if (text == "valid") return gsb::ConvMode::Valid;
    return gsb::ConvMode::Same;
}

static double peak_rss_mb() {
    struct rusage usage;
    getrusage(RUSAGE_SELF, &usage);
    return static_cast<double>(usage.ru_maxrss) / 1.0e6;
}

struct Config {
    std::size_t n = 999983;
    std::size_t m = 131071;
    int channels = 16;
    std::size_t h = 2048;
    std::size_t w = 2048;
    std::size_t kh = 257;
    std::size_t kw = 257;
    int groups = 4;
    unsigned threads = 1;
    int repeats = 3;
    gsb::ConvMode mode = gsb::ConvMode::Same;
    std::string phase = "all";
};

struct PhaseResult {
    double plan_ms = 0.0;
    double best_ms = 0.0;
    double peak_rss_mb = 0.0;
};

static PhaseResult run_1d_phase(const Config& config) {
    gsb::OutputSpec spec;
    spec.mode = config.mode;
    std::size_t output_count = gsb::output_size_1d(config.n, config.m, config.mode);

    std::vector<double> signals(static_cast<std::size_t>(config.channels) * config.n);
    std::vector<double> kernel(config.m);
    fill(signals.data(), signals.size());
    fill(kernel.data(), kernel.size());

    double plan_start = now_ms();
    gsb::ConvolutionPlan1D plan(kernel.data(), config.m, config.n);
    double plan_ms = now_ms() - plan_start;

    unsigned workers = std::min<unsigned>(
        config.threads, static_cast<unsigned>(std::max(1, config.channels)));
    std::vector<std::vector<double>> outputs(workers, std::vector<double>(output_count));
    std::vector<double> sinks(workers, 0.0);
    double best = std::numeric_limits<double>::infinity();

    for (int repeat = 0; repeat < config.repeats; ++repeat) {
        double start = now_ms();
        std::vector<std::thread> threads;
        for (unsigned worker = 0; worker < workers; ++worker) {
            int begin = static_cast<int>(
                (static_cast<unsigned>(config.channels) * worker) / workers);
            int end = static_cast<int>(
                (static_cast<unsigned>(config.channels) * (worker + 1)) / workers);
            threads.emplace_back([&, worker, begin, end] {
                double local_sink = 0.0;
                for (int channel = begin; channel < end; ++channel) {
                    const double* signal =
                        signals.data() + static_cast<std::size_t>(channel) * config.n;
                    plan.apply(signal, config.n, outputs[worker].data(), spec);
                    local_sink += outputs[worker]
                        [(static_cast<std::size_t>(channel) * 7919) % output_count];
                }
                sinks[worker] = local_sink;
            });
        }
        for (auto& thread : threads) thread.join();
        best = std::min(best, now_ms() - start);
    }

    double sink = 0.0;
    for (double value : sinks) sink += value;
    std::printf("1D channels=%d n=%zu m=%zu threads=%u plan=%.3f ms "
                "best_batch=%.3f ms per_channel=%.3f ms sink=%.6g\n",
                config.channels, config.n, config.m, workers, plan_ms, best,
                best / config.channels, sink);
    double rss = peak_rss_mb();
    std::printf("1D peak_rss_high_water=%.1f MB\n", rss);
    return {plan_ms, best, rss};
}

static PhaseResult run_2d_phase(const Config& config) {
    std::vector<double> kernel(config.kh * config.kw);
    std::vector<double> flipped(config.kh * config.kw);
    fill(kernel.data(), kernel.size());
    for (std::size_t y = 0; y < config.kh; ++y) {
        for (std::size_t x = 0; x < config.kw; ++x) {
            flipped[y * config.kw + x] =
                kernel[(config.kh - 1 - y) * config.kw + (config.kw - 1 - x)];
        }
    }

    gsb::OutputSpec spec;
    spec.mode = config.mode;
    if (config.mode == gsb::ConvMode::Same) {
        spec.center_anchor = false;
        spec.anchor_row = config.kh - 1 - (config.kh - 1) / 2;
        spec.anchor_col = config.kw - 1 - (config.kw - 1) / 2;
    }

    double plan_start = now_ms();
    gsb::ConvolutionPlan2D plan(flipped.data(), config.kh, config.kw, config.h, config.w);
    double plan_ms = now_ms() - plan_start;
    std::size_t output_rows = 0, output_cols = 0;
    plan.output_shape(config.h, config.w, spec, output_rows, output_cols);
    std::size_t output_count = output_rows * output_cols;

    std::vector<double> fields(static_cast<std::size_t>(config.groups) * config.h * config.w);
    fill(fields.data(), fields.size());

    unsigned workers = std::min<unsigned>(
        config.threads, static_cast<unsigned>(std::max(1, config.groups)));
    std::vector<std::vector<double>> outputs(workers, std::vector<double>(output_count));
    std::vector<double> sinks(workers, 0.0);
    double best = std::numeric_limits<double>::infinity();

    for (int repeat = 0; repeat < config.repeats; ++repeat) {
        double start = now_ms();
        std::vector<std::thread> threads;
        for (unsigned worker = 0; worker < workers; ++worker) {
            int begin = static_cast<int>(
                (static_cast<unsigned>(config.groups) * worker) / workers);
            int end = static_cast<int>(
                (static_cast<unsigned>(config.groups) * (worker + 1)) / workers);
            threads.emplace_back([&, worker, begin, end] {
                double local_sink = 0.0;
                for (int group = begin; group < end; ++group) {
                    const double* field =
                        fields.data() + static_cast<std::size_t>(group) * config.h * config.w;
                    plan.apply(field, config.h, config.w, outputs[worker].data(), spec);
                    local_sink += outputs[worker]
                        [(static_cast<std::size_t>(group) * 104729) % output_count];
                }
                sinks[worker] = local_sink;
            });
        }
        for (auto& thread : threads) thread.join();
        best = std::min(best, now_ms() - start);
    }

    double sink = 0.0;
    for (double value : sinks) sink += value;
    std::printf("2D groups=%d %zux%zu kernel=%zux%zu output=%zux%zu threads=%u "
                "plan=%.3f ms best_batch=%.3f ms per_group=%.3f ms sink=%.6g\n",
                config.groups, config.h, config.w, config.kh, config.kw,
                output_rows, output_cols, workers, plan_ms, best,
                best / config.groups, sink);
    double rss = peak_rss_mb();
    std::printf("2D peak_rss_high_water=%.1f MB\n", rss);
    return {plan_ms, best, rss};
}

int main(int argc, char** argv) {
    Config config;
    for (int i = 1; i < argc; ++i) {
        std::string argument = argv[i];
        auto next = [&](const char* name) -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", name);
                std::exit(2);
            }
            return argv[++i];
        };
        if (argument == "--n") config.n = std::stoull(next("--n"));
        else if (argument == "--m") config.m = std::stoull(next("--m"));
        else if (argument == "--channels") config.channels = std::stoi(next("--channels"));
        else if (argument == "--h") config.h = std::stoull(next("--h"));
        else if (argument == "--w") config.w = std::stoull(next("--w"));
        else if (argument == "--kh") config.kh = std::stoull(next("--kh"));
        else if (argument == "--kw") config.kw = std::stoull(next("--kw"));
        else if (argument == "--groups") config.groups = std::stoi(next("--groups"));
        else if (argument == "--threads") config.threads = static_cast<unsigned>(std::stoi(next("--threads")));
        else if (argument == "--repeats") config.repeats = std::stoi(next("--repeats"));
        else if (argument == "--mode") config.mode = parse_mode(next("--mode"));
        else if (argument == "--phase") config.phase = next("--phase");
        else if (argument == "--help" || argument == "-h") {
            std::printf("usage: gsb_bench [--phase all|1d|2d] [--n N] [--m M] [--channels C] "
                        "[--h H] [--w W] [--kh KH] [--kw KW] [--groups G] "
                        "[--threads T] [--repeats R] [--mode full|same|valid]\n");
            return 0;
        }
    }
    if (config.threads == 0) {
        config.threads = std::max(1u, static_cast<unsigned>(std::thread::hardware_concurrency()));
    }

    std::printf("GSB_BENCH phase=%s threads=%u repeats=%d mode=%s\n", config.phase.c_str(),
                config.threads, config.repeats,
                config.mode == gsb::ConvMode::Full ? "full"
                : config.mode == gsb::ConvMode::Valid ? "valid" : "same");
    if (config.phase == "1d") {
        PhaseResult one_d = run_1d_phase(config);
        std::printf("phase_1d_best=%.3f ms peak_rss=%.1f MB\n", one_d.best_ms, one_d.peak_rss_mb);
        return 0;
    }
    if (config.phase == "2d") {
        PhaseResult two_d = run_2d_phase(config);
        std::printf("phase_2d_best=%.3f ms peak_rss=%.1f MB\n", two_d.best_ms, two_d.peak_rss_mb);
        return 0;
    }

    PhaseResult one_d = run_1d_phase(config);
    PhaseResult two_d = run_2d_phase(config);
    double combined = one_d.best_ms + two_d.best_ms;
    std::printf("combined_best=%.3f ms target=620 ms %s\n", combined,
                combined <= 620.0 ? "PASS" : "BELOW_TARGET");
    std::printf("peak_rss_high_water=%.1f MB memory_target=380 MB %s\n",
                std::max(one_d.peak_rss_mb, two_d.peak_rss_mb),
                std::max(one_d.peak_rss_mb, two_d.peak_rss_mb) <= 380.0 ? "PASS" : "CHECK");
    return combined <= 620.0 ? 0 : 1;
}
