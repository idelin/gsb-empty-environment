#include "detail/checks.hpp"

#include <map>

namespace arinc653::detail {

void checkSchedule(const SystemConfig& config, const ValidationOptions& options,
                   ValidationReport& report) {
    if (!options.check_schedule) return;

    const U64 majorFrame = config.schedule.majorFrameUs;
    if (majorFrame == 0) {
        report.addError("SCHEDULE_MAJOR_FRAME_INVALID",
                        "Schedule major frame duration (major_frame_us) must be greater than zero",
                        "schedule.major_frame_us");
    }

    struct WindowSpan {
        std::size_t index;
        const TimeWindow* window;
        U64 end;
        bool valid;
    };
    std::vector<WindowSpan> spans;
    std::map<std::string, std::size_t> windowsByPartition;

    for (std::size_t i = 0; i < config.schedule.windows.size(); ++i) {
        const TimeWindow& window = config.schedule.windows[i];
        const std::string path = "schedule.windows[" + std::to_string(i) + "]";
        const std::string label = window.id.empty()
                                      ? ("window #" + std::to_string(i) + " (" + window.partition + ")")
                                      : ("window '" + window.id + "' (" + window.partition + ")");

        if (window.partition.empty()) {
            report.addError("WINDOW_PARTITION_MISSING",
                            "Time window " + label + " does not reference a partition", path);
        } else if (findPartition(config, window.partition) == nullptr) {
            report.addError("WINDOW_UNKNOWN_PARTITION",
                            "Time window " + label + " references unknown partition '" +
                                window.partition + "'",
                            path, {window.partition});
        } else {
            ++windowsByPartition[window.partition];
        }

        if (window.durationUs == 0) {
            report.addError("WINDOW_ZERO_DURATION",
                            "Time window " + label + " has zero duration",
                            path + ".duration_us", {window.partition});
        }

        U64 end = 0;
        bool valid = checkedEnd(window.startUs, window.durationUs, end);
        if (!valid) {
            report.addError("WINDOW_RANGE_OVERFLOW",
                            "Time window " + label + " start/duration overflow u64", path,
                            {window.partition});
        } else if (majorFrame > 0 && (window.startUs > majorFrame || end > majorFrame)) {
            report.addError("WINDOW_OUTSIDE_FRAME",
                            "Time window " + label + " [" + std::to_string(window.startUs) +
                                ", " + std::to_string(end) + " us] exceeds major frame of " +
                                std::to_string(majorFrame) + " us",
                            path, {window.partition});
        }
        spans.push_back({i, &window, end, valid});
    }

    // Pairwise overlap within the static table: temporal isolation invariant.
    for (std::size_t i = 0; i < spans.size(); ++i) {
        if (!spans[i].valid) continue;
        for (std::size_t j = i + 1; j < spans.size(); ++j) {
            if (!spans[j].valid) continue;
            const TimeWindow& a = *spans[i].window;
            const TimeWindow& b = *spans[j].window;
            if (intervalsOverlap(a.startUs, spans[i].end, b.startUs, spans[j].end)) {
                report.addError(
                    "WINDOW_OVERLAP",
                    "Scheduling windows overlap: " +
                        (a.id.empty() ? ("#" + std::to_string(i)) : ("'" + a.id + "'")) +
                        " [" + std::to_string(a.startUs) + "," + std::to_string(spans[i].end) +
                        ") partition '" + a.partition + "' vs " +
                        (b.id.empty() ? ("#" + std::to_string(j)) : ("'" + b.id + "'")) +
                        " [" + std::to_string(b.startUs) + "," + std::to_string(spans[j].end) +
                        ") partition '" + b.partition + "'",
                    "schedule.windows", {a.partition, b.partition});
            }
        }
    }

    // Every partition must receive at least one static window in the frame.
    for (const Partition& partition : config.partitions) {
        if (windowsByPartition.find(partition.id) == windowsByPartition.end()) {
            report.addError("PARTITION_UNSCHEDULED",
                            "Partition '" + partition.id +
                                "' has no time window in the major schedule",
                            "schedule.windows", {partition.id});
        }
    }

    // Advisory utilization figure (only meaningful when the table is consistent).
    if (majorFrame > 0 && !config.schedule.windows.empty()) {
        U64 total = 0;
        bool overflow = false;
        for (const TimeWindow& window : config.schedule.windows) {
            if (total > majorFrame || window.durationUs > majorFrame - total) {
                // Sum may exceed frame; keep saturation for the percentage.
                overflow = true;
                total = majorFrame;
                break;
            }
            total += window.durationUs;
        }
        if (!overflow) {
            const unsigned percent = static_cast<unsigned>((total * 100ULL) / majorFrame);
            report.addInfo("SCHEDULE_UTILIZATION",
                            "Static schedule reserves " + std::to_string(total) + " of " +
                                std::to_string(majorFrame) + " us per major frame (" +
                                std::to_string(percent) + "% utilization)",
                            "schedule");
        }
    }
}

} // namespace arinc653::detail
