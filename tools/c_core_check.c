#include "../waveform_decimator/rdp_core.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

static uint64_t splitmix64_state = 0x123456789abcdef0ULL;

static uint64_t splitmix64(void) {
    uint64_t z = (splitmix64_state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

static double random_double(void) {
    return (double)(splitmix64() >> 11) * (1.0 / 9007199254740992.0);
}

static int is_nan(double x) { return x != x; }

static void oracle_segment(const rdp_array *t, const rdp_array *y,
                           size_t lo, size_t hi, double tol,
                           unsigned char *keep) {
    if (hi - lo < 2) {
        return;
    }

    double t0 = rdp_read_double(t, lo);
    double t1 = rdp_read_double(t, hi);
    double y0 = rdp_read_double(y, lo);
    double y1 = rdp_read_double(y, hi);
    double dt = t1 - t0;
    double dy = y1 - y0;
    double denominator = hypot(dt, dy);

    size_t best = SIZE_MAX;
    double best_metric = -1.0;

    if (denominator == 0.0) {
        for (size_t i = lo + 1; i < hi; ++i) {
            double metric = hypot(rdp_read_double(t, i) - t0,
                                 rdp_read_double(y, i) - y0);
            if (metric > best_metric) {
                best_metric = metric;
                best = i;
            }
        }
        if (best != SIZE_MAX && best_metric > tol) {
            keep[best] = 1;
            oracle_segment(t, y, lo, best, tol, keep);
            oracle_segment(t, y, best, hi, tol, keep);
        }
        return;
    }

    for (size_t i = lo + 1; i < hi; ++i) {
        double ti = rdp_read_double(t, i);
        double yi = rdp_read_double(y, i);
        double cross = dy * ti - dt * yi + t1 * y0 - y1 * t0;
        double metric = fabs(cross);
        if (metric > best_metric) {
            best_metric = metric;
            best = i;
        }
    }

    if (best != SIZE_MAX && best_metric / denominator > tol) {
        keep[best] = 1;
        oracle_segment(t, y, lo, best, tol, keep);
        oracle_segment(t, y, best, hi, tol, keep);
    }
}

static void oracle_decimate(const rdp_array *t, const rdp_array *y,
                            double tol, unsigned char *keep) {
    size_t n = t->length;
    size_t i = 0;
    while (i < n) {
        if (is_nan(rdp_read_double(t, i)) || is_nan(rdp_read_double(y, i))) {
            keep[i] = 1;
            ++i;
            continue;
        }
        size_t lo = i;
        while (i < n) {
            if (is_nan(rdp_read_double(t, i)) ||
                is_nan(rdp_read_double(y, i))) {
                break;
            }
            ++i;
        }
        size_t hi = i - 1;
        keep[lo] = 1;
        keep[hi] = 1;
        oracle_segment(t, y, lo, hi, tol, keep);
    }
}

static void assert_indices(const int64_t *actual, size_t actual_count,
                           const unsigned char *keep, size_t n,
                           const char *label) {
    size_t expected_count = 0;
    for (size_t i = 0; i < n; ++i) {
        expected_count += keep[i];
    }
    if (actual_count != expected_count) {
        fprintf(stderr, "%s: count mismatch actual=%zu expected=%zu\n",
                label, actual_count, expected_count);
        exit(1);
    }
    size_t position = 0;
    for (size_t i = 0; i < n; ++i) {
        if (!keep[i]) {
            continue;
        }
        if (position >= actual_count || actual[position] != (int64_t)i) {
            fprintf(stderr, "%s: index mismatch at output %zu\n", label,
                    position);
            exit(1);
        }
        if (position > 0 && actual[position - 1] >= actual[position]) {
            fprintf(stderr, "%s: output is not sorted\n", label);
            exit(1);
        }
        ++position;
    }
}

static rdp_array make_array(const double *values, size_t n) {
    rdp_array array = {
        (const unsigned char *)values,
        (ptrdiff_t)sizeof(double),
        n,
        RDP_DT_F64,
    };
    return array;
}

static void check_known_cases(void) {
    {
        double t[] = {0, 1, 2, 3};
        double y[] = {0, 1, 1, 0};
        rdp_array ta = make_array(t, 4);
        rdp_array ya = make_array(y, 4);
        int64_t *indices = NULL;
        size_t count = 0;
        if (rdp_decimate_indices(&ta, &ya, 0.5, &indices, &count) != RDP_OK) {
            fprintf(stderr, "tie case failed\n");
            exit(1);
        }
        int64_t expected[] = {0, 1, 3};
        if (count != 3 || memcmp(indices, expected, sizeof(expected)) != 0) {
            fprintf(stderr, "tie case got count=%zu", count);
            for (size_t i = 0; i < count; ++i) fprintf(stderr, " %lld", (long long)indices[i]);
            fprintf(stderr, "\n");
            exit(1);
        }
        free(indices);
    }

    {
        double t[] = {0, 1, 2, 3};
        double y[] = {0, 1, 2, 3};
        rdp_array ta = make_array(t, 4);
        rdp_array ya = make_array(y, 4);
        int64_t *indices = NULL;
        size_t count = 0;
        if (rdp_decimate_indices(&ta, &ya, 0.0, &indices, &count) != RDP_OK ||
            count != 2 || indices[0] != 0 || indices[1] != 3) {
            fprintf(stderr, "collinear case failed count=%zu\n", count);
            exit(1);
        }
        free(indices);
    }

    {
        double t[] = {0, 0, 0};
        double y[] = {0, 10, 20};
        rdp_array ta = make_array(t, 3);
        rdp_array ya = make_array(y, 3);
        int64_t *indices = NULL;
        size_t count = 0;
        if (rdp_decimate_indices(&ta, &ya, 0.0, &indices, &count) != RDP_OK ||
            count != 2 || indices[0] != 0 || indices[1] != 2) {
            fprintf(stderr, "duplicate timestamp vertical case failed\n");
            exit(1);
        }
        free(indices);
    }

    {
        double t[] = {0, 0, 0};
        double y[] = {0, 10, 0};
        rdp_array ta = make_array(t, 3);
        rdp_array ya = make_array(y, 3);
        int64_t *indices = NULL;
        size_t count = 0;
        if (rdp_decimate_indices(&ta, &ya, 1.0, &indices, &count) != RDP_OK ||
            count != 3 || indices[1] != 1) {
            fprintf(stderr, "coincident endpoint case failed count=%zu\n", count);
            exit(1);
        }
        free(indices);
    }

    {
        double t[] = {0, 1, 2, 3, 4};
        double y[] = {0, 10, NAN, 10, 0};
        rdp_array ta = make_array(t, 5);
        rdp_array ya = make_array(y, 5);
        int64_t *indices = NULL;
        size_t count = 0;
        if (rdp_decimate_indices(&ta, &ya, 1000.0, &indices, &count) != RDP_OK ||
            count != 5) {
            fprintf(stderr, "NaN isolation case failed count=%zu\n", count);
            exit(1);
        }
        for (size_t i = 0; i < count; ++i) {
            if (indices[i] != (int64_t)i) {
                fprintf(stderr, "NaN isolation order failed\n");
                exit(1);
            }
        }
        free(indices);
    }

    {
        /* Every logical element is stored at stride 2 in a larger buffer. */
        double t_storage[16] = {0, 99, 1, 99, 2, 99, 3, 99, 4, 99,
                                 5, 99, 6, 99, 7, 99};
        double y_storage[16] = {0, 99, 1, 99, 0, 99, 1, 99, 0, 99,
                                 1, 99, 0, 99, 1, 99};
        rdp_array ta = {(const unsigned char *)t_storage, 2 * (ptrdiff_t)sizeof(double),
                         8, RDP_DT_F64};
        rdp_array ya = {(const unsigned char *)y_storage, 2 * (ptrdiff_t)sizeof(double),
                         8, RDP_DT_F64};
        int64_t *strided = NULL;
        size_t strided_count = 0;
        if (rdp_decimate_indices(&ta, &ya, 0.25, &strided, &strided_count) != RDP_OK) {
            fprintf(stderr, "strided case failed\n");
            exit(1);
        }

        double t_contiguous[8], y_contiguous[8];
        for (size_t i = 0; i < 8; ++i) {
            t_contiguous[i] = t_storage[2 * i];
            y_contiguous[i] = y_storage[2 * i];
        }
        rdp_array tc = make_array(t_contiguous, 8);
        rdp_array yc = make_array(y_contiguous, 8);
        int64_t *contiguous = NULL;
        size_t contiguous_count = 0;
        if (rdp_decimate_indices(&tc, &yc, 0.25, &contiguous, &contiguous_count) != RDP_OK ||
            strided_count != contiguous_count ||
            memcmp(strided, contiguous, strided_count * sizeof(int64_t)) != 0) {
            fprintf(stderr, "strided/contiguous mismatch\n");
            exit(1);
        }
        free(strided);
        free(contiguous);
    }

    puts("known boundary cases: OK");
}

static void check_random_oracle(void) {
    for (unsigned trial = 0; trial < 2000; ++trial) {
        size_t n = 1 + (size_t)(random_double() * 250.0);
        double *t = malloc(n * sizeof(double));
        double *y = malloc(n * sizeof(double));
        if (t == NULL || y == NULL) {
            fprintf(stderr, "out of memory\n");
            exit(1);
        }

        double current_t = 0.0;
        for (size_t i = 0; i < n; ++i) {
            current_t += random_double() * 2.0;
            if (trial % 7 == 0 && i > 0 && random_double() < 0.35) {
                t[i] = t[i - 1];
            } else {
                t[i] = current_t;
            }
            y[i] = (random_double() * 2.0 - 1.0) * 100.0;
            if (trial % 11 == 0 && random_double() < 0.08) {
                y[i] = NAN;
            }
        }

        double tolerance = random_double() * 5.0;
        if (trial % 5 == 0) {
            tolerance = 0.0;
        }

        rdp_array ta = make_array(t, n);
        rdp_array ya = make_array(y, n);
        int64_t *actual = NULL;
        size_t actual_count = 0;
        rdp_status status = rdp_decimate_indices(&ta, &ya, tolerance,
                                                 &actual, &actual_count);
        if (status != RDP_OK) {
            fprintf(stderr, "random trial %u core status %d\n", trial, status);
            exit(1);
        }

        unsigned char *keep = calloc(n, 1);
        oracle_decimate(&ta, &ya, tolerance, keep);
        assert_indices(actual, actual_count, keep, n, "random oracle");

        free(actual);
        free(keep);
        free(t);
        free(y);
    }
    puts("random oracle cases: OK (2000 trials)");
}

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void run_benchmark(void) {
    const size_t n = 5000000;
    double *t = malloc(n * sizeof(double));
    double *y = malloc(n * sizeof(double));
    if (t == NULL || y == NULL) {
        fprintf(stderr, "benchmark allocation failed\n");
        exit(1);
    }

    for (size_t i = 0; i < n; ++i) {
        t[i] = (double)i * 0.001;
        y[i] = sin((double)i / 47.0) +
               0.35 * sin((double)i / 7.3) +
               0.02 * sin((double)i / 1.7);
    }

    rdp_array ta = make_array(t, n);
    rdp_array ya = make_array(y, n);
    int64_t *indices = NULL;
    size_t count = 0;

#ifdef RDP_PROFILE
    rdp_profile_reset();
#endif
    double start = now_seconds();
    rdp_status status = rdp_decimate_indices(&ta, &ya, 0.02, &indices, &count);
    double elapsed = now_seconds() - start;
    if (status != RDP_OK) {
        fprintf(stderr, "benchmark status %d\n", status);
        exit(1);
    }

    struct rusage usage;
    getrusage(RUSAGE_SELF, &usage);
    double input_mb = (double)(2 * n * sizeof(double)) / (1024.0 * 1024.0);
    double rss_mb = (double)usage.ru_maxrss / (1024.0 * 1024.0);
    printf("benchmark n=%zu selected=%zu elapsed=%.4fs throughput=%.1fM points/s\n",
           n, count, elapsed, (double)n / elapsed / 1e6);
#ifdef RDP_PROFILE
    printf("profile segments=%llu candidates=%llu splits=%llu candidate/input=%.2f\n",
           (unsigned long long)rdp_profile_segments,
           (unsigned long long)rdp_profile_scanned_candidates,
           (unsigned long long)rdp_profile_split_segments,
           (double)rdp_profile_scanned_candidates / (double)n);
#endif
    printf("input=%.1fMiB maxRSS=%.1fMiB ru_maxrss=%ld\n",
           input_mb, rss_mb, (long)usage.ru_maxrss);
    free(indices);
    free(t);
    free(y);
}

int main(int argc, char **argv) {
    check_known_cases();
    check_random_oracle();
    if (argc > 1 && strcmp(argv[1], "bench") == 0) {
        run_benchmark();
    }
    puts("C core checks: OK");
    return 0;
}
