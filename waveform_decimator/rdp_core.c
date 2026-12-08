#include "rdp_core.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(__SIZEOF_SIZE_T__) && __SIZEOF_SIZE_T__ == 8
#define RDP_POPCOUNT(x) __builtin_popcountll(x)
#else
static int rdp_popcount_u64(uint64_t value) {
    int count = 0;
    while (value != 0) {
        value &= value - 1;
        ++count;
    }
    return count;
}
#define RDP_POPCOUNT(x) rdp_popcount_u64(x)
#endif

rdp_dtype rdp_dtype_from_format(const char *format, size_t itemsize) {
    if (format == NULL || format[0] == '\0') {
        return RDP_DT_F64;
    }

    char code = format[strlen(format) - 1];
    switch (code) {
        case 'd': return RDP_DT_F64;
        case 'f': return RDP_DT_F32;
        case 'e': return RDP_DT_F16;
        case 'q': return RDP_DT_I64;
        case 'Q': return RDP_DT_U64;
        case 'l': return itemsize == sizeof(int64_t) ? RDP_DT_I64 : RDP_DT_I32;
        case 'L': return itemsize == sizeof(uint64_t) ? RDP_DT_U64 : RDP_DT_U32;
        case 'i': return itemsize == sizeof(int32_t) ? RDP_DT_I32 : RDP_DT_I64;
        case 'I': return itemsize == sizeof(uint32_t) ? RDP_DT_U32 : RDP_DT_U64;
        case 'h': return RDP_DT_I16;
        case 'H': return RDP_DT_U16;
        case 'b': return RDP_DT_I8;
        case 'B': return RDP_DT_U8;
        case '?': return RDP_DT_BOOL;
        default: return RDP_DT_UNKNOWN;
    }
}

static double rdp_f16_to_double(uint16_t half) {
    uint32_t sign = ((uint32_t)(half & 0x8000u) << 16);
    uint32_t exponent = (half >> 10) & 0x1fu;
    uint32_t mantissa = half & 0x03ffu;

    if (exponent == 0) {
        if (mantissa == 0) {
            uint32_t bits = sign;
            double value;
            memcpy(&value, &bits, sizeof(value));
            return value;
        }
        exponent = 1;
        while ((mantissa & 0x0400u) == 0) {
            mantissa <<= 1;
            --exponent;
        }
        mantissa &= 0x03ffu;
    } else if (exponent == 31) {
        uint32_t bits = sign | 0x7f800000u | (mantissa << 13);
        double value;
        memcpy(&value, &bits, sizeof(value));
        return value;
    }

    uint32_t bits = sign | ((exponent + (1023 - 15)) << 23) | (mantissa << 13);
    double value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

double rdp_read_double(const rdp_array *array, size_t index) {
    const unsigned char *pointer =
        array->data + (ptrdiff_t)index * array->stride;

    switch (array->dtype) {
        case RDP_DT_F64: {
            double value;
            memcpy(&value, pointer, sizeof(value));
            return value;
        }
        case RDP_DT_F32: {
            float value;
            memcpy(&value, pointer, sizeof(value));
            return (double)value;
        }
        case RDP_DT_F16: {
            uint16_t value;
            memcpy(&value, pointer, sizeof(value));
            return rdp_f16_to_double(value);
        }
        case RDP_DT_I64: {
            int64_t value;
            memcpy(&value, pointer, sizeof(value));
            return (double)value;
        }
        case RDP_DT_U64: {
            uint64_t value;
            memcpy(&value, pointer, sizeof(value));
            return (double)value;
        }
        case RDP_DT_I32: {
            int32_t value;
            memcpy(&value, pointer, sizeof(value));
            return (double)value;
        }
        case RDP_DT_U32: {
            uint32_t value;
            memcpy(&value, pointer, sizeof(value));
            return (double)value;
        }
        case RDP_DT_I16: {
            int16_t value;
            memcpy(&value, pointer, sizeof(value));
            return (double)value;
        }
        case RDP_DT_U16: {
            uint16_t value;
            memcpy(&value, pointer, sizeof(value));
            return (double)value;
        }
        case RDP_DT_I8: {
            int8_t value;
            memcpy(&value, pointer, sizeof(value));
            return (double)value;
        }
        case RDP_DT_U8:
        case RDP_DT_BOOL: {
            return (double)*pointer;
        }
        case RDP_DT_UNKNOWN:
        default:
            return 0.0;
    }
}

static void rdp_set_bit(uint64_t *bits, size_t index) {
    bits[index >> 6] |= UINT64_C(1) << (index & 63u);
}

static int rdp_is_nan(double value) {
    return value != value;
}

#define RDP_NO_PIVOT SIZE_MAX

static inline double rdp_load_f64(const rdp_array *array, size_t index) {
    double value;
    const unsigned char *pointer =
        array->data + (ptrdiff_t)index * array->stride;
    memcpy(&value, pointer, sizeof(value));
    return value;
}

static int rdp_find_split_f64(const rdp_array *timestamps,
                              const rdp_array *values,
                              size_t lo,
                              size_t hi,
                              double tolerance,
                              size_t *pivot) {
    double t0 = rdp_load_f64(timestamps, lo);
    double t1 = rdp_load_f64(timestamps, hi);
    double y0 = rdp_load_f64(values, lo);
    double y1 = rdp_load_f64(values, hi);
    double dt = t1 - t0;
    double dy = y1 - y0;
    double denominator = hypot(dt, dy);

    size_t best = RDP_NO_PIVOT;
    double best_metric = -1.0;

    if (denominator == 0.0) {
        for (size_t i = lo + 1; i < hi; ++i) {
#ifdef RDP_PROFILE
            ++rdp_profile_scanned_candidates;
#endif
            double metric = hypot(rdp_load_f64(timestamps, i) - t0,
                                  rdp_load_f64(values, i) - y0);
            if (metric > best_metric) {
                best_metric = metric;
                best = i;
            }
        }
        if (best != RDP_NO_PIVOT && best_metric > tolerance) {
#ifdef RDP_PROFILE
            ++rdp_profile_split_segments;
#endif
            *pivot = best;
            return 1;
        }
        return 0;
    }

    for (size_t i = lo + 1; i < hi; ++i) {
#ifdef RDP_PROFILE
        ++rdp_profile_scanned_candidates;
#endif
        double ti = rdp_load_f64(timestamps, i);
        double yi = rdp_load_f64(values, i);
        double cross = dy * ti - dt * yi + t1 * y0 - y1 * t0;
        double metric = fabs(cross);
        if (metric > best_metric) {
            best_metric = metric;
            best = i;
        }
    }

    if (best == RDP_NO_PIVOT) {
        return 0;
    }
    if (best_metric / denominator > tolerance) {
#ifdef RDP_PROFILE
        ++rdp_profile_split_segments;
#endif
        *pivot = best;
        return 1;
    }
    return 0;
}

#ifdef RDP_PROFILE
uint64_t rdp_profile_segments = 0;
uint64_t rdp_profile_scanned_candidates = 0;
uint64_t rdp_profile_split_segments = 0;

void rdp_profile_reset(void) {
    rdp_profile_segments = 0;
    rdp_profile_scanned_candidates = 0;
    rdp_profile_split_segments = 0;
}
#endif

static int rdp_find_split(const rdp_array *timestamps,
                          const rdp_array *values,
                          size_t lo,
                          size_t hi,
                          double tolerance,
                          size_t *pivot) {
#ifdef RDP_PROFILE
    ++rdp_profile_segments;
#endif
    if (timestamps->dtype == RDP_DT_F64 && values->dtype == RDP_DT_F64 &&
        (timestamps->stride % (ptrdiff_t)sizeof(double)) == 0 &&
        (values->stride % (ptrdiff_t)sizeof(double)) == 0) {
        return rdp_find_split_f64(timestamps, values, lo, hi, tolerance,
                                  pivot);
    }
    double t0 = rdp_read_double(timestamps, lo);
    double t1 = rdp_read_double(timestamps, hi);
    double y0 = rdp_read_double(values, lo);
    double y1 = rdp_read_double(values, hi);
    double dt = t1 - t0;
    double dy = y1 - y0;
    double denominator = hypot(dt, dy);

    size_t best = RDP_NO_PIVOT;
    double best_metric = -1.0;

    if (denominator == 0.0) {
        /* Coincident endpoints define a zero-length segment.  Use distance
         * to the common endpoint; monotone timestamps make every interior
         * timestamp equal to t0 in this branch. */
        for (size_t i = lo + 1; i < hi; ++i) {
#ifdef RDP_PROFILE
            ++rdp_profile_scanned_candidates;
#endif
            double ti = rdp_read_double(timestamps, i);
            double yi = rdp_read_double(values, i);
            double metric = hypot(ti - t0, yi - y0);
            if (metric > best_metric) {
                best_metric = metric;
                best = i;
            }
        }
        if (best != RDP_NO_PIVOT && best_metric > tolerance) {
            *pivot = best;
            return 1;
        }
        return 0;
    }

    for (size_t i = lo + 1; i < hi; ++i) {
#ifdef RDP_PROFILE
        ++rdp_profile_scanned_candidates;
#endif
        double ti = rdp_read_double(timestamps, i);
        double yi = rdp_read_double(values, i);

        /* Same evaluation order as the compact Python/NumPy reference. */
        double cross = dy * ti - dt * yi + t1 * y0 - y1 * t0;
        double metric = fabs(cross);

        /* Strict comparison preserves the smallest index on exact ties. */
        if (metric > best_metric) {
            best_metric = metric;
            best = i;
        }
    }

    if (best == RDP_NO_PIVOT) {
        return 0;
    }

    double maximum_distance = best_metric / denominator;
    if (maximum_distance > tolerance) {
#ifdef RDP_PROFILE
        ++rdp_profile_split_segments;
#endif
        *pivot = best;
        return 1;
    }
    return 0;
}

typedef struct {
    size_t lo;
    size_t hi;
} rdp_interval;

static rdp_status rdp_push_interval(rdp_interval **stack,
                                    size_t *capacity,
                                    size_t *top,
                                    rdp_interval interval) {
    if (*top == *capacity) {
        size_t new_capacity = *capacity == 0 ? 32 : *capacity * 2;
        rdp_interval *new_stack =
            (rdp_interval *)realloc(*stack, new_capacity * sizeof(*new_stack));
        if (new_stack == NULL) {
            return RDP_E_NOMEM;
        }
        *stack = new_stack;
        *capacity = new_capacity;
    }
    (*stack)[(*top)++] = interval;
    return RDP_OK;
}

static rdp_status rdp_process_run(uint64_t *keep,
                                   const rdp_array *timestamps,
                                   const rdp_array *values,
                                   size_t run_lo,
                                   size_t run_hi,
                                   double tolerance) {
    rdp_interval *stack = NULL;
    size_t capacity = 0;
    size_t top = 0;
    size_t current_lo = run_lo;
    size_t current_hi = run_hi;
    rdp_status status = RDP_OK;

    for (;;) {
        size_t pivot = RDP_NO_PIVOT;
        int split = rdp_find_split(timestamps, values, current_lo, current_hi,
                                   tolerance, &pivot);
        if (split != 0) {
            rdp_set_bit(keep, pivot);

            size_t left_span = pivot - current_lo;
            size_t right_span = current_hi - pivot;

            /* Follow the larger child immediately and park the smaller one.
             * A parked child is at most half of its parent's span, keeping
             * scheduler storage logarithmic in the run length. */
            if (left_span >= right_span) {
                size_t old_hi = current_hi;
                current_hi = pivot;
                if (right_span >= 2) {
                    status = rdp_push_interval(
                        &stack, &capacity, &top,
                        (rdp_interval){pivot, old_hi});
                }
            } else {
                size_t old_lo = current_lo;
                current_lo = pivot;
                if (left_span >= 2) {
                    status = rdp_push_interval(
                        &stack, &capacity, &top,
                        (rdp_interval){old_lo, pivot});
                }
            }

            if (status != RDP_OK) {
                break;
            }
        } else if (top != 0) {
            rdp_interval next = stack[--top];
            current_lo = next.lo;
            current_hi = next.hi;
        } else {
            break;
        }
    }

    free(stack);
    return status;
}

rdp_status rdp_mark_keep(const rdp_array *timestamps,
                         const rdp_array *values,
                         double tolerance,
                         uint64_t **keep_out,
                         size_t *word_count_out) {
    if (timestamps == NULL || values == NULL || keep_out == NULL ||
        word_count_out == NULL) {
        return RDP_E_ARGUMENT;
    }
    if (timestamps->length != values->length) {
        return RDP_E_ARGUMENT;
    }
    if (!(tolerance >= 0.0)) {
        return RDP_E_ARGUMENT;
    }
    if (timestamps->dtype == RDP_DT_UNKNOWN ||
        values->dtype == RDP_DT_UNKNOWN) {
        return RDP_E_DTYPE;
    }

    *keep_out = NULL;
    *word_count_out = 0;

    size_t n = timestamps->length;
    if (n == 0) {
        return RDP_OK;
    }

    size_t word_count = (n + 63u) / 64u;
    uint64_t *keep = (uint64_t *)calloc(word_count, sizeof(*keep));
    if (keep == NULL) {
        return RDP_E_NOMEM;
    }

    size_t i = 0;
    while (i < n) {
        double timestamp = rdp_read_double(timestamps, i);
        double value = rdp_read_double(values, i);

        if (rdp_is_nan(timestamp) || rdp_is_nan(value)) {
            rdp_set_bit(keep, i);
            ++i;
            continue;
        }

        size_t run_lo = i;
        while (i < n) {
            double next_timestamp = rdp_read_double(timestamps, i);
            double next_value = rdp_read_double(values, i);
            if (rdp_is_nan(next_timestamp) || rdp_is_nan(next_value)) {
                break;
            }
            ++i;
        }
        size_t run_hi = i - 1;

        rdp_set_bit(keep, run_lo);
        rdp_set_bit(keep, run_hi);

        rdp_status status = rdp_process_run(keep, timestamps, values,
                                             run_lo, run_hi, tolerance);
        if (status != RDP_OK) {
            free(keep);
            return status;
        }
    }

    *keep_out = keep;
    *word_count_out = word_count;
    return RDP_OK;
}

size_t rdp_keep_count(const uint64_t *keep, size_t word_count) {
    size_t result_count = 0;
    for (size_t word = 0; word < word_count; ++word) {
        result_count += (size_t)RDP_POPCOUNT(keep[word]);
    }
    return result_count;
}

void rdp_keep_collect(const uint64_t *keep, size_t length,
                       int64_t *indices) {
    size_t output_position = 0;
    for (size_t index = 0; index < length; ++index) {
        if ((keep[index >> 6] & (UINT64_C(1) << (index & 63u))) != 0) {
            indices[output_position++] = (int64_t)index;
        }
    }
}

rdp_status rdp_decimate_indices(const rdp_array *timestamps,
                                const rdp_array *values,
                                double tolerance,
                                int64_t **indices,
                                size_t *count) {
    if (indices == NULL || count == NULL) {
        return RDP_E_ARGUMENT;
    }

    uint64_t *keep = NULL;
    size_t word_count = 0;
    rdp_status status = rdp_mark_keep(timestamps, values, tolerance,
                                     &keep, &word_count);
    if (status != RDP_OK) {
        *indices = NULL;
        *count = 0;
        return status;
    }

    size_t result_count = rdp_keep_count(keep, word_count);
    int64_t *result = NULL;
    if (result_count != 0) {
        result = (int64_t *)malloc(result_count * sizeof(*result));
        if (result == NULL) {
            free(keep);
            *indices = NULL;
            *count = 0;
            return RDP_E_NOMEM;
        }
        rdp_keep_collect(keep, timestamps->length, result);
    }

    free(keep);
    *indices = result;
    *count = result_count;
    return RDP_OK;
}
