#include "arinc653/validator.hpp"

#include "arinc653/config.hpp"

#include "detail/checks.hpp"

#include <fstream>
#include <sstream>

namespace arinc653 {

ValidationReport validate(const SystemConfig& config, const ValidationOptions& options) {
    ValidationReport report;

    detail::checkIdentifiers(config, report);
    detail::checkMemory(config, options, report);
    detail::checkSchedule(config, options, report);
    detail::checkPorts(config, options, report);
    detail::checkHealthMonitor(config, options, report);
    detail::checkCascade(config, options, report);

    return report;
}

ValidationReport validateJsonText(const std::string& jsonText,
                                  const ValidationOptions& options) {
    ValidationReport report;
    ConfigLoadResult loaded;
    try {
        loaded = loadConfigFromText(jsonText);
    } catch (const ConfigParseException& error) {
        report.addError("CONFIG_PARSE_ERROR", error.what(), "$");
        return report;
    }

    report = validate(loaded.config, options);
    for (Finding& finding : loaded.findings) {
        report.add(std::move(finding));
    }
    return report;
}

ValidationReport validateJsonFile(const std::string& path,
                                  const ValidationOptions& options) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        ValidationReport report;
        report.addError("CONFIG_IO_ERROR", "cannot open configuration file: " + path, path);
        return report;
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return validateJsonText(buffer.str(), options);
}

bool acceptedForDeployment(const ValidationReport& report,
                          const ValidationOptions& options) {
    if (report.hasErrors()) return false;
    if (options.warnings_as_errors && report.hasWarnings()) return false;
    return true;
}

} // namespace arinc653
