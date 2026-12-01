// Minimal end-to-end ARIES usage example:
//   1. create a slotted page and run a committed transaction,
//   2. run an uncommitted transaction with a dirty page flush (STEAL),
//   3. simulate a crash by dropping the engine and reopening the directory,
//   4. run Analysis -> Redo -> Undo and verify the converged contents.
#include "aries/database.hpp"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

using namespace aries;

namespace fs = std::filesystem;

int main() {
    std::string directory;
    if (const char* tmp = std::getenv("TMPDIR"); tmp != nullptr && *tmp != '\0') {
        directory = std::string(tmp) + "/aries-quickstart";
    } else {
        directory = "aries-quickstart-data";
    }
    std::error_code ec;
    fs::remove_all(directory, ec);

    {
        DatabaseConfig config;
        config.directory = directory;
        config.fsync = true;
        auto db = Database::open(config);

        const PageId page = db->createPage();

        const TxId committed = db->begin();
        const SlotId slot = db->insertSlot(
            committed, page, std::vector<uint8_t>{'h', 'e', 'l', 'l', 'o'});
        db->updateSlot(committed, page, slot,
                       std::vector<uint8_t>{'w', 'o', 'r', 'l', 'd'});
        db->commit(committed);
        db->checkpoint();

        const TxId uncommitted = db->begin();
        db->insertSlot(uncommitted, page,
                       std::vector<uint8_t>{'d', 'i', 'r', 't', 'y'});
        db->flushPage(page);  // STEAL: uncommitted dirty page may hit disk.
        // Engine is abandoned here, exactly like a process crash.
    }

    DatabaseConfig recovery_config;
    recovery_config.directory = directory;
    recovery_config.fsync = true;
    auto recovered = Database::open(recovery_config);
    const RecoveryStats stats = recovered->recover();

    const auto committed_image = recovered->readSlot(0, 0);
    const auto rolled_back = recovered->readSlot(0, 1);

    const bool committed_ok =
        committed_image.has_value() &&
        committed_image->data == std::vector<uint8_t>{'w', 'o', 'r', 'l', 'd'};
    const bool rolled_back_ok =
        !rolled_back.has_value() || rolled_back->length == 0;

    std::cout << "ARIES quickstart: checkpoint="
              << (stats.checkpoint_found ? "yes" : "no")
              << " redo_applied=" << stats.redo_applied
              << " clrs=" << stats.clrs_written
              << " committed_slot_ok=" << (committed_ok ? "true" : "false")
              << " uncommitted_slot_rolled_back="
              << (rolled_back_ok ? "true" : "false") << '\n';

    fs::remove_all(directory, ec);
    return (stats.completed && committed_ok && rolled_back_ok) ? 0 : 1;
}
