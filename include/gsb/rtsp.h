#ifndef GSB_RTSP_H
#define GSB_RTSP_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <string>
#include <vector>

#include "gsb/common.h"

namespace gsb {

struct RtspLimits {
    std::size_t max_header_block_bytes = 64U * 1024U;
    std::size_t max_header_line_bytes = 8U * 1024U;
    std::size_t max_content_length = 16U * 1024U * 1024U;
    std::uint16_t max_interleaved_payload = 1500U;
};

struct RtspSecurityPolicy {
    bool reject_duplicate_content_length = true;
    bool reject_duplicate_protected_headers = true;
    bool reject_protected_header_in_wrong_method = true;
    bool reject_path_traversal = true;
    bool require_registered_channels = true;
    bool auto_register_setup_transport = true;
};

struct RtspHeader {
    std::string name;
    std::string value;
    std::size_t line_number = 0;
};

struct RtspTextMessage {
    bool is_request = true;
    std::string method;
    std::string target;
    std::string version;
    std::uint16_t status_code = 0;
    std::string reason;
    std::vector<RtspHeader> headers;
    std::vector<std::uint8_t> body;
    bool has_content_length = false;
    std::uint64_t content_length = 0;
    std::size_t consumed = 0;

    const RtspHeader* find_header(std::string_view name) const;
};

struct RtspInterleavedFrame {
    std::uint8_t channel = 0;
    std::uint16_t length = 0;
    std::vector<std::uint8_t> payload;
    std::size_t consumed = 0;
};

class RtspChannelRegistry {
public:
    void register_channel(std::uint8_t channel) noexcept;
    bool register_range(std::uint16_t first, std::uint16_t last) noexcept;
    bool is_registered(std::uint8_t channel) const noexcept;
    void clear() noexcept;

private:
    std::array<bool, 256> registered_{};
};

bool rtsp_target_has_path_traversal(std::string_view target) noexcept;

Status parse_rtsp_text_message(const std::uint8_t* data,
                                std::size_t size,
                                RtspTextMessage& message,
                                const RtspLimits& limits = {},
                                const RtspSecurityPolicy& policy = {});

Status parse_rtsp_interleaved_frame(const std::uint8_t* data,
                                    std::size_t size,
                                    RtspInterleavedFrame& frame,
                                    const RtspLimits& limits = {},
                                    const RtspChannelRegistry* registry = nullptr);

Status register_channels_from_message(const RtspTextMessage& message,
                                      RtspChannelRegistry& registry);

enum class RtspEventType { TextMessage, InterleavedFrame };

struct RtspEvent {
    RtspEventType type = RtspEventType::TextMessage;
    RtspTextMessage text;
    RtspInterleavedFrame frame;
};

class RtspStreamDemuxer {
public:
    RtspStreamDemuxer(RtspLimits limits = {}, RtspSecurityPolicy policy = {});

    Status feed(const std::uint8_t* data, std::size_t size);
    Status finish();
    void reset();

    const std::vector<RtspEvent>& events() const noexcept;
    std::vector<RtspEvent> take_events();
    const RtspChannelRegistry& channels() const noexcept;
    RtspChannelRegistry& channels() noexcept;

private:
    Status process_buffer();
    Status handle_text_message();
    Status handle_interleaved_frame();

    RtspLimits limits_;
    RtspSecurityPolicy policy_;
    RtspChannelRegistry registry_;
    std::vector<std::uint8_t> buffer_;
    std::vector<RtspEvent> events_;
    bool fatal_ = false;
};

}  // namespace gsb

#endif
