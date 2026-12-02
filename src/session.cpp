#include "mcbin/session.h"

#include <stdexcept>

namespace mcbin {

namespace {

Status map_store_error(StoreError error) {
    switch (error) {
    case StoreError::Ok: return Status::NoError;
    case StoreError::NotFound: return Status::KeyNotFound;
    case StoreError::Exists: return Status::KeyExists;
    case StoreError::CasMismatch: return Status::KeyExists;
    case StoreError::NotStored: return Status::ItemNotStored;
    case StoreError::NonNumeric: return Status::NonNumericValue;
    case StoreError::InvalidArguments: return Status::InvalidArguments;
    }
    return Status::InternalError;
}

} // namespace

Session::Session(Store& store) : store_(store) {}

void Session::feed(const uint8_t* data, std::size_t length) {
    if (protocol_error_) return;
    decoder_.feed(data, length);
}

void Session::feed(std::string_view bytes) {
    feed(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
}

void Session::feed(const std::vector<uint8_t>& bytes) {
    feed(bytes.data(), bytes.size());
}

std::vector<uint8_t> Session::drain_output() {
    std::vector<uint8_t> out;
    out.swap(output_);
    return out;
}

std::string_view Session::output_view() const {
    return std::string_view(reinterpret_cast<const char*>(output_.data()),
                            output_.size());
}

void Session::reset() {
    decoder_.reset();
    output_.clear();
    protocol_error_ = false;
    close_requested_ = false;
}

void Session::emit(Opcode opcode, Status status, std::string_view extras,
                   std::string_view key, std::string_view value, uint64_t cas,
                   uint32_t opaque) {
    encode_response(output_, opcode, status, extras, key, value, cas, opaque);
}

void Session::emit_error(Opcode opcode, Status status, uint32_t opaque) {
    emit(opcode, status, {}, {}, {}, 0, opaque);
}

bool Session::is_quiet(Opcode opcode) {
    switch (opcode) {
    case Opcode::GetQ:
    case Opcode::GetKQ:
    case Opcode::SetQ:
    case Opcode::AddQ:
    case Opcode::ReplaceQ:
    case Opcode::DeleteQ:
    case Opcode::IncrementQ:
    case Opcode::DecrementQ:
    case Opcode::AppendQ:
    case Opcode::PrependQ:
    case Opcode::FlushQ:
    case Opcode::GATQ:
    case Opcode::QuitQ:
        return true;
    default:
        return false;
    }
}

std::size_t Session::pump() {
    std::size_t handled = 0;
    if (protocol_error_) return 0;
    Request req;
    while (true) {
        try {
            if (!decoder_.next(req)) break;
        } catch (const std::runtime_error&) {
            protocol_error_ = true;
            break;
        }
        dispatch(req);
        ++handled;
        if (close_requested_) break;
    }
    return handled;
}

void Session::dispatch(const Request& req) {
    const Opcode op = req.opcode;
    const uint32_t opaque = req.opaque;
    const bool quiet = is_quiet(op);

    // Responses are appended in exactly the request processing order. Quiet
    // storage successes produce no bytes; quiet errors still respond, and the
    // No-op fence supplies the pipeline ordering point.
    switch (op) {
    case Opcode::Get:
    case Opcode::GetQ:
    case Opcode::GetK:
    case Opcode::GetKQ: {
        if (!req.extras.empty() || req.key.empty() || !req.value.empty()) {
            emit_error(op, Status::InvalidArguments, opaque);
            return;
        }
        ItemView item;
        StoreError error = store_.get(req.key, item);
        if (error != StoreError::Ok) {
            if (!quiet) emit_error(op, map_store_error(error), opaque);
            return;
        }
        // Get/GetQ never echo the key; GetK/GetKQ do.
        std::string_view echo_key =
            (op == Opcode::GetK || op == Opcode::GetKQ) ? req.key : std::string_view();
        uint8_t flags_bytes[4];
        write_be32(flags_bytes, item.flags);
        emit(op, Status::NoError,
             std::string_view(reinterpret_cast<char*>(flags_bytes), 4), echo_key,
             item.value, item.cas, opaque);
        break;
    }

    case Opcode::Set:
    case Opcode::SetQ:
    case Opcode::Add:
    case Opcode::AddQ:
    case Opcode::Replace:
    case Opcode::ReplaceQ: {
        if (req.extras_length != 8 || req.key.empty()) {
            emit_error(op, Status::InvalidArguments, opaque);
            return;
        }
        const uint32_t flags = read_be32(reinterpret_cast<const uint8_t*>(req.extras.data()));
        const uint32_t ttl = read_be32(reinterpret_cast<const uint8_t*>(req.extras.data()) + 4);
        Mutation kind = op == Opcode::Set || op == Opcode::SetQ         ? Mutation::Set
                        : op == Opcode::Add || op == Opcode::AddQ       ? Mutation::Add
                                                                        : Mutation::Replace;
        uint64_t new_cas = 0;
        StoreError error =
            store_.mutate(kind, req.key, req.value, flags, ttl, req.cas, new_cas);
        if (error != StoreError::Ok) {
            emit_error(op, map_store_error(error), opaque);
            return;
        }
        if (!quiet) emit(op, Status::NoError, {}, {}, {}, new_cas, opaque);
        break;
    }

    case Opcode::Append:
    case Opcode::AppendQ:
    case Opcode::Prepend:
    case Opcode::PrependQ: {
        if (req.extras_length != 0 || req.key.empty()) {
            emit_error(op, Status::InvalidArguments, opaque);
            return;
        }
        uint64_t new_cas = 0;
        Mutation kind =
            (op == Opcode::Append || op == Opcode::AppendQ) ? Mutation::Append
                                                            : Mutation::Prepend;
        StoreError error =
            store_.mutate(kind, req.key, req.value, 0, 0, req.cas, new_cas);
        if (error != StoreError::Ok) {
            emit_error(op, map_store_error(error), opaque);
            return;
        }
        if (!quiet) emit(op, Status::NoError, {}, {}, {}, new_cas, opaque);
        break;
    }

    case Opcode::Delete:
    case Opcode::DeleteQ: {
        if (!req.extras.empty() || req.key.empty() || !req.value.empty()) {
            emit_error(op, Status::InvalidArguments, opaque);
            return;
        }
        StoreError error = store_.remove(req.key, req.cas);
        if (error != StoreError::Ok) {
            emit_error(op, map_store_error(error), opaque);
            return;
        }
        if (!quiet) emit(op, Status::NoError, {}, {}, {}, 0, opaque);
        break;
    }

    case Opcode::Increment:
    case Opcode::IncrementQ:
    case Opcode::Decrement:
    case Opcode::DecrementQ: {
        if (req.extras_length != 20 || req.key.empty()) {
            emit_error(op, Status::InvalidArguments, opaque);
            return;
        }
        const uint8_t* e = reinterpret_cast<const uint8_t*>(req.extras.data());
        const uint64_t delta = read_be64(e);
        const uint64_t initial = read_be64(e + 8);
        const uint32_t initial_ttl = read_be32(e + 16);
        const bool increment =
            (op == Opcode::Increment || op == Opcode::IncrementQ);
        uint64_t new_value = 0;
        uint64_t new_cas = 0;
        StoreError error = store_.arithmetic(req.key, increment, delta, initial,
                                             initial_ttl, req.cas, new_value,
                                             new_cas);
        if (error != StoreError::Ok) {
            emit_error(op, map_store_error(error), opaque);
            return;
        }
        uint8_t value_bytes[8];
        write_be64(value_bytes, new_value);
        if (!quiet) {
            emit(op, Status::NoError, {}, {},
                 std::string_view(reinterpret_cast<char*>(value_bytes), 8),
                 new_cas, opaque);
        }
        break;
    }

    case Opcode::Touch:
    case Opcode::GAT:
    case Opcode::GATQ: {
        if (req.extras_length != 4 || req.key.empty()) {
            emit_error(op, Status::InvalidArguments, opaque);
            return;
        }
        const uint32_t ttl =
            read_be32(reinterpret_cast<const uint8_t*>(req.extras.data()));
        if (op == Opcode::Touch) {
            uint64_t new_cas = 0;
            StoreError error = store_.touch(req.key, ttl, new_cas);
            if (error != StoreError::Ok) {
                emit_error(op, map_store_error(error), opaque);
                return;
            }
            emit(op, Status::NoError, {}, {}, {}, new_cas, opaque);
        } else {
            ItemView item;
            StoreError error = store_.get_and_touch(req.key, ttl, item);
            if (error != StoreError::Ok) {
                if (op == Opcode::GAT) emit_error(op, map_store_error(error), opaque);
                return;
            }
            uint8_t flags_bytes[4];
            write_be32(flags_bytes, item.flags);
            emit(op, Status::NoError,
                 std::string_view(reinterpret_cast<char*>(flags_bytes), 4), {},
                 item.value, item.cas, opaque);
        }
        break;
    }

    case Opcode::Noop: {
        // Pipeline fence: always answers, flushing prior quiet observations.
        emit(op, Status::NoError, {}, {}, {}, 0, opaque);
        break;
    }

    case Opcode::Flush:
    case Opcode::FlushQ: {
        if (req.extras.size() > 4 || !req.key.empty()) {
            emit_error(op, Status::InvalidArguments, opaque);
            return;
        }
        // Delayed flush (extras present) is treated as immediate; the store
        // exposes no scheduled-expiry API, matching a minimal embedded engine.
        store_.flush_all();
        if (!quiet) emit(op, Status::NoError, {}, {}, {}, 0, opaque);
        break;
    }

    case Opcode::Version: {
        if (!req.extras.empty() || !req.key.empty()) {
            emit_error(op, Status::InvalidArguments, opaque);
            return;
        }
        emit(op, Status::NoError, {}, {}, server_version, 0, opaque);
        break;
    }

    case Opcode::Quit:
    case Opcode::QuitQ: {
        if (!quiet) emit(op, Status::NoError, {}, {}, {}, 0, opaque);
        close_requested_ = true;
        break;
    }

    case Opcode::Stat: {
        // Minimal engine: terminate the stat stream with an empty end frame.
        emit(op, Status::NoError, {}, {}, {}, 0, opaque);
        break;
    }

    default:
        emit_error(op, Status::UnknownCommand, opaque);
        break;
    }
}

} // namespace mcbin
