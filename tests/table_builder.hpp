// Test-only firmware table construction helpers. Not part of the library API.
#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace testutil {

class TableBuilder {
public:
    explicit TableBuilder(const char (&signature)[5]) {
        buffer_.resize(36U, 0U);
        std::memcpy(buffer_.data(), signature, 4);
        buffer_[8] = 1;  // Revision.
    }

    std::size_t Size() const { return buffer_.size(); }
    std::uint8_t* Data() { return buffer_.data(); }
    const std::uint8_t* Data() const { return buffer_.data(); }

    void Put8(std::size_t offset, std::uint8_t value) {
        Ensure(offset + 1U);
        buffer_[offset] = value;
    }
    void Put16(std::size_t offset, std::uint16_t value) {
        Ensure(offset + 2U);
        buffer_[offset] = static_cast<std::uint8_t>(value & 0xFFU);
        buffer_[offset + 1U] =
            static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    }
    void Put32(std::size_t offset, std::uint32_t value) {
        Ensure(offset + 4U);
        for (int byte = 0; byte < 4; ++byte) {
            buffer_[offset + static_cast<std::size_t>(byte)] =
                static_cast<std::uint8_t>((value >> (byte * 8)) & 0xFFU);
        }
    }
    void Put64(std::size_t offset, std::uint64_t value) {
        Ensure(offset + 8U);
        for (int byte = 0; byte < 8; ++byte) {
            buffer_[offset + static_cast<std::size_t>(byte)] =
                static_cast<std::uint8_t>((value >> (byte * 8)) & 0xFFU);
        }
    }

    void Append8(std::uint8_t value) {
        buffer_.push_back(value);
    }
    void Append16(std::uint16_t value) {
        Append8(static_cast<std::uint8_t>(value & 0xFFU));
        Append8(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
    }
    void Append32(std::uint32_t value) {
        for (int byte = 0; byte < 4; ++byte) {
            Append8(static_cast<std::uint8_t>((value >> (byte * 8)) &
                                              0xFFU));
        }
    }
    void Append64(std::uint64_t value) {
        for (int byte = 0; byte < 8; ++byte) {
            Append8(static_cast<std::uint8_t>((value >> (byte * 8)) &
                                              0xFFU));
        }
    }
    void AppendBytes(const std::vector<std::uint8_t>& bytes) {
        buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
    }
    void Fill(std::size_t length, std::uint8_t value = 0U) {
        buffer_.resize(length, value);
    }

    // Writes Length and a valid ACPI byte checksum.
    void Finalize() {
        Put32(4, static_cast<std::uint32_t>(buffer_.size()));
        buffer_[9] = 0U;
        std::uint16_t sum = 0;
        for (std::uint8_t byte : buffer_) {
            sum = static_cast<std::uint16_t>(sum + byte);
        }
        buffer_[9] = static_cast<std::uint8_t>(
            static_cast<std::uint16_t>(256U - (sum & 0xFFU)) & 0xFFU);
    }

    void CorruptChecksum() {
        Put32(4, static_cast<std::uint32_t>(buffer_.size()));
        buffer_[9] = static_cast<std::uint8_t>(buffer_[9] ^ 0x5AU);
    }

    void Truncate(std::size_t length) {
        assert(length <= buffer_.size());
        buffer_.resize(length);
    }

private:
    void Ensure(std::size_t required) {
        if (required > buffer_.size()) {
            buffer_.resize(required, 0U);
        }
    }

    std::vector<std::uint8_t> buffer_;
};

// Appends a Device Scope with one PCI path (device 5, function 0).
inline std::size_t AppendPciScope(TableBuilder& table, std::uint8_t type,
                                  std::uint8_t enumeration_id,
                                  std::uint8_t start_bus) {
    const std::size_t start = table.Size();
    table.Append8(type);
    table.Append8(6);  // Scope length: 4-byte header + one 2-byte path.
    table.Append8(enumeration_id);
    table.Append8(start_bus);
    table.Append8(5);  // Device number.
    table.Append8(0);  // Function number.
    return table.Size() - start;
}

inline TableBuilder BuildValidDmar() {
    TableBuilder table{"DMAR"};
    table.Fill(48U);
    table.Put8(36, 39);  // Host Address Width: 39 physical bits.
    table.Put8(37, 0x1); // INTR_REMAP enabled, X2APIC_OPT_OUT clear.

    // DRHD (INCLUDE_PCI_ALL) pointing into the MMIO aperture.
    {
        const std::size_t start = table.Size();
        table.Append16(0);       // Type = DRHD.
        table.Append16(0);       // Length patched below.
        table.Append8(0x1);      // Flags: INCLUDE_PCI_ALL.
        table.Append8(0);        // Reserved.
        table.Append16(0);       // PCI segment.
        table.Append64(0xFED90000ULL);
        const std::uint16_t length =
            static_cast<std::uint16_t>(table.Size() - start);
        table.Put16(start + 2, length);
    }

    // RMRR fully inside the reserved/MMIO aperture, page aligned.
    {
        const std::size_t start = table.Size();
        table.Append16(1);
        table.Append16(0);
        table.Append16(0);              // Reserved.
        table.Append16(0);              // PCI segment.
        table.Append64(0);              // Reserved.
        table.Append64(0x80000000ULL);  // Base at structure offset 16.
        table.Append64(0x800FFFFFULL);  // Limit at structure offset 24.
        AppendPciScope(table, 1, 0, 0);
        table.Put16(start + 2,
                    static_cast<std::uint16_t>(table.Size() - start));
    }

    // ATSR.
    {
        const std::size_t start = table.Size();
        table.Append16(2);
        table.Append16(0);
        table.Append8(0);
        table.Append8(0);
        table.Append16(0);
        AppendPciScope(table, 2, 0, 0);  // Scopes begin at offset 8.
        table.Put16(start + 2,
                    static_cast<std::uint16_t>(table.Size() - start));
    }

    // RHSA.
    {
        const std::size_t start = table.Size();
        table.Append16(4);
        table.Append16(20);
        table.Append32(0);               // Reserved.
        table.Append32(0);               // Proximity domain.
        table.Append64(0xFED90000ULL);   // Base address.
        assert(table.Size() - start == 20U);
    }

    table.Finalize();
    return table;
}

inline TableBuilder BuildValidIvrs() {
    TableBuilder table{"IVRS"};
    table.Fill(48U);
    table.Put32(36, 0x1);  // IVinfo: EFRSup set.

    // IVHD type 0x10, 20-byte header plus one 4-byte device entry.
    {
        const std::size_t start = table.Size();
        table.Append8(0x10);
        table.Append8(0);
        table.Append16(0);
        table.Append16(0x1000);  // DeviceId.
        table.Append16(0x40);    // Capability offset.
        table.Append64(0xFED91000ULL);
        table.Append16(0);       // PCI segment.
        table.Append16(0);       // IOMMU flags.
        table.Append8(0x03);     // Select device entry.
        table.Append8(0x42);     // Entry flags.
        table.Append16(0x0002);  // Device id.
        table.Append8(0xF0);     // Pad.
        table.Append8(0);
        table.Append16(0);
        table.Put16(start + 2,
                    static_cast<std::uint16_t>(table.Size() - start));
    }

    // IVMD type 0x20 covering a reserved, page-aligned MMIO aperture.
    {
        const std::size_t start = table.Size();
        table.Append8(0x20);
        table.Append8(0);
        table.Append16(32);
        table.Append16(0x2000);
        table.Append16(0);
        table.Append64(0);
        table.Append64(0x90000000ULL);
        table.Append64(0x00001000ULL);
        assert(table.Size() - start == 32U);
    }

    table.Finalize();
    return table;
}

inline TableBuilder BuildValidTpm2() {
    TableBuilder table{"TPM2"};
    table.Fill(62U);
    table.Put16(36, 0);       // Client PC platform class.
    table.Put32(40, 0xFED40000U);  // Control Area in MMIO.
    table.Put32(44, 7);       // Start method: CRB with ACPI start.
    table.Put32(50, 0x1000U); // LAML.
    table.Put64(54, 0xFED50000ULL);  // LASA in MMIO.
    table.Finalize();
    return table;
}

inline TableBuilder BuildValidSdev() {
    TableBuilder table{"SDEV"};
    table.Fill(40U);

    // ACPI Namespace secure device: header(6) + NUL name + no vendor data.
    {
        const std::size_t start = table.Size();
        table.Append8(1);
        table.Append8(0);
        table.Append16(0);
        table.Append16(0);  // Vendor data length.
        table.Append8('\\');
        table.Append8('_');
        table.Append8('S');
        table.Append8('B');
        table.Append8(0);
        table.Put16(start + 2,
                    static_cast<std::uint16_t>(table.Size() - start));
    }

    // PCIe Endpoint secure device (16 bytes).
    {
        const std::size_t start = table.Size();
        table.Append8(2);
        table.Append8(0x1);  // Allow function-level reset.
        table.Append16(14);
        table.Append16(0);   // Segment.
        table.Append8(0);    // Start bus.
        table.Append8(5);    // Start device.
        table.Append8(0);    // Start function.
        table.Append8(0);    // End bus.
        table.Append8(5);    // End device.
        table.Append8(0);    // End function.
        table.Append16(0);   // Vendor data length (offset 12).
        assert(table.Size() - start == 14U);
    }

    table.Finalize();
    return table;
}

}  // namespace testutil
