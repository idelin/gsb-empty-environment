// SPDX-License-Identifier: MIT
//
// Little-endian wire codec for the virtio-iommu control queue.
//
// The encoders build the exact request layouts defined by the
// virtio-iommu specification (packed on the wire; this implementation
// performs explicit byte access so it is portable standard C++17 and does
// not rely on compiler packed-struct extensions).  `dispatch_wire` decodes
// a raw request and drives an IommuController, returning the status byte
// that the device writes into the response tail.

#ifndef VIRTIO_IOMMU_WIRE_HPP
#define VIRTIO_IOMMU_WIRE_HPP

#include <cstddef>
#include <cstdint>
#include <vector>

#include "virtio_iommu/controller.hpp"
#include "virtio_iommu/types.hpp"

namespace virtio_iommu {

// Wire struct sizes (bytes), including the 4-byte request head.
inline constexpr std::size_t kWireAttachSize = 20;
inline constexpr std::size_t kWireDetachSize = 20;
inline constexpr std::size_t kWireMapSize    = 40;
inline constexpr std::size_t kWireUnmapSize  = 28;
inline constexpr std::size_t kWireSyncSize   = 20;
inline constexpr std::size_t kWireResponseSize = 4;  // reserved[3] + status

std::uint8_t wire_read_u8(const std::uint8_t* data) noexcept;
std::uint32_t wire_read_le32(const std::uint8_t* data) noexcept;
std::uint64_t wire_read_le64(const std::uint8_t* data) noexcept;
void wire_write_le32(std::uint8_t* data, std::uint32_t value) noexcept;
void wire_write_le64(std::uint8_t* data, std::uint64_t value) noexcept;

// Build requests with all reserved bytes zeroed.
std::vector<std::uint8_t> encode_attach(std::uint32_t endpoint,
                                        std::uint32_t domain,
                                        std::uint32_t flags);
std::vector<std::uint8_t> encode_detach(std::uint32_t endpoint,
                                        std::uint32_t domain);
std::vector<std::uint8_t> encode_map(std::uint32_t domain,
                                     std::uint64_t virt_start,
                                     std::uint64_t virt_end,
                                     std::uint64_t phys_start,
                                     std::uint32_t flags);
std::vector<std::uint8_t> encode_unmap(std::uint32_t domain,
                                       std::uint64_t virt_start,
                                       std::uint64_t virt_end);
std::vector<std::uint8_t> encode_sync();

// Build the 4-byte response tail {reserved[0..2]=0, status}.
std::vector<std::uint8_t> encode_response(Status status);

// Decode and execute one raw control request.  Malformed/truncated buffers
// and unknown request types yield Status::Invalid.
Status dispatch_wire(IommuController& controller,
                    const std::uint8_t* request,
                    std::size_t length);
Status dispatch_wire(IommuController& controller,
                     const std::vector<std::uint8_t>& request);

}  // namespace virtio_iommu

#endif  // VIRTIO_IOMMU_WIRE_HPP
