// hft_abi.cpp — stable extern "C" ABI for the Python ctypes wrapper.
//
// Every replay entry consumes columnar arrays with explicit byte strides so
// that both contiguous canonical columns and strided views over packed
// structured arrays can be consumed without copying.

#include "hft_core.hpp"

#include <cstdint>
#include <cstring>
#include <exception>

#if defined(__GNUC__) || defined(__clang__)
#define HFT_EXPORT __attribute__((visibility("default")))
#else
#define HFT_EXPORT
#endif

namespace {

template <class T>
inline const T *column_at(const void *base, int64_t stride, int64_t row) {
    return reinterpret_cast<const T *>(
        reinterpret_cast<const char *>(base) + row * stride);
}

template <class PriceT, class OidT, class PriceColT, class QtyT, class Q2T>
int run_columns(const uint8_t *codes, int64_t code_stride,
                const OidT *oids, int64_t oid_stride,
                const PriceColT *prices, int64_t price_stride,
                const QtyT *qtys, int64_t qty_stride,
                const Q2T *q2s, int64_t q2_stride, int64_t n,
                const int64_t *sample_idx, int64_t sample_stride,
                int64_t nsamp, double *out, int64_t out_stride,
                double tick_scale, int32_t flags) {
    if (n < 0 || nsamp < 0 || out == nullptr) return -1;
    if (n > 0 && (codes == nullptr || oids == nullptr || prices == nullptr ||
                  qtys == nullptr || q2s == nullptr)) {
        return -1;
    }
    if (nsamp > 0 && sample_idx == nullptr) return -1;

    for (int64_t s = 0; s < nsamp; ++s) {
        int64_t idx = *column_at<int64_t>(sample_idx, sample_stride, s);
        if (idx < 0 || idx >= n) return -2;
        if (s > 0) {
            int64_t prev = *column_at<int64_t>(sample_idx, sample_stride, s - 1);
            if (idx < prev) return -2;
        }
    }

    hft::BookEngine<PriceT> engine(tick_scale, flags);
    int64_t sample_cursor = 0;

    for (int64_t i = 0; i < n; ++i) {
        hft::EventView ev{};
        ev.code = *column_at<uint8_t>(codes, code_stride, i);
        ev.order_id = static_cast<uint64_t>(
            *column_at<OidT>(oids, oid_stride, i));
        ev.qty = static_cast<int64_t>(
            *column_at<QtyT>(qtys, qty_stride, i));
        ev.qty2 = static_cast<int64_t>(
            *column_at<Q2T>(q2s, q2_stride, i));

        if constexpr (std::is_same<PriceT, double>::value) {
            ev.float_price = true;
            ev.fprice = static_cast<double>(
                *column_at<PriceColT>(prices, price_stride, i));
            if (!std::isfinite(ev.fprice)) return -3;
        } else {
            ev.float_price = false;
            ev.price = static_cast<int64_t>(
                *column_at<PriceColT>(prices, price_stride, i));
        }

        engine.handle(ev);

        while (sample_cursor < nsamp) {
            int64_t idx =
                *column_at<int64_t>(sample_idx, sample_stride, sample_cursor);
            if (idx != i) break;
            engine.snapshot(out + sample_cursor * out_stride);
            ++sample_cursor;
        }
    }
    return 0;
}

} // namespace

extern "C" {

HFT_EXPORT int hft_version(void) { return 1; }

HFT_EXPORT int hft_ncols(void) { return hft::N_COLS; }

// Contiguous canonical narrow path: every column is tightly packed with the
// stated element width (the common path for compact columnar arrays). The
// constant strides let the compiler optimize the per-event reads.
HFT_EXPORT int hft_replay_narrow_c(
    const uint8_t *codes, const uint32_t *oids, const int32_t *prices,
    const int32_t *qtys, const int32_t *q2s, int64_t n,
    const int64_t *sample_idx, int64_t nsamp, double *out,
    int64_t out_stride, double tick_scale, int32_t flags) {
    try {
        return run_columns<int64_t, uint32_t, int32_t, int32_t, int32_t>(
            codes, /*code_stride=*/1, oids, /*oid_stride=*/4, prices,
            /*price_stride=*/4, qtys, /*qty_stride=*/4, q2s,
            /*q2_stride=*/4, n, sample_idx, /*sample_stride=*/8, nsamp, out,
            out_stride, tick_scale, flags);
    } catch (...) {
        return -99;
    }
}

// Canonical compact path: code u8, oid u32, price i32 ticks, qty i32,
// qty2 i32. Maximum memory-efficient layout (17 bytes/event across columns).
HFT_EXPORT int hft_replay_narrow(
    const uint8_t *codes, int64_t code_stride, const uint32_t *oids,
    int64_t oid_stride, const int32_t *prices, int64_t price_stride,
    const int32_t *qtys, int64_t qty_stride, const int32_t *q2s,
    int64_t q2_stride, int64_t n, const int64_t *sample_idx,
    int64_t sample_stride, int64_t nsamp, double *out, int64_t out_stride,
    double tick_scale, int32_t flags) {
    try {
        return run_columns<int64_t, uint32_t, int32_t, int32_t, int32_t>(
            codes, code_stride, oids, oid_stride, prices, price_stride, qtys,
            qty_stride, q2s, q2_stride, n, sample_idx, sample_stride, nsamp,
            out, out_stride, tick_scale, flags);
    } catch (...) {
        return -99;
    }
}

// General integer-tick path with 64-bit columns.
HFT_EXPORT int hft_replay_ticks64(
    const uint8_t *codes, int64_t code_stride, const uint64_t *oids,
    int64_t oid_stride, const int64_t *prices, int64_t price_stride,
    const int64_t *qtys, int64_t qty_stride, const int64_t *q2s,
    int64_t q2_stride, int64_t n, const int64_t *sample_idx,
    int64_t sample_stride, int64_t nsamp, double *out, int64_t out_stride,
    double tick_scale, int32_t flags) {
    try {
        return run_columns<int64_t, uint64_t, int64_t, int64_t, int64_t>(
            codes, code_stride, oids, oid_stride, prices, price_stride, qtys,
            qty_stride, q2s, q2_stride, n, sample_idx, sample_stride, nsamp,
            out, out_stride, tick_scale, flags);
    } catch (...) {
        return -99;
    }
}

// Raw double-price path: price keys are the supplied doubles themselves.
HFT_EXPORT int hft_replay_f64(
    const uint8_t *codes, int64_t code_stride, const uint64_t *oids,
    int64_t oid_stride, const double *prices, int64_t price_stride,
    const int64_t *qtys, int64_t qty_stride, const int64_t *q2s,
    int64_t q2_stride, int64_t n, const int64_t *sample_idx,
    int64_t sample_stride, int64_t nsamp, double *out, int64_t out_stride,
    int32_t flags) {
    try {
        return run_columns<double, uint64_t, double, int64_t, int64_t>(
            codes, code_stride, oids, oid_stride, prices, price_stride, qtys,
            qty_stride, q2s, q2_stride, n, sample_idx, sample_stride, nsamp,
            out, out_stride, /*tick_scale=*/1.0, flags);
    } catch (...) {
        return -99;
    }
}

} // extern "C"
