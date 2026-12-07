#include "ecoff_scan/ecoff_scanner.hpp"

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    ecoff_scan::ScanOptions options;
    options.max_input_bytes = 64U * 1024U * 1024U;
    options.max_graph_nodes = 250000;
    options.max_relocation_records = 250000;
    const ecoff_scan::ScanReport report = ecoff_scan::scan_ecoff(data, size, options);
    return report.completed ? 0 : 1;
}
