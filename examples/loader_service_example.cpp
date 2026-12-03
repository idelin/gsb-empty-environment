// Demonstrates embedding the verification library in a partition loading
// service: every load request is gated by the ARINC 653 validator and a
// deterministic load image is produced only for accepted configurations.

#include "arinc653/arinc653.hpp"

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

int main(int argc, char** argv) {
    const std::string configPath =
        argc > 1 ? argv[1] : "examples/configs/valid_system.json";

    std::ifstream stream(configPath, std::ios::binary);
    if (!stream) {
        std::cerr << "partition-loader demo: cannot open " << configPath << '\n';
        return 2;
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();

    arinc653::ValidationOptions options;
    arinc653::PartitionLoadingService service(options);
    arinc653::LoadOutcome outcome = service.loadJsonText(buffer.str());

    std::cout << outcome.report.toText();
    if (!outcome.accepted) {
        std::cerr << "partition-loader demo: deployment rejected; "
                     "partition loading service refused the configuration\n";
        return 1;
    }

    std::cout << "\nPartition loading service trace:\n";
    for (const std::string& line : outcome.trace) {
        std::cout << "  " << line << '\n';
    }

    std::cout << "\nLoaded partitions:\n";
    for (const arinc653::LoadedPartition& partition : outcome.partitions) {
        std::cout << "  - " << partition.id << " (" << partition.name << ", "
                  << arinc653::criticalityCode(partition.criticality) << "): "
                  << partition.memory.size() << " memory mapping(s), "
                  << partition.windows.size() << " window(s), "
                  << partition.sourcedPorts.size() << " published port(s), "
                  << partition.consumedPorts.size() << " consumed port(s)\n";
    }
    return 0;
}
