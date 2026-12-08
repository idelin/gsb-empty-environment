"""Main entry-point alias for hosts that import ``main``."""

from waveform_decimator import (
    WaveformDecimator,
    decimate,
    decimate_indices,
    decimate_waveform,
    rdp_indices,
)


def main() -> int:
    """Run a tiny smoke check and print the selected indices."""
    import numpy as np

    timestamps = np.arange(6, dtype=np.float64)
    values = np.array([0.0, 1.0, 2.0, 2.0, 1.0, 0.0])
    indices = decimate_indices(timestamps, values, 0.5)
    print(indices.tolist())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
