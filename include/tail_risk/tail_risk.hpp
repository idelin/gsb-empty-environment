#ifndef TAIL_RISK_TAIL_RISK_HPP
#define TAIL_RISK_TAIL_RISK_HPP

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

namespace tail_risk {

inline constexpr std::size_t kDefaultCapacity = 65536;
inline constexpr std::size_t kDefaultArchiveCapacity = 16384;
inline constexpr std::size_t kDefaultStagingCapacity = 262144;
inline constexpr std::uint16_t kFormatVersion = 4;

enum class ErrorCode : std::uint8_t {
    Ok = 0,
    InvalidWeight,
    InvalidConfidence,
    NonFiniteValue,
    InvalidArgument,
    EmptyState,
    InvalidSerialization
};

struct Error {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    Error() = default;
    Error(ErrorCode error_code, std::string error_message)
        : code(error_code), message(std::move(error_message)) {}
};

inline const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::InvalidWeight: return "InvalidWeight";
        case ErrorCode::InvalidConfidence: return "InvalidConfidence";
        case ErrorCode::NonFiniteValue: return "NonFiniteValue";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
        case ErrorCode::EmptyState: return "EmptyState";
        case ErrorCode::InvalidSerialization: return "InvalidSerialization";
    }
    return "Unknown";
}

class Status {
public:
    Status() = default;
    explicit Status(Error error) : error_(std::move(error)) {}

    static Status success() { return Status(); }
    static Status failure(ErrorCode code, std::string message) {
        return Status(Error(code, std::move(message)));
    }

    bool ok() const noexcept { return error_.code == ErrorCode::Ok; }
    explicit operator bool() const noexcept { return ok(); }
    const Error& error() const noexcept { return error_; }
    ErrorCode code() const noexcept { return error_.code; }

private:
    Error error_;
};

template <typename T>
class Result {
public:
    Result(const T& value) : ok_(true), value_(value) {}
    Result(T&& value) : ok_(true), value_(std::move(value)) {}
    Result(const Error& error) : ok_(false), error_(error) {}
    Result(Error&& error) : ok_(false), error_(std::move(error)) {}

    bool ok() const noexcept { return ok_; }
    explicit operator bool() const noexcept { return ok_; }
    const T& value() const { return value_; }
    T& value() { return value_; }
    T value_or(T fallback) const { return ok_ ? value_ : std::move(fallback); }
    const Error& error() const noexcept { return error_; }
    ErrorCode code() const noexcept { return error_.code; }

private:
    bool ok_ = false;
    T value_{};
    Error error_;
};

struct Weight {
    double mantissa = 0.0;
    std::int32_t exponent = 0;
};

struct Segment {
    double left = 0.0;
    double right = 0.0;
    Weight mass;
    double mean = 0.0;
};

struct WeightedSample {
    double value = 0.0;
    double weight = 1.0;
};

struct TailRiskEstimate {
    double confidence = 0.0;
    double quantile = 0.0;
    double conditional_tail_expectation = 0.0;
    double tail_probability = 0.0;
    std::uint64_t sample_count = 0;
    std::size_t segment_count = 0;
};

inline Weight make_weight(double value) noexcept {
    int exponent = 0;
    double mantissa = std::frexp(value, &exponent);
    return Weight{mantissa, static_cast<std::int32_t>(exponent)};
}

inline long double weight_as_long_double(const Weight& weight) noexcept {
    return std::ldexp(static_cast<long double>(weight.mantissa),
                      static_cast<int>(weight.exponent));
}

inline Weight weight_add(const Weight& lhs, const Weight& rhs) noexcept {
    if (lhs.mantissa == 0.0) return rhs;
    if (rhs.mantissa == 0.0) return lhs;

    const Weight& high = lhs.exponent >= rhs.exponent ? lhs : rhs;
    const Weight& low = lhs.exponent >= rhs.exponent ? rhs : lhs;
    const int shift = static_cast<int>(low.exponent - high.exponent);

    long double aligned_low =
        std::ldexp(static_cast<long double>(low.mantissa), shift);
    long double sum = static_cast<long double>(high.mantissa) + aligned_low;

    int normalized_exponent = 0;
    long double mantissa = std::frexp(sum, &normalized_exponent);
    return Weight{static_cast<double>(mantissa),
                  static_cast<std::int32_t>(high.exponent + normalized_exponent)};
}

inline Weight weight_divide_integer(const Weight& weight, std::size_t divisor) noexcept {
    long double scaled =
        static_cast<long double>(weight.mantissa) /
        static_cast<long double>(divisor == 0 ? 1 : divisor);
    int exponent = 0;
    long double mantissa = std::frexp(scaled, &exponent);
    return Weight{static_cast<double>(mantissa),
                  static_cast<std::int32_t>(weight.exponent + exponent)};
}

inline Weight weight_scale_fraction(const Weight& weight,
                                    long double fraction) noexcept {
    if (!(fraction > 0.0L) || weight.mantissa == 0.0) return Weight{};
    int exponent = 0;
    long double scaled =
        static_cast<long double>(weight.mantissa) * fraction;
    long double mantissa = std::frexp(scaled, &exponent);
    return Weight{static_cast<double>(mantissa),
                  static_cast<std::int32_t>(weight.exponent + exponent)};
}

inline long double weight_ratio(const Weight& weight, const Weight& total) noexcept {
    if (total.mantissa == 0.0) return 0.0L;
    const int shift = static_cast<int>(weight.exponent - total.exponent);
    return std::ldexp(static_cast<long double>(weight.mantissa), shift) /
           static_cast<long double>(total.mantissa);
}

inline int compare_weight(const Weight& lhs, const Weight& rhs) noexcept {
    const long double left = weight_as_long_double(lhs);
    const long double right = weight_as_long_double(rhs);
    if (left < right) return -1;
    if (left > right) return 1;
    return 0;
}

inline long double adaptive_grid_rank(std::size_t index,
                                       std::size_t capacity) noexcept {
    if (capacity == 0 || index == 0) return 0.0L;
    if (index >= capacity) return 1.0L;
    const long double u =
        static_cast<long double>(index) / static_cast<long double>(capacity);
    constexpr long double concentration = 4.0L;
    const long double mapped =
        std::tanh((u - 0.5L) * concentration) /
        std::tanh(0.5L * concentration);
    return std::max(0.0L, std::min(1.0L, 0.5L + 0.5L * mapped));
}

inline double segment_left_key(const Segment& segment) noexcept {
    return segment.left;
}

inline double segment_right_key(const Segment& segment) noexcept {
    return segment.right;
}

inline double record_x_key(const WeightedSample& sample) noexcept {
    return sample.value;
}

struct RawRecord {
    double x = 0.0;
    Weight weight;
};

inline double record_x_key(const RawRecord& record) noexcept {
    return record.x;
}

inline bool segment_order_less(const Segment& lhs, const Segment& rhs) noexcept {
    if (lhs.left != rhs.left) return lhs.left < rhs.left;
    if (lhs.right != rhs.right) return lhs.right < rhs.right;
    if (lhs.mass.exponent != rhs.mass.exponent)
        return lhs.mass.exponent < rhs.mass.exponent;
    return lhs.mass.mantissa < rhs.mass.mantissa;
}

inline bool raw_record_less(const RawRecord& lhs, const RawRecord& rhs) noexcept {
    if (lhs.x != rhs.x) return lhs.x < rhs.x;
    if (lhs.weight.exponent != rhs.weight.exponent)
        return lhs.weight.exponent < rhs.weight.exponent;
    return lhs.weight.mantissa < rhs.weight.mantissa;
}

inline std::uint64_t double_order_key(double value) noexcept {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    if ((bits & (std::uint64_t{1} << 63)) != 0) {
        return ~bits;
    }
    return bits ^ (std::uint64_t{1} << 63);
}

inline void radix_sort_raw_records(std::vector<RawRecord>& records,
                                   std::vector<RawRecord>& temporary) {
    if (records.size() < 2) return;
    temporary.resize(records.size());

    constexpr std::size_t digits = 1u << 16;
    std::array<std::uint32_t, digits> counts{};
    std::array<std::uint32_t, digits> positions{};

    for (int pass = 0; pass < 4; ++pass) {
        const int shift = pass * 16;
        counts.fill(0);
        for (const RawRecord& record : records) {
            const std::uint64_t key = double_order_key(record.x);
            const std::uint32_t digit =
                static_cast<std::uint32_t>((key >> shift) & 0xffffu);
            ++counts[digit];
        }

        std::uint32_t offset = 0;
        for (std::size_t digit = 0; digit < digits; ++digit) {
            positions[digit] = offset;
            offset += counts[digit];
        }

        for (const RawRecord& record : records) {
            const std::uint64_t key = double_order_key(record.x);
            const std::uint32_t digit =
                static_cast<std::uint32_t>((key >> shift) & 0xffffu);
            temporary[positions[digit]++] = record;
        }
        records.swap(temporary);
    }
}

inline bool atom_segment_less(const Segment& lhs, const Segment& rhs) noexcept {
    if (lhs.left != rhs.left) return lhs.left < rhs.left;
    if (lhs.mass.exponent != rhs.mass.exponent)
        return lhs.mass.exponent < rhs.mass.exponent;
    return lhs.mass.mantissa < rhs.mass.mantissa;
}

inline std::vector<Segment> merge_centroid_atoms(
    const std::vector<Segment>& grid, const std::vector<RawRecord>& raw) {
    std::vector<Segment> items;
    items.reserve(grid.size() + raw.size());

    std::size_t gi = 0;
    std::size_t ri = 0;
    while (gi < grid.size() && ri < raw.size()) {
        const double grid_key = grid[gi].mean;
        const double raw_key = raw[ri].x;
        bool take_grid;
        if (grid_key != raw_key) {
            take_grid = grid_key < raw_key;
        } else {
            take_grid = grid[gi].mass.exponent <= raw[ri].weight.exponent;
        }
        if (take_grid) {
            const Segment& centroid = grid[gi++];
            items.push_back(Segment{
                centroid.mean, centroid.mean, centroid.mass, centroid.mean});
        } else {
            const RawRecord& record = raw[ri++];
            items.push_back(Segment{
                record.x, record.x, record.weight, record.x});
        }
    }
    while (gi < grid.size()) {
        const Segment& centroid = grid[gi++];
        items.push_back(Segment{
            centroid.mean, centroid.mean, centroid.mass, centroid.mean});
    }
    while (ri < raw.size()) {
        const RawRecord& record = raw[ri++];
        items.push_back(Segment{
            record.x, record.x, record.weight, record.x});
    }
    return items;
}

inline std::vector<RawRecord> merge_raw_prefixes(
    const std::vector<RawRecord>& lhs, std::size_t lhs_count,
    const std::vector<RawRecord>& rhs, std::size_t rhs_count) {
    std::vector<RawRecord> merged;
    merged.reserve(lhs_count + rhs_count);
    std::size_t li = 0;
    std::size_t ri = 0;
    while (li < lhs_count && ri < rhs_count) {
        if (lhs[li].x <= rhs[ri].x) {
            merged.push_back(lhs[li++]);
        } else {
            merged.push_back(rhs[ri++]);
        }
    }
    while (li < lhs_count) merged.push_back(lhs[li++]);
    while (ri < rhs_count) merged.push_back(rhs[ri++]);
    return merged;
}

namespace detail {

inline std::uint32_t fnv1a32(const std::uint8_t* data, std::size_t size) noexcept {
    std::uint32_t hash = 2166136261u;
    for (std::size_t i = 0; i < size; ++i) {
        hash ^= static_cast<std::uint32_t>(data[i]);
        hash *= 16777619u;
    }
    return hash;
}

inline void append_u16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xffu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
}

inline void append_u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i)
        out.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu));
}

inline void append_u64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    for (int i = 0; i < 8; ++i)
        out.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu));
}

inline void append_f64(std::vector<std::uint8_t>& out, double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    append_u64(out, bits);
}

inline void append_weight(std::vector<std::uint8_t>& out, const Weight& weight) {
    append_f64(out, weight.mantissa);
    append_u32(out, static_cast<std::uint32_t>(weight.exponent));
}

class ByteReader {
public:
    ByteReader(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    bool ok() const noexcept { return ok_; }
    std::size_t position() const noexcept { return pos_; }

    std::uint16_t read_u16() {
        if (!ensure(2)) return 0;
        std::uint16_t value = static_cast<std::uint16_t>(data_[pos_]);
        value |= static_cast<std::uint16_t>(data_[pos_ + 1]) << 8;
        pos_ += 2;
        return value;
    }

    std::uint32_t read_u32() {
        if (!ensure(4)) return 0;
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i)
            value |= static_cast<std::uint32_t>(data_[pos_ + i]) << (8 * i);
        pos_ += 4;
        return value;
    }

    std::uint64_t read_u64() {
        if (!ensure(8)) return 0;
        std::uint64_t value = 0;
        for (int i = 0; i < 8; ++i)
            value |= static_cast<std::uint64_t>(data_[pos_ + i]) << (8 * i);
        pos_ += 8;
        return value;
    }

    double read_f64() {
        const std::uint64_t bits = read_u64();
        double value = 0.0;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    Weight read_weight() {
        Weight weight;
        weight.mantissa = read_f64();
        weight.exponent = static_cast<std::int32_t>(read_u32());
        return weight;
    }

private:
    bool ensure(std::size_t count) {
        if (pos_ > size_ || size_ - pos_ < count) {
            ok_ = false;
            return false;
        }
        return true;
    }

    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_ = 0;
    bool ok_ = true;
};

inline std::vector<long double> cumulative_masses(const std::vector<Segment>& segments,
                                                 const Weight& total) {
    std::vector<long double> cumulative(segments.size());
    long double sum = 0.0L;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        sum += weight_ratio(segments[i].mass, total);
        cumulative[i] = sum;
    }
    return cumulative;
}

struct PoolEvent {
    double x;
    long double density_delta;
    long double atom_mass;
};

inline bool pool_event_less(const PoolEvent& lhs, const PoolEvent& rhs) noexcept {
    if (lhs.x != rhs.x) return lhs.x < rhs.x;
    if (lhs.density_delta != rhs.density_delta)
        return lhs.density_delta < rhs.density_delta;
    return lhs.atom_mass < rhs.atom_mass;
}

inline std::vector<Segment> pool_components(const std::vector<Segment>& components,
                                           const Weight& total) {
    std::vector<PoolEvent> events;
    events.reserve(components.size() * 2);

    for (const Segment& component : components) {
        const long double fraction = weight_ratio(component.mass, total);
        if (!(fraction > 0.0L)) continue;
        if (component.left == component.right) {
            events.push_back(PoolEvent{component.left, 0.0L, fraction});
        } else {
            const long double width =
                static_cast<long double>(component.right) -
                static_cast<long double>(component.left);
            if (!(width > 0.0L)) {
                events.push_back(PoolEvent{component.left, 0.0L, fraction});
                continue;
            }
            const long double density = fraction / width;
            events.push_back(PoolEvent{component.left, density, 0.0L});
            events.push_back(PoolEvent{component.right, -density, 0.0L});
        }
    }

    if (events.empty()) return {};
    std::sort(events.begin(), events.end(), pool_event_less);

    std::vector<Segment> pieces;
    pieces.reserve(events.size());

    long double density = 0.0L;
    long double density_compensation = 0.0L;
    double previous_x = events.front().x;
    std::size_t i = 0;

    auto make_piece = [&](double left, double right,
                          long double normalized_mass) -> Segment {
        Weight mass = weight_scale_fraction(total, normalized_mass);
        Segment piece{left, right, mass, static_cast<double>((
            static_cast<long double>(left) + static_cast<long double>(right)) * 0.5L)};
        return piece;
    };

    while (i < events.size()) {
        const double x = events[i].x;
        if (x > previous_x) {
            long double interval_mass =
                density * static_cast<long double>(x - previous_x);
            if (interval_mass < 0.0L && interval_mass > -1e-18L)
                interval_mass = 0.0L;
            if (interval_mass > 0.0L) {
                pieces.push_back(make_piece(previous_x, x, interval_mass));
            }
        }

        long double atom_mass = 0.0L;
        while (i < events.size() && events[i].x == x) {
            const long double delta = events[i].density_delta;
            const long double y = delta - density_compensation;
            const long double next_density = density + y;
            density_compensation = (next_density - density) - y;
            density = next_density;
            atom_mass += events[i].atom_mass;
            ++i;
        }

        if (atom_mass > 0.0L) {
            pieces.push_back(make_piece(x, x, atom_mass));
        }
        previous_x = x;
    }

    return pieces;
}

inline double evaluate_curve(const std::vector<Segment>& segments,
                             const std::vector<long double>& cumulative,
                             long double rank) noexcept {
    if (segments.empty()) return 0.0;
    if (rank <= 0.0L) return segments.front().left;
    if (rank >= 1.0L) return segments.back().right;

    auto it = std::lower_bound(cumulative.begin(), cumulative.end(), rank,
                                [](long double value, long double target) {
                                    return value < target;
                                });
    std::size_t index = static_cast<std::size_t>(it - cumulative.begin());
    if (index >= segments.size()) index = segments.size() - 1;

    const long double previous = index == 0 ? 0.0L : cumulative[index - 1];
    const long double span = cumulative[index] - previous;
    long double local = span > 0.0L ? (rank - previous) / span : 0.0L;
    local = std::max(0.0L, std::min(1.0L, local));

    const Segment& segment = segments[index];
    const long double delta = static_cast<long double>(segment.right) -
                              static_cast<long double>(segment.left);
    const long double value = std::fma(local, delta,
                                       static_cast<long double>(segment.left));
    return static_cast<double>(value);
}

inline std::vector<Segment> rebuild_curve(const std::vector<Segment>& input,
                                         const Weight& total,
                                         std::size_t capacity) {
    std::vector<Segment> result(capacity);
    if (input.empty() || capacity == 0 || total.mantissa == 0.0) return result;

    const std::vector<long double> cumulative = cumulative_masses(input, total);
    const std::size_t input_count = input.size();
    std::size_t cursor = 0;

    std::vector<double> boundary(capacity + 1);
    std::size_t boundary_index = 0;
    for (std::size_t g = 0; g <= capacity; ++g) {
        const long double rank = adaptive_grid_rank(g, capacity);
        while (boundary_index < input_count &&
               cumulative[boundary_index] < rank) {
            ++boundary_index;
        }
        std::size_t index = boundary_index;
        if (index >= input_count) index = input_count - 1;
        const long double previous =
            index == 0 ? 0.0L : cumulative[index - 1];
        const long double span = cumulative[index] - previous;
        long double local = span > 0.0L ? (rank - previous) / span : 0.0L;
        local = std::max(0.0L, std::min(1.0L, local));
        const Segment& segment = input[index];
        const long double delta =
            static_cast<long double>(segment.right) -
            static_cast<long double>(segment.left);
        boundary[g] = static_cast<double>(
            std::fma(local, delta, static_cast<long double>(segment.left)));
    }

    for (std::size_t i = 0; i < capacity; ++i) {
        const long double rank_left = adaptive_grid_rank(i, capacity);
        const long double rank_right = adaptive_grid_rank(i + 1, capacity);
        double left = boundary[i];
        double right = boundary[i + 1];
        if (!(right >= left)) right = left;

        std::size_t scan = cursor;
        while (scan < input_count && cumulative[scan] <= rank_left) ++scan;
        cursor = scan;

        long double moment = 0.0L;
        while (scan < input_count) {
            const long double segment_start =
                scan == 0 ? 0.0L : cumulative[scan - 1];
            const long double segment_end = cumulative[scan];
            const long double overlap_left =
                std::max(rank_left, segment_start);
            const long double overlap_right =
                std::min(rank_right, segment_end);

            if (overlap_right > overlap_left &&
                segment_end > segment_start) {
                const long double span = segment_end - segment_start;
                long double t0 = (overlap_left - segment_start) / span;
                long double t1 = (overlap_right - segment_start) / span;
                t0 = std::max(0.0L, std::min(1.0L, t0));
                t1 = std::max(0.0L, std::min(1.0L, t1));
                const long double segment_left =
                    static_cast<long double>(input[scan].left);
                const long double segment_right =
                    static_cast<long double>(input[scan].right);
                const long double q0 =
                    segment_left + t0 * (segment_right - segment_left);
                const long double q1 =
                    segment_left + t1 * (segment_right - segment_left);
                moment += (overlap_right - overlap_left) * (q0 + q1) * 0.5L;
            }

            if (segment_end >= rank_right) {
                cursor = scan;
                break;
            }
            ++scan;
            cursor = scan;
        }

        long double mean = moment / (rank_right - rank_left);
        if (!std::isfinite(static_cast<double>(mean))) {
            mean = (static_cast<long double>(left) +
                    static_cast<long double>(right)) * 0.5L;
        }
        if (i > 0 && mean < static_cast<long double>(result[i - 1].mean)) {
            mean = static_cast<long double>(result[i - 1].mean);
        }
        result[i] = Segment{
            left, right, weight_scale_fraction(total, rank_right - rank_left),
            static_cast<double>(mean)};
    }
    return result;
}

} // namespace detail

class TailRiskSketch {
public:
    explicit TailRiskSketch(
        std::size_t capacity = kDefaultCapacity,
        std::size_t archive_capacity = kDefaultArchiveCapacity,
        std::size_t staging_capacity = kDefaultStagingCapacity)
        : capacity_(capacity == 0 ? 1 : capacity),
          staging_limit_(staging_capacity == 0 ? capacity_ : staging_capacity),
          archive_capacity_(archive_capacity == 0 ? 64 : archive_capacity) {
        grid_.reserve(capacity_);
        raw_.reserve(staging_limit_);
        tail_archive_.reserve(archive_capacity_);
    }

    static Result<TailRiskSketch> create(std::size_t capacity = kDefaultCapacity) {
        if (capacity < 16 || capacity > (std::size_t{1} << 20)) {
            return Error(ErrorCode::InvalidArgument,
                         "capacity must be in [16, 1048576]");
        }
        return TailRiskSketch(capacity);
    }

    Status update(double value, double weight = 1.0) {
        if (!std::isfinite(value)) {
            return Status::failure(ErrorCode::NonFiniteValue,
                                   "value must be finite");
        }
        if (!std::isfinite(weight) || weight <= 0.0) {
            return Status::failure(ErrorCode::InvalidWeight,
                                   "weight must be finite and positive");
        }

        RawRecord record{value, make_weight(weight)};
        raw_.push_back(record);
        total_weight_ = weight_add(total_weight_, record.weight);
        ++sample_count_;

        if (raw_.size() >= staging_limit_) compact();
        return Status::success();
    }

    Status add(double value, double weight = 1.0) {
        return update(value, weight);
    }

    Status update_batch(const double* values, const double* weights,
                        std::size_t count) {
        if (count == 0) return Status::success();
        if (values == nullptr || weights == nullptr) {
            return Status::failure(ErrorCode::InvalidArgument,
                                   "batch pointers must be non-null");
        }
        for (std::size_t i = 0; i < count; ++i) {
            if (!std::isfinite(values[i])) {
                return Status::failure(ErrorCode::NonFiniteValue,
                                       "batch value must be finite");
            }
            if (!std::isfinite(weights[i]) || weights[i] <= 0.0) {
                return Status::failure(ErrorCode::InvalidWeight,
                                       "batch weight must be finite and positive");
            }
        }

        for (std::size_t i = 0; i < count; ++i) {
            RawRecord record{values[i], make_weight(weights[i])};
            raw_.push_back(record);
            total_weight_ = weight_add(total_weight_, record.weight);
            ++sample_count_;
            if (raw_.size() >= staging_limit_) compact();
        }
        return Status::success();
    }

    Status update_batch(const std::vector<double>& values,
                        const std::vector<double>& weights) {
        if (values.size() != weights.size()) {
            return Status::failure(ErrorCode::InvalidArgument,
                                   "value and weight vector sizes differ");
        }
        return update_batch(values.data(), weights.data(), values.size());
    }

    Status update_batch(const std::vector<WeightedSample>& samples) {
        if (samples.empty()) return Status::success();
        std::vector<double> values;
        std::vector<double> weights;
        values.reserve(samples.size());
        weights.reserve(samples.size());
        for (const WeightedSample& sample : samples) {
            values.push_back(sample.value);
            weights.push_back(sample.weight);
        }
        return update_batch(values, weights);
    }

    Status flush() {
        if (raw_.empty()) return Status::success();
        compact();
        return Status::success();
    }

    Status merge(const TailRiskSketch& other) {
        if (this == &other) {
            TailRiskSketch copy = other;
            return merge(copy);
        }

        if (!raw_.empty()) compact();

        const std::size_t merged_capacity =
            std::max(capacity_, other.capacity_);
        archive_capacity_ =
            std::max(archive_capacity_, other.archive_capacity_);
        staging_limit_ = std::max(staging_limit_, other.staging_limit_);

        std::vector<Segment> grid_centroids;
        grid_centroids.reserve(grid_.size() + other.grid_.size());
        for (const Segment& segment : grid_) {
            grid_centroids.push_back(Segment{
                segment.mean, segment.mean, segment.mass, segment.mean});
        }
        for (const Segment& segment : other.grid_) {
            grid_centroids.push_back(Segment{
                segment.mean, segment.mean, segment.mass, segment.mean});
        }

        const Weight merged_total = weight_add(total_weight_, other.total_weight_);
        std::vector<RawRecord> candidates;
        candidates.reserve(tail_archive_.size() +
                           other.tail_archive_.size() + other.raw_.size());
        candidates.insert(candidates.end(), tail_archive_.begin(),
                          tail_archive_.end());
        candidates.insert(candidates.end(), other.tail_archive_.begin(),
                          other.tail_archive_.end());
        candidates.insert(candidates.end(), other.raw_.begin(),
                          other.raw_.end());

        const Weight base_ordinary_total =
            weight_add(ordinary_weight_, other.ordinary_weight_);
        rebuild_layers(std::move(grid_centroids), std::move(candidates),
                       merged_capacity, base_ordinary_total);
        raw_.clear();
        total_weight_ = merged_total;
        sample_count_ += other.sample_count_;
        return Status::success();
    }

    Result<double> quantile(double confidence) const {
        Result<TailRiskEstimate> estimate = tail_risk(confidence);
        if (!estimate.ok()) return estimate.error();
        return estimate.value().quantile;
    }

    Result<double> conditional_tail_expectation(double confidence) const {
        Result<TailRiskEstimate> estimate = tail_risk(confidence);
        if (!estimate.ok()) return estimate.error();
        return estimate.value().conditional_tail_expectation;
    }

    Result<TailRiskEstimate> tail_risk(double confidence) const {
        if (!std::isfinite(confidence) || confidence <= 0.0 || confidence >= 1.0) {
            return Error(ErrorCode::InvalidConfidence,
                         "confidence must be finite and lie in (0, 1)");
        }
        if (sample_count_ == 0 ||
            (grid_.empty() && raw_.empty() && tail_archive_.empty())) {
            return Error(ErrorCode::EmptyState, "sketch contains no samples");
        }

        if (!raw_.empty()) {
            TailRiskSketch snapshot = *this;
            const Status flush_status = snapshot.flush();
            if (!flush_status.ok()) return Error(flush_status.error());
            return snapshot.evaluate_combined(confidence);
        }
        return evaluate_combined(confidence);
    }

    Result<TailRiskEstimate> evaluate_combined(double confidence) const {
        TailRiskEstimate archive_estimate;
        if (try_archive_estimate(confidence, archive_estimate)) {
            return archive_estimate;
        }

        const std::vector<Segment> curve = build_combined_curve();
        const std::vector<long double> cumulative =
            detail::cumulative_masses(curve, total_weight_);
        const long double p = static_cast<long double>(confidence);
        const double quantile_value =
            detail::evaluate_curve(curve, cumulative, p);
        const double cte_value =
            compute_cte(curve, cumulative, p, quantile_value);

        TailRiskEstimate estimate;
        estimate.confidence = confidence;
        estimate.quantile = quantile_value;
        estimate.conditional_tail_expectation = cte_value;
        estimate.tail_probability = 1.0 - confidence;
        estimate.sample_count = sample_count_;
        estimate.segment_count = grid_.size() + tail_archive_.size();
        if (!(estimate.conditional_tail_expectation >= estimate.quantile)) {
            estimate.conditional_tail_expectation = estimate.quantile;
        }
        return estimate;
    }

    void clear() {
        capacity_ = kDefaultCapacity;
        staging_limit_ = kDefaultStagingCapacity;
        archive_capacity_ = kDefaultArchiveCapacity;
        grid_.clear();
        grid_.reserve(capacity_);
        raw_.clear();
        raw_.reserve(staging_limit_);
        tail_archive_.clear();
        tail_archive_.reserve(archive_capacity_);
        sort_temporary_.clear();
        total_weight_ = Weight{};
        ordinary_weight_ = Weight{};
        sample_count_ = 0;
    }

    Status apply_affine(double scale, double shift) {
        if (!std::isfinite(scale) || !std::isfinite(shift) || scale <= 0.0) {
            return Status::failure(ErrorCode::InvalidArgument,
                                   "scale must be finite and positive");
        }
        for (Segment& segment : grid_) {
            segment.left = std::fma(scale, segment.left, shift);
            segment.right = std::fma(scale, segment.right, shift);
            segment.mean = std::fma(scale, segment.mean, shift);
        }
        for (RawRecord& record : raw_) {
            record.x = std::fma(scale, record.x, shift);
        }
        for (RawRecord& record : tail_archive_) {
            record.x = std::fma(scale, record.x, shift);
        }
        return Status::success();
    }

    std::vector<std::uint8_t> serialize() const {
        std::vector<std::uint8_t> bytes;
        bytes.reserve(96 + grid_.size() * 40 + raw_.size() * 24 +
                      tail_archive_.size() * 24);
        bytes.push_back('T');
        bytes.push_back('R');
        bytes.push_back('S');
        bytes.push_back('K');
        detail::append_u16(bytes, kFormatVersion);
        detail::append_u16(bytes, 0);
        detail::append_u32(bytes, static_cast<std::uint32_t>(capacity_));
        detail::append_u32(bytes, static_cast<std::uint32_t>(staging_limit_));
        detail::append_u32(bytes,
                           static_cast<std::uint32_t>(archive_capacity_));
        detail::append_u64(bytes, sample_count_);
        detail::append_weight(bytes, total_weight_);
        detail::append_u32(bytes, static_cast<std::uint32_t>(grid_.size()));
        for (const Segment& segment : grid_) {
            detail::append_f64(bytes, segment.left);
            detail::append_f64(bytes, segment.right);
            detail::append_weight(bytes, segment.mass);
            detail::append_f64(bytes, segment.mean);
        }
        detail::append_u32(bytes, static_cast<std::uint32_t>(raw_.size()));
        for (const RawRecord& record : raw_) {
            detail::append_f64(bytes, record.x);
            detail::append_weight(bytes, record.weight);
        }
        detail::append_u32(bytes,
                           static_cast<std::uint32_t>(tail_archive_.size()));
        for (const RawRecord& record : tail_archive_) {
            detail::append_f64(bytes, record.x);
            detail::append_weight(bytes, record.weight);
        }
        const std::uint32_t checksum =
            detail::fnv1a32(bytes.data(), bytes.size());
        detail::append_u32(bytes, checksum);
        return bytes;
    }

    static Result<TailRiskSketch> deserialize(const std::uint8_t* data,
                                              std::size_t size) {
        if (data == nullptr || size < 8) {
            return Error(ErrorCode::InvalidSerialization, "null or truncated blob");
        }
        if (size < 4 + 4) {
            return Error(ErrorCode::InvalidSerialization, "blob is too short");
        }
        const std::uint32_t expected_checksum =
            static_cast<std::uint32_t>(data[size - 4]) |
            (static_cast<std::uint32_t>(data[size - 3]) << 8) |
            (static_cast<std::uint32_t>(data[size - 2]) << 16) |
            (static_cast<std::uint32_t>(data[size - 1]) << 24);
        const std::uint32_t actual_checksum =
            detail::fnv1a32(data, size - 4);
        if (expected_checksum != actual_checksum) {
            return Error(ErrorCode::InvalidSerialization, "checksum mismatch");
        }

        detail::ByteReader reader(data, size - 4);
        if (reader.read_u32() != 0x4b535254u) {
            return Error(ErrorCode::InvalidSerialization, "bad magic");
        }
        const std::uint16_t version = reader.read_u16();
        const std::uint16_t flags = reader.read_u16();
        const std::uint32_t capacity = reader.read_u32();
        const std::uint32_t staging = reader.read_u32();
        const std::uint32_t archive_capacity = reader.read_u32();
        const std::uint64_t count = reader.read_u64();
        const Weight total = reader.read_weight();
        const std::uint32_t grid_count = reader.read_u32();

        if (!reader.ok() || version != kFormatVersion || flags != 0 ||
            capacity < 16 || capacity > (std::size_t{1} << 20) ||
            staging < 16 || staging > (std::size_t{1} << 20) ||
            archive_capacity < 16 ||
            archive_capacity > (std::size_t{1} << 20) ||
            grid_count > capacity) {
            return Error(ErrorCode::InvalidSerialization, "invalid header");
        }
        TailRiskSketch sketch(static_cast<std::size_t>(capacity));
        sketch.staging_limit_ = staging;
        sketch.archive_capacity_ = archive_capacity;
        sketch.sample_count_ = count;
        sketch.total_weight_ = total;
        sketch.grid_.clear();
        sketch.grid_.reserve(grid_count);
        for (std::uint32_t i = 0; i < grid_count; ++i) {
            Segment segment;
            segment.left = reader.read_f64();
            segment.right = reader.read_f64();
            segment.mass = reader.read_weight();
            segment.mean = reader.read_f64();
            if (!reader.ok() || !std::isfinite(segment.left) ||
                !std::isfinite(segment.right) || segment.left > segment.right ||
                !std::isfinite(segment.mean) ||
                !std::isfinite(segment.mass.mantissa) ||
                segment.mass.mantissa <= 0.0) {
                return Error(ErrorCode::InvalidSerialization, "invalid segment");
            }
            sketch.grid_.push_back(segment);
        }
        for (const Segment& segment : sketch.grid_) {
            sketch.ordinary_weight_ =
                weight_add(sketch.ordinary_weight_, segment.mass);
        }
        const std::uint32_t raw_count = reader.read_u32();
        if (!reader.ok() || raw_count > staging) {
            return Error(ErrorCode::InvalidSerialization, "invalid raw count");
        }
        sketch.raw_.reserve(raw_count);
        for (std::uint32_t i = 0; i < raw_count; ++i) {
            RawRecord record;
            record.x = reader.read_f64();
            record.weight = reader.read_weight();
            if (!reader.ok() || !std::isfinite(record.x) ||
                !std::isfinite(record.weight.mantissa) ||
                record.weight.mantissa <= 0.0) {
                return Error(ErrorCode::InvalidSerialization, "invalid record");
            }
            sketch.raw_.push_back(record);
        }
        const std::uint32_t archive_count = reader.read_u32();
        if (!reader.ok() || archive_count > archive_capacity) {
            return Error(ErrorCode::InvalidSerialization, "invalid archive count");
        }
        sketch.tail_archive_.reserve(archive_count);
        for (std::uint32_t i = 0; i < archive_count; ++i) {
            RawRecord record;
            record.x = reader.read_f64();
            record.weight = reader.read_weight();
            if (!reader.ok() || !std::isfinite(record.x) ||
                !std::isfinite(record.weight.mantissa) ||
                record.weight.mantissa <= 0.0) {
                return Error(ErrorCode::InvalidSerialization, "invalid archive record");
            }
            sketch.tail_archive_.push_back(record);
        }
        if (!reader.ok() || reader.position() != size - 4) {
            return Error(ErrorCode::InvalidSerialization, "trailing or truncated data");
        }
        if (count == 0 &&
            (grid_count != 0 || raw_count != 0 || archive_count != 0)) {
            return Error(ErrorCode::InvalidSerialization, "empty state has records");
        }
        return sketch;
    }

    static Result<TailRiskSketch> deserialize(const std::vector<std::uint8_t>& bytes) {
        return deserialize(bytes.data(), bytes.size());
    }

    std::size_t capacity() const noexcept { return capacity_; }
    std::uint64_t sample_count() const noexcept { return sample_count_; }
    std::size_t segment_count() const noexcept { return grid_.size(); }
    std::size_t buffered_count() const noexcept { return raw_.size(); }
    std::size_t archive_count() const noexcept { return tail_archive_.size(); }
    const std::vector<Segment>& segments() const noexcept { return grid_; }
    const std::vector<RawRecord>& extreme_archive() const noexcept {
        return tail_archive_;
    }
    double total_weight() const {
        return static_cast<double>(weight_as_long_double(total_weight_));
    }
    std::size_t resident_bytes() const noexcept {
        return sizeof(*this) +
               grid_.capacity() * sizeof(Segment) +
               raw_.capacity() * sizeof(RawRecord) +
               sort_temporary_.capacity() * sizeof(RawRecord) +
               tail_archive_.capacity() * sizeof(RawRecord);
    }

private:
    std::vector<Segment> build_combined_curve() const {
        std::vector<Segment> curve;
        curve.reserve(grid_.size() + tail_archive_.size());
        curve.insert(curve.end(), grid_.begin(), grid_.end());
        for (const RawRecord& record : tail_archive_) {
            curve.push_back(Segment{
                record.x, record.x, record.weight, record.x});
        }
        return curve;
    }

    void rebuild_layers(std::vector<Segment> grid_centroids,
                        std::vector<RawRecord> candidates,
                        std::size_t new_capacity,
                        Weight base_ordinary_total) {
        radix_sort_raw_records(candidates, sort_temporary_);

        const std::size_t archive_keep =
            std::min(archive_capacity_, candidates.size());
        tail_archive_.assign(candidates.end() - archive_keep,
                            candidates.end());

        std::vector<Segment> ordinary = std::move(grid_centroids);
        ordinary.reserve(ordinary.size() +
                         (candidates.size() - archive_keep));
        Weight ordinary_total = base_ordinary_total;
        for (std::size_t i = 0; i < candidates.size() - archive_keep; ++i) {
            const RawRecord& record = candidates[i];
            ordinary.push_back(Segment{
                record.x, record.x, record.weight, record.x});
            ordinary_total = weight_add(ordinary_total, record.weight);
        }
        std::sort(ordinary.begin(), ordinary.end(), atom_segment_less);
        ordinary_weight_ = ordinary_total;

        capacity_ = new_capacity;
        if (ordinary_total.mantissa == 0.0) {
            grid_.clear();
        } else {
            grid_ = detail::rebuild_curve(ordinary, ordinary_total, capacity_);
        }
    }

    void compact() {
        radix_sort_raw_records(raw_, sort_temporary_);

        std::vector<RawRecord> selected_descending;
        selected_descending.reserve(archive_capacity_);
        std::size_t archive_index = tail_archive_.size();
        std::size_t raw_index = raw_.size();

        while (selected_descending.size() < archive_capacity_ &&
               (archive_index > 0 || raw_index > 0)) {
            bool take_archive;
            if (archive_index == 0) {
                take_archive = false;
            } else if (raw_index == 0) {
                take_archive = true;
            } else if (tail_archive_[archive_index - 1].x !=
                       raw_[raw_index - 1].x) {
                take_archive =
                    tail_archive_[archive_index - 1].x >
                    raw_[raw_index - 1].x;
            } else {
                take_archive =
                    tail_archive_[archive_index - 1].weight.exponent >=
                    raw_[raw_index - 1].weight.exponent;
            }

            if (take_archive) {
                selected_descending.push_back(
                    tail_archive_[--archive_index]);
            } else {
                selected_descending.push_back(raw_[--raw_index]);
            }
        }

        std::vector<RawRecord> displaced = merge_raw_prefixes(
            tail_archive_, archive_index, raw_, raw_index);

        Weight prefix_total{};
        for (std::size_t i = 0; i < archive_index; ++i) {
            prefix_total = weight_add(prefix_total, tail_archive_[i].weight);
        }
        for (std::size_t i = 0; i < raw_index; ++i) {
            prefix_total = weight_add(prefix_total, raw_[i].weight);
        }
        const Weight ordinary_total =
            weight_add(ordinary_weight_, prefix_total);
        ordinary_weight_ = ordinary_total;

        std::reverse(selected_descending.begin(),
                     selected_descending.end());
        tail_archive_ = std::move(selected_descending);

        const std::vector<Segment> atoms =
            merge_centroid_atoms(grid_, displaced);
        grid_ = detail::rebuild_curve(atoms, ordinary_total, capacity_);
        raw_.clear();
    }

    bool try_archive_estimate(double confidence,
                              TailRiskEstimate& estimate) const {
        if (tail_archive_.empty() || total_weight_.mantissa == 0.0) {
            return false;
        }

        const long double p = static_cast<long double>(confidence);
        const Weight target = weight_scale_fraction(total_weight_, p);
        if (compare_weight(target, ordinary_weight_) <= 0) {
            return false;
        }

        Weight cumulative = ordinary_weight_;
        std::size_t crossing = tail_archive_.size() - 1;
        bool found = false;
        for (std::size_t i = 0; i < tail_archive_.size(); ++i) {
            cumulative = weight_add(cumulative, tail_archive_[i].weight);
            if (compare_weight(cumulative, target) >= 0) {
                crossing = i;
                found = true;
                break;
            }
        }
        if (!found) crossing = tail_archive_.size() - 1;

        const double quantile_value = tail_archive_[crossing].x;
        Weight tail_weight{};
        for (std::size_t i = crossing; i < tail_archive_.size(); ++i) {
            tail_weight = weight_add(tail_weight, tail_archive_[i].weight);
        }

        long double denominator = 0.0L;
        long double excess_sum = 0.0L;
        for (std::size_t i = crossing; i < tail_archive_.size(); ++i) {
            const long double mass_ratio =
                weight_ratio(tail_archive_[i].weight, tail_weight);
            const long double deviation =
                static_cast<long double>(tail_archive_[i].x) -
                static_cast<long double>(quantile_value);
            denominator += mass_ratio;
            excess_sum += mass_ratio * std::max(0.0L, deviation);
        }

        long double cte_value =
            static_cast<long double>(quantile_value) +
            excess_sum / std::max(denominator, 1.0e-30L);
        if (!std::isfinite(static_cast<double>(cte_value)) ||
            cte_value < static_cast<long double>(quantile_value)) {
            cte_value = static_cast<long double>(quantile_value);
        }

        estimate.confidence = confidence;
        estimate.quantile = quantile_value;
        estimate.conditional_tail_expectation =
            static_cast<double>(cte_value);
        estimate.tail_probability = 1.0 - confidence;
        estimate.sample_count = sample_count_;
        estimate.segment_count = grid_.size() + tail_archive_.size();
        return true;
    }

    static double compute_cte(const std::vector<Segment>& curve,
                              const std::vector<long double>& cumulative,
                              long double p,
                              double quantile) noexcept {
        if (curve.empty()) return quantile;

        std::size_t k = 0;
        while (k + 1 < curve.size() && cumulative[k] < p) ++k;
        const long double previous = k == 0 ? 0.0L : cumulative[k - 1];
        const long double span = cumulative[k] - previous;
        long double local = span > 0.0L ? (p - previous) / span : 0.0L;
        local = std::max(0.0L, std::min(1.0L, local));

        const long double q = static_cast<long double>(quantile);
        const long double current_mass = cumulative[k] - previous;
        const long double partial_mass = current_mass * (1.0L - local);
        const long double partial_deviation =
            std::max(0.0L, static_cast<long double>(curve[k].right) - q) * 0.5L;

        long double mass_sum = partial_mass;
        long double deviation_sum = partial_mass * partial_deviation;

        for (std::size_t j = k + 1; j < curve.size(); ++j) {
            const long double mass = cumulative[j] - cumulative[j - 1];
            long double segment_mean =
                static_cast<long double>(curve[j].mean);
            if (!std::isfinite(curve[j].mean)) {
                segment_mean =
                    (static_cast<long double>(curve[j].left) +
                     static_cast<long double>(curve[j].right)) * 0.5L;
            }
            const long double mean_deviation =
                std::max(0.0L, segment_mean - q);
            mass_sum += mass;
            deviation_sum += mass * mean_deviation;
        }

        if (!(mass_sum > 0.0L)) return quantile;
        const long double excess = deviation_sum / mass_sum;
        const long double cte = q + excess;
        return static_cast<double>(std::isfinite(cte) ? cte : q);
    }

    std::size_t capacity_;
    std::size_t staging_limit_;
    std::size_t archive_capacity_;
    std::vector<Segment> grid_;
    std::vector<RawRecord> raw_;
    std::vector<RawRecord> sort_temporary_;
    std::vector<RawRecord> tail_archive_;
    Weight total_weight_{};
    Weight ordinary_weight_{};
    std::uint64_t sample_count_ = 0;
};

} // namespace tail_risk

#endif
