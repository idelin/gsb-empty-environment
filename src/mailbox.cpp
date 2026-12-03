// SPDX-License-Identifier: MIT

#include "doe/mailbox.hpp"

#include <cstring>

namespace doe {

namespace {

std::uint32_t loadLe32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

} // namespace

Status DoeMailbox::readStatus(std::uint32_t& status) {
    return io_.readDword(spec::kStatusOffset, status);
}

Status DoeMailbox::writeControl(std::uint32_t control) {
    return io_.writeDword(spec::kCtrlOffset, control);
}

Status DoeMailbox::assertGo() {
    return writeControl(spec::kCtrlGo);
}

Status DoeMailbox::assertAbort() {
    return writeControl(spec::kCtrlAbort);
}

Status DoeMailbox::writeObject(const DoeDataObject& object) {
    if (object.payload.size() != object.header.payloadBytes()) {
        return Status::failure(
            ErrorCode::LengthMismatch,
            "payload size does not match header Length before mailbox write");
    }
    if ((object.payload.size() & 3U) != 0) {
        return Status::failure(ErrorCode::InvalidArgument,
                               "DOE payload must be DW aligned for mailbox write");
    }

    Status status = io_.writeDword(spec::kWriteOffset,
                                    object.header.headerWord0());
    if (!status.ok()) {
        return status;
    }
    status = io_.writeDword(spec::kWriteOffset, object.header.headerWord1());
    if (!status.ok()) {
        return status;
    }

    for (std::size_t offset = 0; offset < object.payload.size(); offset += 4U) {
        const std::uint32_t dword = loadLe32(object.payload.data() + offset);
        status = io_.writeDword(spec::kWriteOffset, dword);
        if (!status.ok()) {
            return status;
        }
    }
    return Status::success();
}

Status DoeMailbox::readObject(FrameDecoder& decoder,
                              std::uint32_t max_dwords) {
    std::uint32_t reads = 0;
    const std::uint64_t read_limit =
        static_cast<std::uint64_t>(max_dwords) + spec::kHeaderDwords + 1U;

    while (decoder.awaitingData()) {
        if (static_cast<std::uint64_t>(reads) >= read_limit) {
            return Status::failure(
                ErrorCode::LengthTooLarge,
                "mailbox read exceeded the configured DW bound without frame completion");
        }
        std::uint32_t dword = 0;
        Status read_status = io_.readDword(spec::kReadOffset, dword);
        if (!read_status.ok()) {
            return read_status;
        }
        Status feed_error;
        if (!decoder.pushDword(dword, &feed_error)) {
            return feed_error;
        }
        ++reads;
    }

    if (decoder.failed()) {
        return decoder.error();
    }
    if (!decoder.finished()) {
        return Status::failure(ErrorCode::NeedMoreData,
                               "mailbox read loop ended before object completion");
    }
    return Status::success();
}

SimulatedDoeDevice::SimulatedDoeDevice() = default;

void SimulatedDoeDevice::setResponder(
    std::shared_ptr<DoeDeviceResponder> responder) {
    std::lock_guard<std::mutex> lock(mutex_);
    responder_ = std::move(responder);
}

void SimulatedDoeDevice::setFault(Fault fault) {
    std::lock_guard<std::mutex> lock(mutex_);
    fault_ = fault;
}

SimulatedDoeDevice::Fault SimulatedDoeDevice::fault() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return fault_;
}

void SimulatedDoeDevice::clearFault() {
    std::lock_guard<std::mutex> lock(mutex_);
    fault_ = Fault::None;
}

std::uint64_t SimulatedDoeDevice::transactionCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return transactions_;
}

std::uint32_t SimulatedDoeDevice::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_reg_;
}

std::vector<std::uint32_t> SimulatedDoeDevice::objectToDwords(
    const DoeDataObject& object) {
    Result<std::vector<std::uint8_t>> encoded = object.encode();
    // The simulator only receives well-formed, DW-aligned objects.
    std::vector<std::uint32_t> dwords;
    if (!encoded.ok()) {
        return dwords;
    }
    const std::vector<std::uint8_t>& bytes = encoded.value();
    dwords.reserve(bytes.size() / 4U);
    for (std::size_t i = 0; i + 4U <= bytes.size(); i += 4U) {
        dwords.push_back(loadLe32(bytes.data() + i));
    }
    return dwords;
}

void SimulatedDoeDevice::applyFaults(
    std::vector<std::uint32_t>& response_dwords) {
    switch (fault_) {
        case Fault::None:
            break;
        case Fault::TruncateResponse:
            // Keep the honest header Length but drop most payload DWs so the
            // reader underflows / receives a truncated object.
            if (response_dwords.size() > 4U) {
                response_dwords.resize(4U);
            }
            break;
        case Fault::BadLengthHeader:
            if (response_dwords.size() >= 2U) {
                response_dwords[1] = 0x00000001U; // length 1 DW < header size
            }
            break;
        case Fault::UnauthorizedProtocol:
            if (!response_dwords.empty()) {
                response_dwords[0] =
                    (static_cast<std::uint32_t>(0xBADF) & 0x0000FFFFU) |
                    (static_cast<std::uint32_t>(0x09U) << 16);
            }
            break;
        case Fault::CorruptPayloadDword:
            if (response_dwords.size() > 2U) {
                response_dwords[2] ^= 0xA5A5A5A5U;
            }
            break;
        case Fault::StuckBusy:
        case Fault::ReportError:
            // Handled in processGoLocked before response generation.
            break;
    }
}

void SimulatedDoeDevice::processGoLocked() {
    ++transactions_;
    status_reg_ |= spec::kStatusBusy;
    status_reg_ &= ~(spec::kStatusDataReady | spec::kStatusError);

    // GO latches and consumes the written object; move the DW sequence out so
    // the next transaction starts from an empty write mailbox (mirrors the
    // hardware mailbox consumption semantics).
    std::vector<std::uint32_t> request_dwords;
    request_dwords.swap(write_mailbox_);

    if (fault_ == Fault::StuckBusy) {
        // Firmware never finishes the transaction.
        return;
    }
    if (fault_ == Fault::ReportError) {
        status_reg_ |= spec::kStatusError;
        status_reg_ &= ~spec::kStatusBusy;
        return;
    }

    FrameDecoder request_decoder;
    Status decode_status;
    for (std::uint32_t dword : request_dwords) {
        if (!request_decoder.pushDword(dword, &decode_status)) {
            break;
        }
    }
    if (!request_decoder.finished()) {
        status_reg_ |= spec::kStatusError;
        status_reg_ &= ~spec::kStatusBusy;
        return;
    }

    if (!responder_) {
        status_reg_ |= spec::kStatusError;
        status_reg_ &= ~spec::kStatusBusy;
        return;
    }

    Result<DoeDataObject> response =
        responder_->respond(request_decoder.object());
    if (!response.ok()) {
        status_reg_ |= spec::kStatusError;
        status_reg_ &= ~spec::kStatusBusy;
        return;
    }

    read_queue_ = objectToDwords(response.value());
    applyFaults(read_queue_);
    read_position_ = 0;

    status_reg_ &= ~spec::kStatusBusy;
    status_reg_ |= spec::kStatusDataReady;
}

Status SimulatedDoeDevice::readDword(std::uint32_t offset,
                                     std::uint32_t& value) {
    std::lock_guard<std::mutex> lock(mutex_);
    switch (offset) {
        case spec::kExtCapHeaderOffset:
            // Extended Capability ID 0x002E (DOE), capability version 1,
            // next capability offset 0 (capability list terminates here).
            value = (static_cast<std::uint32_t>(spec::kDoeExtendedCapabilityId) &
                     0x0000FFFFU) |
                    (1U << 16);
            return Status::success();
        case spec::kCapOffset:
            value = 0U; // No interrupt support advertised in the simulator
            return Status::success();
        case spec::kCtrlOffset:
            value = control_reg_;
            return Status::success();
        case spec::kStatusOffset:
            value = status_reg_;
            return Status::success();
        case spec::kReadOffset:
            if (read_position_ >= read_queue_.size()) {
                return Status::failure(
                    ErrorCode::TruncatedObject,
                    "DOE read mailbox underflow: device has no more response DWs");
            }
            value = read_queue_[read_position_++];
            if (read_position_ >= read_queue_.size()) {
                status_reg_ &= ~spec::kStatusDataReady;
            }
            return Status::success();
        case spec::kWriteOffset:
            value = 0U; // Write mailbox is write-only in the model
            return Status::success();
        default:
            value = 0U;
            return Status::success();
    }
}

Status SimulatedDoeDevice::writeDword(std::uint32_t offset,
                                       std::uint32_t value) {
    std::lock_guard<std::mutex> lock(mutex_);
    switch (offset) {
        case spec::kCtrlOffset: {
            control_reg_ = value;
            if ((value & spec::kCtrlAbort) != 0) {
                write_mailbox_.clear();
                read_queue_.clear();
                read_position_ = 0;
                status_reg_ &= ~(spec::kStatusBusy |
                                 spec::kStatusDataReady |
                                 spec::kStatusError);
                return Status::success();
            }
            if ((value & spec::kCtrlGo) != 0) {
                if ((status_reg_ & spec::kStatusBusy) != 0) {
                    return Status::success();
                }
                processGoLocked();
            }
            return Status::success();
        }
        case spec::kStatusOffset:
            // Interrupt Status is RW1C; other status bits are read-only.
            status_reg_ &= ~(value & spec::kStatusInterrupt);
            return Status::success();
        case spec::kWriteOffset:
            if (write_mailbox_.size() >= spec::kMaxLengthDwords) {
                return Status::failure(
                    ErrorCode::PayloadOverflow,
                    "DOE write mailbox exceeded 2^18 DW object limit");
            }
            write_mailbox_.push_back(value);
            return Status::success();
        default:
            return Status::success();
    }
}

} // namespace doe
