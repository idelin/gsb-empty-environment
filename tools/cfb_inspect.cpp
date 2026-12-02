#include "cfb/CfbInspector.h"

#include <cstdio>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr,
                     "Usage: cfb_inspect <compound-file>\n"
                     "  Inspects an MS-CFB .doc/.xls/.ppt/.msi container and "
                     "prints\n"
                     "  structural findings. Exit code 0 = clean, 1 = "
                     "anomalies found,\n"
                     "  2 = usage / unreadable input.\n");
        return 2;
    }

    cfb::CfbReport report = cfb::CfbInspector::inspectFile(argv[1]);
    std::cout << report.formatText();

    if (report.findings.empty() && !report.headerParsed) {
        return 2;
    }
    return report.hasErrors() ? 1 : 0;
}
