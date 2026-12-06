// SPDX-License-Identifier: MIT

#include "virtio_iommu/wire.hpp"

#include <cstring>

namespace virtio_iommu {

std::uint8_t wire_read_u8(const std::uint8_t* data) noexcept {
    return data[0];
}

std::uint32_t wire_read_le32(const std::uint8_t* data) noexcept {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8) |
           (static_cast<std::uint32_t>(data[2]) << 16) |
           (static_cast<std::uint32_t>(data[3]) << 24);
}

std::uint64_t wire_read_le64(const std::uint8_t* data) noexcept {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(data[i]) << (8 * i);
    }
    return value;
}

void wire_write_le32(std::uint8_t* data, std::uint32_t value) noexcept {
    data[0] = static_cast<std::uint8_t>(value & 0xFFu);
    data[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    data[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    data[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
}

void wire_write_le64(std::uint8_t* data, std::uint64_t value) noexcept {
    for (int i = 0; i < 8; ++i) {
        data[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFULL);
    }
}

namespace {

std::vector<std::uint8_t> zero_buffer(std::size_t size) {
    return std::vector<std::uint8_t>(size, 0);
}

}  // namespace

std::vector<std::uint8_t> encode_attach(std::uint32_t endpoint,
                                       std::uint32_t domain,
                                       std::uint32_t flags) {
    std::vector<std::uint8_t> buffer = zero_buffer(kWireAttachSize);
    buffer[0] = kRequestAttach;
    wire_write_le32(buffer.data() + 4, flags);
    wire_write_le32(buffer.data() + 8, endpoint);
    wire_write_le32(buffer.data() + 12, domain);
    return buffer;
}

std::vector<std::uint8_t> encode_detach(std::uint32_t endpoint,
                                        std::uint32_t domain) {
    std::vector<std::uint8_t> buffer = zero_buffer(kWireDetachSize);
    buffer[0] = kRequestDetach;
    wire_write_le32(buffer.data() + 4, endpoint);
    wire_write_le32(buffer.data() + 8, domain);
    return buffer;
}

std::vector<std::uint8_t> encode_map(std::uint32_t domain,
                                    std::uint64_t virt_start,
                                    std::uint64_t virt_end,
                                    std::uint64_t phys_start,
                                    std::uint32_t flags) {
    std::vector<std::uint8_t> buffer = zero_buffer(kWireMapSize);
    buffer[0] = kRequestMap;
    wire_write_le32(buffer.data() + 4, domain);
    wire_write_le64(buffer.data() + 8, virt_start);
    wire_write_le64(buffer.data() + 16, virt_end);
    wire_write_le64(buffer.data() + 24, phys_start);
    wire_write_le32(buffer.data() + 32, flags);
    return buffer;
}

std::vector<std::uint8_t> encode_unmap(std::uint32_t domain,
                                       std::uint64_t virt_start,
                                       std::uint64_t virt_end) {
    std::vector<std::uint8_t> buffer = zero_buffer(kWireUnmapSize);
    buffer[0] = kRequestUnmap;
    wire_write_le32(buffer.data() + 4, domain);
    wire_write_le64(buffer.data() + 8, virt_start);
    wire_write_le64(buffer.data() + 16, virt_end);
    return buffer;
}

std::vector<std::uint8_t> encode_sync() {
    std::vector<std::uint8_t> buffer = zero_buffer(kWireSyncSize);
    buffer[0] = kRequestSync;
    return buffer;
}

std::vector<std::uint8_t> encode_response(Status status) {
    std::vector<std::uint8_t> response(kWireResponseSize, 0);
    response[3] = status_code(status);
    return response;
}

Status dispatch_wire(IommuController& controller,
                    const std::uint8_t* request,
                    std::size_t length) {
    if (request == nullptr || length < 1) {
        return Status::Invalid;
    }

    const std::uint8_t type = wire_read_u8(request);

    switch (type) {
        case kRequestAttach: {
            if (length < kWireAttachSize) {
                return Status::Invalid;
            }
            const std::uint32_t flags = wire_read_le32(request + 4);
            const std::uint32_t endpoint = wire_read_le32(request + 8);
            const std::uint32_t domain = wire_read_le32(request + 12);
            return controller.attach(endpoint, domain, flags);
        }
        case kRequestDetach: {
            if (length < kWireDetachSize) {
                return Status::Invalid;
            }
            const std::uint32_t endpoint = wire_read_le32(request + 4);
            const std::uint32_t domain = wire_read_le32(request + 8);
            return controller.detach(endpoint, domain);
        }
        case kRequestMap: {
            if (length < kWireMapSize) {
                return Status::Invalid;
            }
            const std::uint32_t domain = wire_read_le32(request + 4);
            const std::uint64_t virt_start = wire_read_le64(request + 8);
            const std::uint64_t virt_end = wire_read_le64(request + 16);
            const std::uint64_t phys_start = wire_read_le64(request + 24);
            const std::uint32_t flags = wire_read_le32(request + 32);
            return controller.map(domain, virt_start, virt_end, phys_start, flags);
        }
        case kRequestUnmap: {
            if (length < kWireUnmapSize) {
                return Status::Invalid;
            }
            const std::uint32_t domain = wire_read_le32(request + 4);
            const std::uint64_t virt_start = wire_read_le64(request + 8);
            const std::uint64_t virt_end = wire_read_le64(request + 16);
            return controller.unmap(domain, virt_start, virt_end);
        }
        case kRequestSync: {
            if (length < kWireSyncSize) {
                return Status::Invalid;
            }
            // The translation kernel is immediately coherent; SYNC has no
            // state to flush and always succeeds.
            return Status::Ok;
        }
        default:
            return Status::Invalid;
    }
}

Status dispatch_wire(IommuController& controller,
                    const std::vector<std::uint8_t>& request) {
    return dispatch_wire(controller, request.data(), request.size());
}

}  // namespace virtio_iommu
