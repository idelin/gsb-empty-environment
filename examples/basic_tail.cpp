// Minimal import example: tail one log file, merge multi-line stack traces,
// and ack every delivered batch. Checkpoints live in <state-dir>.
//
// Build: cmake --build build --target tailer_demo
// Run:   ./build/tailer_demo /var/log/app.log ./tailer-state

#include "tailer/tailer.hpp"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <string>
#include <thread>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: tailer_demo <log-file> [state-dir] [run-seconds]\n";
        return 2;
    }

    tailer::TailerConfig config;
    config.path = argv[1];
    config.stateDir = argc > 2 ? argv[2] : "./tailer-state";
    config.parser.continuationPrefixes = {"Caused by:", "Suppressed:", "\tat "};
    config.parser.flushTimeoutMs = 2000;

    tailer::Tailer tailer(config);

    const std::uint64_t runSeconds = argc > 3 ? std::stoull(argv[3]) : 0ULL;
    auto deadline = std::chrono::steady_clock::now() +
                    std::chrono::seconds(static_cast<long long>(runSeconds == 0 ? 3600 : runSeconds));

    for (;;) {
        tailer.poll();

        tailer::Batch batch;
        while (tailer.fetchBatch(batch)) {
            for (const tailer::LogEvent& event : batch.events) {
                std::cout << event.text << '\n';
            }
            // Downstream consumed the whole batch: acknowledge so the
            // (inode, fingerprint) checkpoint can advance.
            tailer.ackBatch(batch.id);
        }

        if (runSeconds != 0 && std::chrono::steady_clock::now() >= deadline) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    tailer.flushPending();
    tailer::Batch batch;
    while (tailer.fetchBatch(batch)) {
        for (const tailer::LogEvent& event : batch.events) {
            std::cout << event.text << '\n';
        }
        tailer.ackBatch(batch.id);
    }
    return 0;
}
