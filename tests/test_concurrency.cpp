#include <atomic>
#include <thread>
#include <vector>

#include "tdisp/tdisp_monitor.hpp"
#include "test_macros.hpp"

using namespace tdisp;

namespace {

constexpr uint64_t kWindowBase = 0x80000000ULL;

TdiId makeTdi(uint8_t index) {
    TdiId id;
    id.bus = 0x0C;
    id.interfaceIndex = index;
    return id;
}

void testConcurrentReports() {
    TdispMonitor monitor(
        std::vector<AddressWindow>{{kWindowBase, 0x40000000ULL}});
    constexpr int kThreadCount = 8;
    constexpr int kIterations = 200;

    for (int t = 0; t < kThreadCount; ++t) {
        CHECK_OK(monitor.registerInterface(makeTdi(static_cast<uint8_t>(t))));
    }

    std::vector<std::thread> threads;
    std::atomic<int> accepted{0};
    for (int t = 0; t < kThreadCount; ++t) {
        threads.emplace_back([&, t]() {
            ConfigDigest digest{};
            digest[0] = static_cast<uint8_t>(t + 1);
            const MmioRange range{kWindowBase +
                                      static_cast<uint64_t>(t) * 0x10000,
                                  0x1000};
            for (int i = 1; i <= kIterations; ++i) {
                InterfaceReport report;
                report.tdi = makeTdi(static_cast<uint8_t>(t));
                report.reportSequence = static_cast<uint64_t>(i);
                report.configDigest = digest;
                report.mmioRanges = {range};
                if (monitor.interceptReport(report).ok()) {
                    ++accepted;
                }
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    CHECK_TRUE(accepted.load() == kThreadCount * kIterations);

    TdiContext context;
    for (int t = 0; t < kThreadCount; ++t) {
        CHECK_TRUE(monitor.getContext(makeTdi(static_cast<uint8_t>(t)),
                                      context));
        CHECK_TRUE(context.lastReportSequence ==
                   static_cast<uint64_t>(kIterations));
        CHECK_TRUE(context.state == TdiState::Insecure);
    }
}

}  // namespace

int main() {
    testConcurrentReports();
    return tdisp_test::finish("concurrency");
}
