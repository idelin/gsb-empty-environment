// SPDX-License-Identifier: MIT
//
// Config-space mailbox transport and a scriptable in-memory DOE device.
//
// ConfigSpaceIo is the integration boundary with real hardware: an embeddable
// agent supplies an implementation backed by PCI config-space access
// (Linux /sys/bus/pci/config, VFIO, a BMC/secure-proxy register window, ...).
// SimulatedDoeDevice is a faithful enough register model for tests and the
// reference agent demo, including fault injection for malformed responses.

#pragma once

#include "doe/frame_parser.hpp"
#include "doe/types.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace doe {

// 32-bit config-space register access. Offsets are relative to the DOE
// Extended Capability base. Implementations map these to the device's PCI
// configuration space (or a secure proxy window).
class ConfigSpaceIo {
public:
    virtual ~ConfigSpaceIo() = default;
    virtual Status readDword(std::uint32_t offset, std::uint32_t& value) = 0;
    virtual Status writeDword(std::uint32_t offset, std::uint32_t value) = 0;
};

// Host-side DOE mailbox register client. All methods are thin DW sequences over
// ConfigSpaceIo; framing/validation lives in FrameDecoder and the agent policy.
class DoeMailbox {
public:
    explicit DoeMailbox(ConfigSpaceIo& io) : io_(io) {}

    Status readRegister(std::uint32_t offset, std::uint32_t& value) {
        return io_.readDword(offset, value);
    }
    Status writeRegister(std::uint32_t offset, std::uint32_t value) {
        return io_.writeDword(offset, value);
    }

    Status readStatus(std::uint32_t& status);
    Status writeControl(std::uint32_t control);
    Status assertGo();
    Status assertAbort();

    // Write a validated object as the DW sequence: Header1, Header2, payload.
    Status writeObject(const DoeDataObject& object);

    // Read response DWs from the Read Mailbox and feed them into decoder until
    // the declared object is complete or the decoder fails.
    Status readObject(FrameDecoder& decoder,
                      std::uint32_t max_dwords = spec::kMaxLengthDwords);

private:
    ConfigSpaceIo& io_;
};

// Device-side protocol handler used by SimulatedDoeDevice.
class DoeDeviceResponder {
public:
    virtual ~DoeDeviceResponder() = default;
    virtual Result<DoeDataObject> respond(const DoeDataObject& request) = 0;
};

// Responder adapter for a lambda.
class LambdaResponder : public DoeDeviceResponder {
public:
    using Fn = std::function<Result<DoeDataObject>(const DoeDataObject&)>;
    explicit LambdaResponder(Fn fn) : fn_(std::move(fn)) {}
    Result<DoeDataObject> respond(const DoeDataObject& request) override {
        return fn_(request);
    }

private:
    Fn fn_;
};

// In-memory model of a PCIe DOE mailbox endpoint. It implements the register
// file (ext-cap header, CAP/CTRL/STATUS, WRITE/READ mailboxes), the GO/BUSY/
// DATA_READY state machine and sequential DW pop semantics for the read
// mailbox. Fault injection lets tests prove the agent rejects malformed and
// unauthorized device behavior.
class SimulatedDoeDevice : public ConfigSpaceIo {
public:
    enum class Fault {
        None,
        TruncateResponse,     // Header Length claims more DWs than queued
        BadLengthHeader,      // Response header length encodes 1 DW (< header)
        UnauthorizedProtocol, // Response (Vendor,Type) replaced with 0xBADF:09
        CorruptPayloadDword,  // Bit-flip a response payload DW
        StuckBusy,            // GO never clears BUSY / raises DATA_READY
        ReportError           // GO asserts DOE Status Error
    };

    SimulatedDoeDevice();

    void setResponder(std::shared_ptr<DoeDeviceResponder> responder);
    void setFault(Fault fault);
    Fault fault() const;
    void clearFault();

    std::uint64_t transactionCount() const;
    std::uint32_t status() const;

    // ConfigSpaceIo
    Status readDword(std::uint32_t offset, std::uint32_t& value) override;
    Status writeDword(std::uint32_t offset, std::uint32_t value) override;

private:
    void processGoLocked();
    static std::vector<std::uint32_t> objectToDwords(const DoeDataObject& object);
    void applyFaults(std::vector<std::uint32_t>& response_dwords);

    mutable std::mutex mutex_;
    std::uint32_t status_reg_ = 0;
    std::uint32_t control_reg_ = 0;
    std::vector<std::uint32_t> write_mailbox_;
    std::vector<std::uint32_t> read_queue_;
    std::size_t read_position_ = 0;
    std::shared_ptr<DoeDeviceResponder> responder_;
    Fault fault_ = Fault::None;
    std::uint64_t transactions_ = 0;
};

} // namespace doe
