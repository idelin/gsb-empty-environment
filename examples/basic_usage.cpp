// Minimal embedding example: a front-end ingestion service calls
// fitsguard::validateFile before handing the FITS bytes to its parser.
//
//   fits_guard_example <file.fits>

#include "fits_guard/fits_guard.hpp"

#include <iostream>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: fits_guard_example <file.fits>\n";
        return 2;
    }

    fitsguard::Options options;
    // Service-specific fail-closed policy; tune per ingestion tier.
    options.max_declared_data_bytes = 512ULL * 1024 * 1024;
    options.scan_heap = true;

    fitsguard::Report report = fitsguard::validateFile(argv[1], options);

    if (report.valid) {
        std::cout << "accepted " << report.hdus.size()
                  << " HDU(s); heap cells checked per BINTABLE:\n";
        for (const fitsguard::HduInfo& hdu : report.hdus) {
            if (hdu.kind == "BINTABLE") {
                std::cout << "  HDU " << hdu.index << ": "
                          << hdu.heap_cells_scanned << " descriptor(s) ok\n";
            }
        }
        return 0;
    }

    std::cerr << "rejected FITS:\n" << report.describe();
    // The pipeline should drop/quarantine the file and emit the stable
    // error codes (fitsguard::error_code_name) to its audit log.
    return 1;
}
