"""Minimal usage example for the vibramp module."""

import numpy as np

from vibramp import locate_anomaly, matrix_profile

rng = np.random.default_rng(0)
series = rng.standard_normal(20_000)
series[9_000:9_128] += 6.0  # injected anomalous sub-segment

result = matrix_profile(series, window=128)
print("distance profile shape:", result["distances"].shape)
print("nearest neighbour indices:", result["neighbours"][:5])
print("most anomalous window starts at:", result["anomaly_index"])
print("convenience helper:", locate_anomaly(series, 128))

# Multi-channel input (length, channels).
multi = rng.standard_normal((20_000, 4))
multi_result = matrix_profile(multi, window=128, return_all=True)
print("channels processed:", len(multi_result["channels"]))
