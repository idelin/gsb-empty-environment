#include "iso9660scan/iso9660_scan.hpp"

#include "engine.hpp"

#include <exception>
#include <new>

namespace iso9660scan {

ScanResult scan_buffer(const std::uint8_t* data, std::size_t size,
                       const ScanOptions& options) {
    try {
        Engine engine(data, size, options);
        return engine.run();
    } catch (const std::exception& error) {
        ScanResult result;
        result.scanned = true;
        result.image_size = size;
        result.sector_size = options.sector_size;
        Finding finding(rule::kInternalError, Severity::Critical,
                         "Scanner caught an unexpected exception",
                         std::string("The parser safety net intercepted: ") + error.what());
        result.findings.push_back(std::move(finding));
        return result;
    } catch (...) {
        ScanResult result;
        result.scanned = true;
        result.image_size = size;
        result.sector_size = options.sector_size;
        result.findings.emplace_back(rule::kInternalError, Severity::Critical,
                                    "Scanner caught an unknown exception");
        return result;
    }
}

ScanResult scan_bytes(const std::vector<std::uint8_t>& image,
                     const ScanOptions& options) {
    return scan_buffer(image.empty() ? nullptr : image.data(), image.size(), options);
}

}  // namespace iso9660scan
