#include "udf_inspector/udf_inspector.hpp"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: udf_inspect <image.udf|image.iso>\n";
        return 2;
    }

    UdfInspector inspector;
    UdfReport report = inspector.inspectFile(argv[1]);
    std::cout << report.toText();

    if (!report.inspectionComplete) {
        return 2;
    }
    return report.accepted() ? 0 : 1;
}
