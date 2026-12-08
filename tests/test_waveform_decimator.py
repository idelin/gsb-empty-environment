import math

import numpy as np
import pytest

import waveform_decimator as wd
from waveform_decimator import _core


def test_empty_single_and_two_points():
    empty = wd.decimate_indices(np.array([], dtype=np.float64),
                                 np.array([], dtype=np.float64), 0.0)
    assert empty.dtype == np.int64
    assert empty.tolist() == []

    one = wd.decimate_indices(np.array([1.0]), np.array([2.0]), 0.0)
    assert one.tolist() == [0]

    two = wd.decimate_indices(np.array([0.0, 1.0]),
                              np.array([0.0, 1.0]), 0.0)
    assert two.tolist() == [0, 1]


def test_tie_keeps_smaller_index():
    t = np.arange(4, dtype=np.float64)
    y = np.array([0.0, 1.0, 1.0, 0.0])
    assert wd.decimate_indices(t, y, 0.5).tolist() == [0, 1, 3]
    assert wd.decimate_indices(t, y, 0.0).tolist() == [0, 1, 2, 3]


def test_collinear_sequence_only_keeps_endpoints():
    t = np.arange(101, dtype=np.float64)
    y = 2.0 * t + 1.0
    for tolerance in (0.0, 1e-12, 1e-6):
        assert wd.decimate_indices(t, y, tolerance).tolist() == [0, 100]

    rounded_t = np.linspace(0.0, 10.0, 101)
    rounded_y = 2.5 * rounded_t - 7.0
    assert wd.decimate_indices(rounded_t, rounded_y, 1e-9).tolist() == [0, 100]


def test_duplicate_timestamps_vertical_segment():
    t = np.array([0.0, 0.0, 0.0, 1.0, 1.0])
    y = np.array([0.0, 10.0, 20.0, 0.0, 5.0])
    indices = wd.decimate_indices(t, y, 0.0)
    # The repeated-timestamp group is handled through the same perpendicular
    # formula; its extreme observation becomes a split, while the interior
    # vertical-collinear sample is not selected.
    assert indices.tolist() == [0, 2, 3, 4]

    coarse = wd.decimate_indices(t, y, 4.0)
    assert coarse.tolist() == [0, 4]


def test_coincident_endpoint_singularity_is_handled():
    t = np.array([0.0, 0.0, 0.0])
    y = np.array([0.0, 10.0, 0.0])
    assert wd.decimate_indices(t, y, 1.0).tolist() == [0, 1, 2]
    assert wd.decimate_indices(t, y, 20.0).tolist() == [0, 2]


def test_nan_values_are_isolated_and_retained():
    t = np.arange(7, dtype=np.float64)
    y = np.array([0.0, 10.0, np.nan, 10.0, 0.0, 5.0, 5.0])
    indices = wd.decimate_indices(t, y, 1000.0)
    # The NaN sample is a mandatory separator.  Each finite run is still
    # thinned by the tolerance, so the four-point right run keeps endpoints.
    assert indices.tolist() == [0, 1, 2, 3, 6]
    assert np.isnan(y[indices]).any()
    assert _core.reference_decimate_indices(t, y, 1000).tolist() == [0, 1, 2, 3, 6]


def test_nan_splits_long_finite_runs():
    rng = np.random.default_rng(42)
    t = np.arange(20, dtype=np.float64)
    y = rng.normal(size=20)
    y[10] = np.nan
    indices = wd.decimate_indices(t, y, 0.0)
    assert 10 in indices.tolist()
    assert np.all(np.diff(indices) > 0)
    assert indices.dtype == np.int64


def test_strided_views_match_contiguous():
    rng = np.random.default_rng(7)
    source_t = rng.uniform(0.0, 100.0, size=20_000)
    source_y = np.sin(source_t / 3.0) + rng.normal(scale=0.05, size=20_000)

    strided_t = source_t[::2]
    strided_y = source_y[::2]
    assert not strided_t.flags.c_contiguous
    assert strided_t.strides[0] == 16

    strided_result = wd.decimate_indices(strided_t, strided_y, 0.02)
    contiguous_result = wd.decimate_indices(
        np.ascontiguousarray(strided_t), np.ascontiguousarray(strided_y), 0.02)
    np.testing.assert_array_equal(strided_result, contiguous_result)

    python_result = _core.reference_decimate_indices(
        strided_t, strided_y, 0.02)
    np.testing.assert_array_equal(strided_result, python_result)


@pytest.mark.parametrize("dtype", [np.float32, np.float64, np.int32, np.int64])
def test_numeric_dtypes_and_strides(dtype):
    t = np.arange(100, dtype=dtype)
    y = np.sin(np.arange(100, dtype=np.float64) / 5.0).astype(
        np.float32 if dtype == np.float32 else np.float64)
    result = wd.decimate_indices(t, y, 0.1)
    assert result.dtype == np.int64
    assert result[0] == 0
    assert result[-1] == 99
    np.testing.assert_array_equal(
        result, _core.reference_decimate_indices(t, y, 0.1))


def test_random_contract_matches_pure_python_oracle():
    rng = np.random.default_rng(20261209)
    for trial in range(120):
        n = int(rng.integers(1, 260))
        increments = rng.random(n) * 2.0
        t = np.cumsum(increments)
        duplicate_mask = rng.random(n) < 0.25
        if n > 1:
            t[1:][duplicate_mask[1:]] = t[:-1][duplicate_mask[1:]]
        y = rng.normal(scale=100.0, size=n)
        if trial % 11 == 0:
            y[rng.integers(0, n, size=max(1, n // 20))] = np.nan
        tolerance = 0.0 if trial % 5 == 0 else float(rng.random() * 5.0)

        actual = wd.decimate_indices(t, y, tolerance)
        expected = _core.reference_decimate_indices(t, y, tolerance)
        np.testing.assert_array_equal(actual, expected, err_msg=f"trial {trial}")
        assert np.all(np.diff(actual) > 0)


def test_native_backend_matches_python_when_built():
    if not wd.native_available():
        pytest.skip("native extension is not built in this checkout")

    t = np.linspace(0.0, 20.0, 5000)
    y = np.sin(t) + 0.1 * np.sin(7.0 * t)
    native = wd.decimate_indices(t, y, 0.03, backend="native")
    python = wd.decimate_indices(t, y, 0.03, backend="python")
    np.testing.assert_array_equal(native, python)


def test_invalid_arguments():
    t = np.arange(3)
    y = np.arange(3, dtype=float)
    with pytest.raises(ValueError):
        wd.decimate_indices(t, y[:2], 0.0)
    with pytest.raises(ValueError):
        wd.decimate_indices(t, y, -0.1)
    with pytest.raises(ValueError):
        wd.decimate_indices(t, y, math.nan)
    with pytest.raises(ValueError):
        wd.decimate_indices(t, y, 0.0, backend="bogus")


def test_waveform_result_and_aliases():
    t = np.array([0.0, 1.0, 2.0, 3.0])
    y = np.array([0.0, 1.0, 1.0, 0.0])
    indices = wd.rdp_indices(t, y, 0.5)
    np.testing.assert_array_equal(indices, [0, 1, 3])
    np.testing.assert_array_equal(
        wd.decimate_indices(t, y, epsilon=0.5), indices)
    np.testing.assert_array_equal(
        wd.decimate_indices(t, y, tol=0.5), indices)

    selected_t, selected_y, selected_i = wd.decimate_waveform(
        t, y, 0.5, return_arrays=True)
    np.testing.assert_array_equal(selected_i, indices)
    np.testing.assert_array_equal(selected_t, t[indices])
    np.testing.assert_array_equal(selected_y, y[indices])

    decimator = wd.WaveformDecimator(0.5)
    np.testing.assert_array_equal(decimator(t, y), indices)

    points = np.column_stack([t, y])
    np.testing.assert_array_equal(wd.decimate_points(points, 0.5), indices)
