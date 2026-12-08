#define RDP_PROFILE
#include "../waveform_decimator/rdp_core.c"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void run_mode(const char *name, double *timestamps, double *values,
                     size_t n, double tolerance) {
    rdp_array timestamp_array = {
        (const unsigned char *)timestamps,
        (ptrdiff_t)sizeof(double), n, RDP_DT_F64};
    rdp_array value_array = {
        (const unsigned char *)values,
        (ptrdiff_t)sizeof(double), n, RDP_DT_F64};

    int64_t *indices = NULL;
    size_t count = 0;
    rdp_profile_reset();
    double start = now_seconds();
    rdp_status status = rdp_decimate_indices(&timestamp_array, &value_array,
                                              tolerance, &indices, &count);
    double elapsed = now_seconds() - start;

    printf("%-18s n=%zu tol=%g selected=%zu segments=%llu candidates=%llu "
           "passes=%.1f time=%.3fs throughput=%.2fM/s status=%d\n",
           name, n, tolerance, count,
           (unsigned long long)rdp_profile_segments,
           (unsigned long long)rdp_profile_scanned_candidates,
           (double)rdp_profile_scanned_candidates / (double)n,
           elapsed, (double)n / elapsed / 1e6, status);
    free(indices);
}

int main(void) {
    const size_t n = 5000000;
    double *timestamps = malloc(n * sizeof(double));
    double *values = malloc(n * sizeof(double));
    if (timestamps == NULL || values == NULL) {
        return 1;
    }

    for (size_t i = 0; i < n; ++i) {
        timestamps[i] = (double)i * 0.001;
        double phase = (double)i / (double)n;
        values[i] = sin(phase * 2.0 * M_PI * 120.0);
    }
    run_mode("smooth120", timestamps, values, n, 1e-3);

    for (size_t i = 0; i < n; ++i) {
        timestamps[i] = (double)i * 0.001;
        double phase = (double)i / (double)n;
        values[i] = sin(phase * 2.0 * M_PI * 120.0) +
                    0.02 * sin(phase * 2.0 * M_PI * 2000.0);
    }
    run_mode("smooth+hf", timestamps, values, n, 1e-3);

    for (size_t i = 0; i < n; ++i) {
        timestamps[i] = (double)i;
        values[i] = sin((double)i / 5000.0) * 10.0 +
                    sin((double)i / 137.0) * 0.2;
    }
    run_mode("sensor-mix", timestamps, values, n, 0.01);

    for (size_t i = 0; i < n; ++i) {
        timestamps[i] = (double)i;
        values[i] = (double)(i % 1000) / 1000.0;
    }
    run_mode("sawtooth", timestamps, values, n, 0.01);

    for (size_t i = 0; i < n; ++i) {
        timestamps[i] = (double)i;
        values[i] = 0.5 * timestamps[i] + 1.0;
    }
    run_mode("collinear", timestamps, values, n, 0.0);

    for (size_t i = 0; i < n; ++i) {
        timestamps[i] = (double)i;
        values[i] = sin((double)i / 47.0) +
                    0.35 * sin((double)i / 7.3) +
                    0.02 * sin((double)i / 1.7);
    }
    run_mode("complex", timestamps, values, n, 0.02);

    free(timestamps);
    free(values);
    return 0;
}
