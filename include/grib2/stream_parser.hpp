#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace grib2 {

inline constexpr std::uint64_t kInvalidOffset = std::numeric_limits<std::uint64_t>::max();
inline constexpr std::uint32_t kNoGroup = std::numeric_limits<std::uint32_t>::max();

enum class ErrorCode : std::uint32_t {
    None = 0,
    InvalidMagic,
    UnsupportedEdition,
    InvalidDeclaredLength,
    LengthTerminatorMismatch,
    InvalidSectionLength,
    InvalidSectionNumber,
    InvalidSectionOrder,
    InvalidBitmapIndicator,
    MissingPreviousBitmap,
    BitmapLengthMismatch,
    InvalidGridDefinition,
    InvalidProductDefinition,
    InvalidDataRepresentation,
    UnsupportedDataTemplate,
    InvalidBitWidth,
    InvalidValueCount,
    TruncatedStream,
    TruncatedPayload,
    AllocationFailure
};

const char* error_code_name(ErrorCode code) noexcept;

struct GribError {
    ErrorCode code = ErrorCode::None;
    std::uint64_t offset = 0;
    std::uint64_t related_offset = kInvalidOffset;
    std::string message;

    explicit operator bool() const noexcept { return code != ErrorCode::None; }
};

struct MessageBeginInfo {
    std::uint32_t message_index = 0;
    std::uint64_t stream_offset = 0;
    std::uint64_t declared_length = 0;
    std::uint8_t discipline = 0;
    std::uint8_t edition = 0;
};

struct MessageEndInfo {
    std::uint32_t message_index = 0;
    std::uint64_t start_offset = 0;
    std::uint64_t end_offset = 0;
    std::uint64_t declared_length = 0;
};

struct SectionInfo {
    std::uint8_t number = 0;
    std::uint32_t group_index = kNoGroup;
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    std::uint64_t payload_offset = 0;
    std::uint64_t payload_length = 0;
};

struct IdentificationInfo {
    std::uint16_t center = 0;
    std::uint16_t subcenter = 0;
    std::uint8_t master_table_version = 0;
    std::uint8_t local_table_version = 0;
    std::uint8_t significance_of_reference_time = 0;
    std::uint16_t year = 0;
    std::uint8_t month = 0;
    std::uint8_t day = 0;
    std::uint8_t hour = 0;
    std::uint8_t minute = 0;
    std::uint8_t second = 0;
    std::uint8_t production_status = 0;
    std::uint8_t data_type = 0;
    std::vector<std::uint8_t> raw_template;
};

struct GridDefinitionInfo {
    std::uint16_t template_number = 0;
    std::uint8_t source = 0;
    std::uint32_t number_of_points = 0;
    std::uint8_t optional_list_octets = 0;
    std::uint8_t optional_list_interpretation = 0;

    bool template_3_0 = false;
    std::uint8_t earth_shape = 0;
    std::uint8_t radius_scale_factor = 0;
    std::uint32_t radius_scaled_value = 0;
    std::uint8_t major_axis_scale_factor = 0;
    std::uint32_t major_axis_scaled_value = 0;
    std::uint8_t minor_axis_scale_factor = 0;
    std::uint32_t minor_axis_scaled_value = 0;
    std::uint32_t ni = 0;
    std::uint32_t nj = 0;
    std::uint32_t basic_angle = 0;
    std::uint32_t subdivisions = 0;
    std::int32_t latitude_first = 0;
    std::int32_t longitude_first = 0;
    std::uint8_t resolution_flags = 0;
    std::int32_t latitude_last = 0;
    std::int32_t longitude_last = 0;
    std::int32_t grid_increment_i = 0;
    std::int32_t grid_increment_j = 0;
    std::uint8_t scanning_mode = 0;

    std::vector<std::uint8_t> template_bytes;
};

struct ProductDefinitionInfo {
    std::uint16_t template_number = 0;
    std::uint16_t coordinate_value_count = 0;

    bool template_4_0 = false;
    std::uint8_t parameter_category = 0;
    std::uint8_t parameter_number = 0;
    std::uint8_t generating_process_type = 0;
    std::uint8_t background_process_identifier = 0;
    std::uint8_t forecast_process_identifier = 0;
    std::uint16_t observation_cutoff_hours = 0;
    std::uint8_t observation_cutoff_minutes = 0;
    std::uint8_t time_range_unit = 0;
    std::uint32_t forecast_time = 0;
    std::uint8_t first_surface_type = 0;
    std::int8_t first_surface_scale = 0;
    std::int32_t first_surface_value = 0;
    std::uint8_t second_surface_type = 0;
    std::int8_t second_surface_scale = 0;
    std::int32_t second_surface_value = 0;

    std::vector<std::uint8_t> template_bytes;
};

struct DataRepresentationInfo {
    std::uint16_t template_number = 0;
    std::uint32_t number_of_values = 0;

    bool simple_packing_5_0 = false;
    float reference_value = 0.0F;
    std::int16_t binary_scale_factor = 0;
    std::int16_t decimal_scale_factor = 0;
    std::uint8_t bits_per_value = 0;
    std::uint8_t original_field_type = 0;

    std::vector<std::uint8_t> template_bytes;
};

enum class BitmapKind : std::uint8_t {
    Embedded = 0,
    ReusedPrevious = 254,
    Absent = 255
};

struct BitmapInfo {
    BitmapKind kind = BitmapKind::Absent;
    std::uint8_t indicator = 255;
    std::uint64_t section_offset = 0;
    std::uint64_t section_length = 0;
    std::uint32_t grid_point_count = 0;
    std::uint32_t bitmap_byte_length = 0;
    std::uint32_t valid_point_count = 0;
    bool bitmap_active = false;
};

struct GridValueBatch {
    std::vector<std::uint32_t> grid_indices;
    std::vector<float> values;
    std::uint32_t first_grid_index = 0;
    bool contiguous_indices = true;

    std::uint32_t grid_index(std::size_t index) const noexcept {
        if (contiguous_indices) {
            return first_grid_index + static_cast<std::uint32_t>(index);
        }
        return grid_indices[index];
    }
};

class EventObserver {
public:
    virtual ~EventObserver() = default;

    virtual void on_message_begin(const MessageBeginInfo& info) { (void)info; }
    virtual void on_message_end(const MessageEndInfo& info) { (void)info; }
    virtual void on_section_header(const SectionInfo& section) { (void)section; }
    virtual void on_identification(const IdentificationInfo& identification,
                                    const SectionInfo& section) {
        (void)identification;
        (void)section;
    }
    virtual void on_grid_definition(const GridDefinitionInfo& grid,
                                    const SectionInfo& section) {
        (void)grid;
        (void)section;
    }
    virtual void on_grid_reused(const GridDefinitionInfo& grid,
                                const SectionInfo& section) {
        (void)grid;
        (void)section;
    }
    virtual void on_product_definition(const ProductDefinitionInfo& product,
                                       const SectionInfo& section) {
        (void)product;
        (void)section;
    }
    virtual void on_data_representation(const DataRepresentationInfo& representation,
                                        const SectionInfo& section) {
        (void)representation;
        (void)section;
    }
    virtual void on_bitmap(const BitmapInfo& bitmap, const SectionInfo& section) {
        (void)bitmap;
        (void)section;
    }
    virtual void on_grid_values(const GridValueBatch& batch) { (void)batch; }
};

class Grib2StreamParser {
public:
    explicit Grib2StreamParser(EventObserver* observer = nullptr);
    ~Grib2StreamParser();

    Grib2StreamParser(const Grib2StreamParser&) = delete;
    Grib2StreamParser& operator=(const Grib2StreamParser&) = delete;

    void set_observer(EventObserver* observer) noexcept;
    GribError feed(const std::uint8_t* data, std::size_t size);
    GribError feed(std::span<const std::uint8_t> data);
    GribError finish();

    bool failed() const noexcept;
    const GribError& error() const noexcept;
    std::uint64_t bytes_ingested() const noexcept;
    std::uint64_t messages_completed() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

GribError parse_entire_buffer(std::span<const std::uint8_t> data, EventObserver& observer);

}  // namespace grib2
