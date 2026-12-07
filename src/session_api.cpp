#include "session.h"

namespace sscp {

Session::Session(const SessionConfig& cfg, IRng* rng, IClock* clock) {
    bool owns_rng = false;
    bool owns_clock = false;
    if (rng == nullptr) {
        rng = new DefaultRng();
        owns_rng = true;
    }
    if (clock == nullptr) {
        clock = new SteadyClock();
        owns_clock = true;
    }
    impl_ = new SessionImpl(cfg, rng, clock, owns_rng, owns_clock);
}

Session::~Session() {
    delete impl_;
}

Status Session::start_handshake(const FrameSink& sink) {
    return impl_->start_handshake(sink);
}

Status Session::process_frame(const std::uint8_t* frame, std::size_t n,
                              const FrameSink& sink,
                              const MessageCallback& cb) {
    return impl_->process_frame(frame, n, sink, cb);
}

Status Session::send(const std::uint8_t* data, std::size_t n,
                     const FrameSink& sink) {
    return impl_->send(data, n, sink);
}

Status Session::rotate_keys(const FrameSink& sink) {
    return impl_->rotate_keys(sink);
}

void Session::close() {
    impl_->close();
}

Session::State Session::state() const noexcept {
    return impl_->state();
}

std::uint16_t Session::session_id() const noexcept {
    return impl_->session_id();
}

std::uint16_t Session::tx_key_id() const noexcept {
    return impl_->tx_key_id();
}

std::uint32_t Session::tx_sequence() const noexcept {
    return impl_->tx_sequence();
}

std::uint32_t Session::rx_sequence() const noexcept {
    return impl_->rx_sequence();
}

void Session::set_rx_sequence_for_test(std::uint32_t v) {
    impl_->set_rx_sequence_for_test(v);
}

} // namespace sscp
