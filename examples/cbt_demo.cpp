#include "cbt/cbt_engine.hpp"

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    using namespace cbt;

    constexpr uint64_t block_size = 64ULL * 1024ULL;
    constexpr uint64_t volume_size = 4ULL * block_size;
    CbtEngine engine(volume_size, static_cast<uint32_t>(block_size));

    const uint64_t first_snapshot = engine.createSnapshot();
    engine.write(100, 1024);
    engine.trim(block_size + 128, 64);
    const uint64_t second_snapshot = engine.createSnapshot();

    const DiffPlan plan = engine.diffSnapshots(first_snapshot, second_snapshot);
    std::cout << "Snapshot " << first_snapshot << " -> " << second_snapshot << '\n';
    for (const ChangeRange& range : plan.ranges) {
        std::cout << "  offset=" << range.offset
                  << " length=" << range.length
                  << " kind=" << (range.is_zero ? "zero/trim" : "data") << '\n';
    }

    std::string state_path;
    if (argc > 1) {
        state_path = argv[1];
    } else {
        const char* temporary_directory = std::getenv("TMPDIR");
        state_path = (temporary_directory != nullptr && temporary_directory[0] != '\0')
                         ? std::string(temporary_directory) + "/cbt_demo.state"
                         : std::string("cbt_demo.state");
    }

    engine.save(state_path);
    RecoveryStatus recovery = RecoveryStatus::CleanShutdown;
    std::unique_ptr<CbtEngine> restored = CbtEngine::load(state_path, &recovery);
    std::cout << "Restored state: recovery=" << recoveryStatusName(recovery)
              << " snapshots=" << restored->snapshots().size() << '\n';
    std::remove(state_path.c_str());
    return 0;
}
