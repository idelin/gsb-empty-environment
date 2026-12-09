"""Numerically stable autocorrelation diagnostics for streaming time series.

The public entry points are :func:`diagnose_series`,
:class:`ChainDiagnostics`, :class:`MultiChainDiagnostics`,
:func:`autocorrelation_function`, and :func:`merge_diagnostics`.

The long-run variance is not formed by directly summing a truncated lag
covariance sequence.  For a Bartlett kernel with window length ``M``, the
kernel quadratic form is factorized into a sum of squared sliding-window
sums.  That makes the estimator a finite sum of squares and therefore
non-negative even for periodic or strongly alternating correlations.
The same factorization is evaluated with rolling sums in linear time.
"""

from __future__ import annotations

import math
from dataclasses import asdict, dataclass
from typing import Any, Iterable, Sequence

__all__ = [
    "DEFAULT_ACF_LAGS",
    "DEFAULT_STREAM_MAX_LAG",
    "DiagnosticResult",
    "ChainDiagnostics",
    "AutocorrelationDiagnostics",
    "StreamingAutocorrelation",
    "StreamingAutocorrelationEstimator",
    "MultiChainDiagnostics",
    "automatic_max_lag",
    "autocorrelation_function",
    "compute_autocorrelation",
    "diagnose_series",
    "analyze_series",
    "compute_diagnostics",
    "estimate_diagnostics",
    "diagnose_chains",
    "merge_diagnostics",
    "merge_chain_reports",
    "merge_chain_diagnostics",
    "merge_chains",
]

DEFAULT_ACF_LAGS = 16
DEFAULT_STREAM_MAX_LAG = 1023
MIN_SHORT_SAMPLES = 4


def _coerce_finite(value: Any) -> tuple[float | None, str]:
    try:
        converted = float(value)
    except (TypeError, ValueError, OverflowError):
        return None, "non_numeric"
    if not math.isfinite(converted):
        return None, "non_finite"
    return converted, ""


def automatic_max_lag(sample_count: int) -> int:
    """Return a size-aware Bartlett truncation lag for a complete sequence."""
    if not isinstance(sample_count, int) or isinstance(sample_count, bool):
        raise TypeError("sample_count must be an integer")
    if sample_count < 0:
        raise ValueError("sample_count must be non-negative")
    if sample_count <= 1:
        return 0

    window_length = 4 * math.isqrt(sample_count)
    window_length = max(64, min(2048, window_length))
    window_length = min(window_length, sample_count)
    return window_length - 1


def _is_indexed_sequence(values: Any) -> bool:
    return (
        hasattr(values, "__len__")
        and hasattr(values, "__getitem__")
        and not isinstance(values, (str, bytes, bytearray))
    )


def _automatic_max_lag_for_values(values: Any) -> int:
    """Choose a conservative bandwidth from length and lag-one strength."""
    if not _is_indexed_sequence(values):
        return DEFAULT_STREAM_MAX_LAG

    try:
        sample_count = len(values)
    except TypeError:
        return DEFAULT_STREAM_MAX_LAG

    if sample_count <= MIN_SHORT_SAMPLES:
        return automatic_max_lag(sample_count)

    acf = autocorrelation_function(values, max_lag=1)
    lag_one = acf[1] if len(acf) > 1 else 0.0
    if not math.isfinite(lag_one):
        lag_one = 0.0

    noise_floor = min(0.5, max(0.05, 5.0 / math.sqrt(sample_count)))
    if abs(lag_one) < noise_floor:
        window_length = max(16, min(128, math.isqrt(sample_count)))
    else:
        correlation_scale = 1.0 / max(1e-6, 1.0 - abs(lag_one))
        window_length = int(round(8.0 * correlation_scale))
        window_length = max(
            64,
            min(2048, window_length, max(1, sample_count // 4)),
        )

    window_length = max(1, min(window_length, sample_count))
    return window_length - 1


class _WelfordCenter:
    __slots__ = ("count", "mean", "sum_squares")

    def __init__(self) -> None:
        self.count = 0
        self.mean = 0.0
        self.sum_squares = 0.0

    def add(self, value: float) -> None:
        self.count += 1
        delta = value - self.mean
        self.mean += delta / self.count
        delta_after = value - self.mean
        self.sum_squares += delta * delta_after


class _LagCovarianceAccumulator:
    """Accumulate stable anchored lag cross-products and correction sums."""

    __slots__ = (
        "max_lag",
        "ring_size",
        "mask",
        "ring",
        "products",
        "left_sums",
        "right_sums",
    )

    def __init__(self, max_lag: int) -> None:
        self.max_lag = max_lag
        self.ring_size = 1 << max_lag.bit_length()
        self.mask = self.ring_size - 1
        self.ring = [0.0] * self.ring_size
        self.products = [0.0] * (max_lag + 1)
        self.left_sums = [0.0] * (max_lag + 1)
        self.right_sums = [0.0] * (max_lag + 1)

    def add(self, anchored_value: float, index: int) -> None:
        ring = self.ring
        mask = self.mask
        products = self.products
        left_sums = self.left_sums
        right_sums = self.right_sums

        for lag in range(1, self.max_lag + 1):
            if index < lag:
                break
            previous = ring[(index - lag) & mask]
            products[lag] += previous * anchored_value
            left_sums[lag] += previous
            right_sums[lag] += anchored_value

        ring[index & mask] = anchored_value

    def covariances(
        self, sample_count: int, anchored_mean: float, centered_sum_squares: float
    ) -> list[float]:
        result = [centered_sum_squares]
        for lag in range(1, self.max_lag + 1):
            if lag >= sample_count:
                result.append(0.0)
                continue

            correction_center_sum = anchored_mean * (
                self.left_sums[lag] + self.right_sums[lag]
            )
            covariance = math.fsum(
                (
                    self.products[lag],
                    -correction_center_sum,
                    (sample_count - lag) * anchored_mean * anchored_mean,
                )
            )
            if not math.isfinite(covariance):
                covariance = 0.0
            result.append(covariance)
        return result


class _BartlettWindowAccumulator:
    """Streaming factorization of a non-negative Bartlett quadratic form."""

    __slots__ = (
        "window_length",
        "ring",
        "window_sum",
        "square_sum",
        "length_weighted_sum",
        "length_square_sum",
    )

    def __init__(self, window_length: int) -> None:
        if not isinstance(window_length, int) or isinstance(window_length, bool):
            raise TypeError("window_length must be an integer")
        if window_length < 1:
            raise ValueError("window_length must be positive")

        self.window_length = window_length
        self.ring = [0.0] * window_length
        self.window_sum = 0.0
        self.square_sum = 0.0
        self.length_weighted_sum = 0.0
        self.length_square_sum = 0

    def add(self, anchored_value: float, index: int) -> None:
        length = self.window_length
        ring = self.ring

        if index < length:
            self.window_sum += anchored_value
            ring[index] = anchored_value
            window_sum = self.window_sum
            window_length = index + 1
        else:
            slot = index % length
            previous = ring[slot]
            window_sum = self.window_sum + anchored_value - previous
            self.window_sum = window_sum
            ring[slot] = anchored_value
            window_length = length

        self.square_sum += window_sum * window_sum
        self.length_weighted_sum += window_length * window_sum
        self.length_square_sum += window_length * window_length

    def quadratic(self, sample_count: int, anchored_mean: float) -> float:
        length = self.window_length
        ring = self.ring
        window_sum = self.window_sum

        extra_square_sum = 0.0
        extra_length_weighted_sum = 0.0
        extra_length_square_sum = 0

        def emit_window(sum_value: float, window_length: int) -> None:
            nonlocal extra_square_sum, extra_length_weighted_sum, extra_length_square_sum
            extra_square_sum += sum_value * sum_value
            extra_length_weighted_sum += window_length * sum_value
            extra_length_square_sum += window_length * window_length

        if sample_count < length:
            for _ in range(length - sample_count):
                emit_window(window_sum, sample_count)

            suffix_sum = 0.0
            for window_length in range(1, sample_count):
                suffix_sum += ring[sample_count - window_length]
                emit_window(suffix_sum, window_length)
        else:
            suffix_sum = 0.0
            for window_length in range(1, length):
                suffix_sum += ring[(sample_count - window_length) % length]
                emit_window(suffix_sum, window_length)

        total_square_sum = self.square_sum + extra_square_sum
        total_length_weighted_sum = (
            self.length_weighted_sum + extra_length_weighted_sum
        )
        total_length_square_sum = (
            self.length_square_sum + extra_length_square_sum
        )

        centered_window_squares = math.fsum(
            (
                total_square_sum,
                -2.0 * anchored_mean * total_length_weighted_sum,
                anchored_mean
                * anchored_mean
                * float(total_length_square_sum),
            )
        )
        return centered_window_squares / length


@dataclass(frozen=True)
class DiagnosticResult:
    """Immutable diagnostic snapshot for one chain or a merged chain set."""

    n: int
    mean: float
    variance: float
    long_run_variance: float
    autocorrelation_time: float
    effective_sample_size: float
    acf: tuple[float, ...] = ()
    max_lag: int = 0
    window_length: int = 1
    chain_id: str | None = None
    status: str = "ok"
    reasons: tuple[str, ...] = ()
    degraded: bool = False
    sum_squares: float = 0.0
    kernel_quadratic: float = 0.0
    acf_covariances: tuple[float, ...] = ()
    pooled_variance: float = 0.0

    @property
    def tau(self) -> float:
        return self.autocorrelation_time

    @property
    def ess(self) -> float:
        return self.effective_sample_size

    @property
    def lrv(self) -> float:
        return self.long_run_variance

    @property
    def autocorr_time(self) -> float:
        return self.autocorrelation_time

    @property
    def integrated_autocorrelation_time(self) -> float:
        return self.autocorrelation_time

    @property
    def effective_n(self) -> float:
        return self.effective_sample_size

    @property
    def valid(self) -> bool:
        return self.status == "ok" and not self.degraded

    def to_dict(self) -> dict[str, Any]:
        return asdict(self)


class ChainDiagnostics:
    """Streaming single-chain accumulator with bounded working memory.

    Parameters
    ----------
    max_lag:
        Maximum Bartlett lag ``K``.  The kernel window length is ``K + 1``.
        The long-run quadratic form remains linear in ``n`` for any ``K``
        because of the sliding-window factorization.
    acf_lags:
        Number of ordinary ACF lags to retain in :attr:`DiagnosticResult.acf`.
    chain_id:
        Optional identifier carried into merged reports.
    """

    def __init__(
        self,
        max_lag: int | None = DEFAULT_STREAM_MAX_LAG,
        *,
        acf_lags: int = DEFAULT_ACF_LAGS,
        chain_id: str | None = None,
    ) -> None:
        if max_lag is None:
            max_lag = DEFAULT_STREAM_MAX_LAG
        self._validate_non_negative_int(max_lag, "max_lag")
        self._validate_non_negative_int(acf_lags, "acf_lags")

        self.max_lag = max_lag
        self.window_length = max_lag + 1
        self.acf_lags = acf_lags
        self.chain_id = chain_id

        self._anchor: float | None = None
        self._index = 0
        self._observed = 0
        self._invalid = False
        self._reason = ""

        self._center = _WelfordCenter()
        self._kernel = _BartlettWindowAccumulator(self.window_length)
        self._acf = _LagCovarianceAccumulator(acf_lags)

    @staticmethod
    def _validate_non_negative_int(value: int, name: str) -> None:
        if isinstance(value, bool) or not isinstance(value, int):
            raise TypeError(f"{name} must be an integer")
        if value < 0:
            raise ValueError(f"{name} must be non-negative")

    def add_value(self, value: Any) -> "ChainDiagnostics":
        """Ingest one sample.  Non-finite input permanently marks the chain."""
        self._observed += 1
        if self._invalid:
            return self

        finite_value, reason = _coerce_finite(value)
        if finite_value is None:
            self._invalid = True
            self._reason = reason
            return self

        self._ingest_finite(finite_value)
        return self

    def add_chunk(self, chunk: Iterable[Any]) -> "ChainDiagnostics":
        """Ingest an iterable chunk without storing the chunk in this object."""
        if self._invalid:
            return self

        try:
            iterator = iter(chunk)
        except TypeError:
            self._invalid = True
            self._reason = "non_iterable_chunk"
            return self

        while True:
            try:
                value = next(iterator)
            except StopIteration:
                break
            except Exception:
                self._invalid = True
                self._reason = "chunk_iteration_error"
                break
            self.add_value(value)

        return self

    def add(self, chunk: Iterable[Any] | Any) -> "ChainDiagnostics":
        """Convenience alias that accepts one value or an iterable chunk."""
        if isinstance(chunk, (str, bytes, bytearray)) or not hasattr(chunk, "__iter__"):
            return self.add_value(chunk)
        return self.add_chunk(chunk)

    def update(self, value: Any) -> "ChainDiagnostics":
        return self.add_value(value)

    def push(self, value: Any) -> "ChainDiagnostics":
        return self.add_value(value)

    def compute(self) -> DiagnosticResult:
        return self.result()

    def diagnose(self) -> DiagnosticResult:
        return self.result()

    def _ingest_finite(self, value: float) -> None:
        if self._anchor is None:
            self._anchor = value
            anchored_value = 0.0
        else:
            anchored_value = value - self._anchor

        index = self._index
        self._center.add(anchored_value)
        self._kernel.add(anchored_value, index)
        self._acf.add(anchored_value, index)
        self._index += 1

    def _degenerate_acf(self) -> tuple[float, ...]:
        return (1.0,) + (0.0,) * self.acf_lags

    def _invalid_result(self) -> DiagnosticResult:
        sample_count = self._observed
        return DiagnosticResult(
            n=sample_count,
            mean=0.0,
            variance=0.0,
            long_run_variance=0.0,
            autocorrelation_time=1.0,
            effective_sample_size=float(max(1, sample_count)),
            acf=self._degenerate_acf(),
            max_lag=self.max_lag,
            window_length=self.window_length,
            chain_id=self.chain_id,
            status="degraded",
            reasons=(self._reason or "invalid_input",),
            degraded=True,
            sum_squares=0.0,
            kernel_quadratic=0.0,
            acf_covariances=(0.0,) * (self.acf_lags + 1),
            pooled_variance=0.0,
        )

    def result(self) -> DiagnosticResult:
        """Compute the current deterministic diagnostic snapshot."""
        if self._invalid:
            return self._invalid_result()

        sample_count = self._index
        if sample_count == 0:
            return DiagnosticResult(
                n=0,
                mean=0.0,
                variance=0.0,
                long_run_variance=0.0,
                autocorrelation_time=1.0,
                effective_sample_size=1.0,
                acf=(1.0,),
                max_lag=self.max_lag,
                window_length=self.window_length,
                chain_id=self.chain_id,
                status="degraded",
                reasons=("empty_sequence",),
                degraded=True,
                sum_squares=0.0,
                kernel_quadratic=0.0,
                acf_covariances=(0.0,),
                pooled_variance=0.0,
            )

        anchored_mean = self._center.mean
        centered_sum_squares = self._center.sum_squares
        raw_mean = (self._anchor if self._anchor is not None else 0.0) + anchored_mean
        covariances = self._acf.covariances(
            sample_count, anchored_mean, centered_sum_squares
        )

        if centered_sum_squares == 0.0:
            return DiagnosticResult(
                n=sample_count,
                mean=raw_mean,
                variance=0.0,
                long_run_variance=0.0,
                autocorrelation_time=1.0,
                effective_sample_size=float(sample_count),
                acf=self._degenerate_acf(),
                max_lag=self.max_lag,
                window_length=self.window_length,
                chain_id=self.chain_id,
                status="degraded",
                reasons=("constant_chain",),
                degraded=True,
                sum_squares=0.0,
                kernel_quadratic=0.0,
                acf_covariances=tuple(covariances),
                pooled_variance=0.0,
            )

        kernel_quadratic = self._kernel.quadratic(
            sample_count, anchored_mean
        )
        if not math.isfinite(kernel_quadratic) or kernel_quadratic < 0.0:
            kernel_quadratic = centered_sum_squares

        variance = centered_sum_squares / sample_count
        long_run_variance = kernel_quadratic / sample_count
        autocorrelation_time = kernel_quadratic / centered_sum_squares
        effective_sample_size = (
            sample_count * centered_sum_squares / kernel_quadratic
        )

        if (
            not math.isfinite(autocorrelation_time)
            or autocorrelation_time <= 0.0
            or not math.isfinite(effective_sample_size)
            or effective_sample_size <= 0.0
        ):
            kernel_quadratic = centered_sum_squares
            long_run_variance = variance
            autocorrelation_time = 1.0
            effective_sample_size = float(sample_count)

        acf = tuple(covariance / centered_sum_squares for covariance in covariances)
        acf = (1.0,) + acf[1:]

        reasons: list[str] = []
        degraded = False
        if sample_count < MIN_SHORT_SAMPLES:
            degraded = True
            reasons.append("short_sequence")

        return DiagnosticResult(
            n=sample_count,
            mean=raw_mean,
            variance=variance,
            long_run_variance=long_run_variance,
            autocorrelation_time=autocorrelation_time,
            effective_sample_size=effective_sample_size,
            acf=acf,
            max_lag=self.max_lag,
            window_length=self.window_length,
            chain_id=self.chain_id,
            status="degraded" if degraded else "ok",
            reasons=tuple(reasons),
            degraded=degraded,
            sum_squares=centered_sum_squares,
            kernel_quadratic=kernel_quadratic,
            acf_covariances=tuple(covariances),
            pooled_variance=variance,
        )


StreamingAutocorrelation = ChainDiagnostics
AutocorrelationDiagnostics = ChainDiagnostics
StreamingAutocorrelationEstimator = ChainDiagnostics


def autocorrelation_function(
    values: Iterable[Any], max_lag: int | None = DEFAULT_ACF_LAGS
) -> tuple[float, ...]:
    """Return the stable sample ACF for lags ``0..max_lag``."""
    if max_lag is None:
        max_lag = DEFAULT_ACF_LAGS
    chain = ChainDiagnostics(max_lag=max_lag, acf_lags=max_lag)
    chain.add_chunk(values)
    return chain.result().acf


compute_autocorrelation = autocorrelation_function


def diagnose_series(
    values: Iterable[Any],
    *,
    max_lag: int | str | None = "auto",
    acf_lags: int = DEFAULT_ACF_LAGS,
    chain_id: str | None = None,
) -> DiagnosticResult:
    """Diagnose one complete or chunk-iterable series.

    ``max_lag="auto"`` uses sample length and lag-one correlation to choose
    a Bartlett bandwidth.  One-shot iterables use the streaming default.
    """
    if isinstance(max_lag, str):
        if max_lag != "auto":
            raise ValueError("max_lag must be an integer, None, or 'auto'")
        resolved_max_lag: int | None = None
    elif max_lag is None:
        resolved_max_lag = None
    else:
        ChainDiagnostics._validate_non_negative_int(max_lag, "max_lag")
        resolved_max_lag = max_lag

    if resolved_max_lag is None:
        resolved_max_lag = _automatic_max_lag_for_values(values)

    chain = ChainDiagnostics(
        resolved_max_lag, acf_lags=acf_lags, chain_id=chain_id
    )
    chain.add_chunk(values)
    return chain.result()


analyze_series = diagnose_series
compute_diagnostics = diagnose_series
estimate_diagnostics = diagnose_series


def _as_report(item: DiagnosticResult | ChainDiagnostics) -> DiagnosticResult:
    if isinstance(item, ChainDiagnostics):
        return item.result()
    if isinstance(item, DiagnosticResult):
        return item
    raise TypeError("merge_diagnostics expects DiagnosticResult or ChainDiagnostics")


def merge_diagnostics(
    reports: (
        DiagnosticResult
        | ChainDiagnostics
        | Iterable[DiagnosticResult | ChainDiagnostics]
        | None
    ) = None,
    *additional_reports: DiagnosticResult | ChainDiagnostics,
    *,
    chain_id: str | None = None,
) -> DiagnosticResult:
    """Merge independent chain snapshots without any cross-chain lag pairs.

    Chain-local centered sums and PSD quadratic forms are summed as a block
    diagonal matrix.  Every aggregate scalar uses :func:`math.fsum`, and
    canonical reason ordering makes the result independent of input order.
    """
    if reports is None:
        raw_reports: list[DiagnosticResult | ChainDiagnostics] = list(
            additional_reports
        )
    elif isinstance(reports, (DiagnosticResult, ChainDiagnostics)):
        raw_reports = [reports, *additional_reports]
    else:
        raw_reports = [*reports, *additional_reports]

    items = [_as_report(report) for report in raw_reports]

    if not items:
        return DiagnosticResult(
            n=0,
            mean=0.0,
            variance=0.0,
            long_run_variance=0.0,
            autocorrelation_time=1.0,
            effective_sample_size=1.0,
            acf=(1.0,),
            chain_id=chain_id,
            status="degraded",
            reasons=("no_chains",),
            degraded=True,
            sum_squares=0.0,
            kernel_quadratic=0.0,
            acf_covariances=(0.0,),
        )

    all_reasons: set[str] = set()
    any_degraded = False
    for report in items:
        all_reasons.update(report.reasons)
        any_degraded = any_degraded or report.degraded

    usable = [
        report
        for report in items
        if math.isfinite(report.sum_squares)
        and report.sum_squares > 0.0
        and math.isfinite(report.kernel_quadratic)
        and report.kernel_quadratic > 0.0
    ]
    usable.sort(
        key=lambda report: (
            report.chain_id or "",
            report.n,
            report.sum_squares,
            report.kernel_quadratic,
            report.mean,
            report.acf,
        )
    )

    total_observed = sum(report.n for report in items)
    if not usable:
        reasons = tuple(sorted(all_reasons | {"no_valid_chain"}))
        return DiagnosticResult(
            n=total_observed,
            mean=0.0,
            variance=0.0,
            long_run_variance=0.0,
            autocorrelation_time=1.0,
            effective_sample_size=float(max(1, total_observed)),
            acf=(1.0,),
            chain_id=chain_id,
            status="degraded",
            reasons=reasons,
            degraded=True,
            sum_squares=0.0,
            kernel_quadratic=0.0,
            acf_covariances=(0.0,),
        )

    total_n = sum(report.n for report in usable)
    total_sum_squares = math.fsum(report.sum_squares for report in usable)
    total_quadratic = math.fsum(report.kernel_quadratic for report in usable)
    merged_mean = (
        math.fsum(report.mean * report.n for report in usable) / total_n
    )
    within_variance = total_sum_squares / total_n
    merged_lrv = total_quadratic / total_n
    merged_tau = total_quadratic / total_sum_squares
    merged_ess = total_n * total_sum_squares / total_quadratic

    max_acf_length = max(len(report.acf_covariances) for report in usable)
    merged_acf_covariances: list[float] = []
    merged_acf: list[float] = []
    for lag in range(max_acf_length):
        covariance = math.fsum(
            (
                report.acf_covariances[lag]
                if lag < len(report.acf_covariances)
                else report.acf[lag] * report.sum_squares
                if lag < len(report.acf)
                else 0.0
            )
            for report in usable
        )
        merged_acf_covariances.append(covariance)
        merged_acf.append(1.0 if lag == 0 else covariance / total_sum_squares)

    between_chain_variance = (
        math.fsum(
            report.n * (report.mean - merged_mean) ** 2 for report in usable
        )
        / total_n
    )
    pooled_variance = within_variance + between_chain_variance

    if len(usable) < len(items):
        any_degraded = True
        all_reasons.add("excluded_degenerate_chain")

    reasons = tuple(sorted(all_reasons))
    return DiagnosticResult(
        n=total_n,
        mean=merged_mean,
        variance=within_variance,
        long_run_variance=merged_lrv,
        autocorrelation_time=merged_tau,
        effective_sample_size=merged_ess,
        acf=tuple(merged_acf),
        max_lag=max(report.max_lag for report in usable),
        window_length=max(report.window_length for report in usable),
        chain_id=chain_id,
        status="degraded" if any_degraded else "ok",
        reasons=reasons,
        degraded=any_degraded,
        sum_squares=total_sum_squares,
        kernel_quadratic=total_quadratic,
        acf_covariances=tuple(merged_acf_covariances),
        pooled_variance=pooled_variance,
    )


merge_chain_reports = merge_diagnostics
merge_chain_diagnostics = merge_diagnostics
merge_chains = merge_diagnostics


class MultiChainDiagnostics:
    """Collect independently streamed chains and merge their snapshots."""

    def __init__(
        self,
        *,
        max_lag: int | None = DEFAULT_STREAM_MAX_LAG,
        acf_lags: int = DEFAULT_ACF_LAGS,
    ) -> None:
        self.max_lag = max_lag
        self.acf_lags = acf_lags
        self._chains: dict[str, ChainDiagnostics] = {}

    def add_chain(
        self,
        chain_id: str,
        values: Iterable[Any] | None = None,
        *,
        chunks: Iterable[Any] | None = None,
    ) -> ChainDiagnostics:
        chain = ChainDiagnostics(
            self.max_lag, acf_lags=self.acf_lags, chain_id=str(chain_id)
        )
        if values is not None:
            chain.add_chunk(values)
        if chunks is not None:
            chain.add_chunk(chunks)
        self._chains[str(chain_id)] = chain
        return chain

    def add_values(self, chain_id: str, values: Iterable[Any]) -> ChainDiagnostics:
        return self.add_chain(chain_id, values)

    def add_chunk(self, chain_id: str, chunk: Iterable[Any]) -> ChainDiagnostics:
        key = str(chain_id)
        chain = self._chains.get(key)
        if chain is None:
            chain = ChainDiagnostics(
                self.max_lag, acf_lags=self.acf_lags, chain_id=key
            )
            self._chains[key] = chain
        chain.add_chunk(chunk)
        return chain

    def chain(self, chain_id: str) -> ChainDiagnostics:
        return self._chains[str(chain_id)]

    def chain_ids(self) -> tuple[str, ...]:
        return tuple(self._chains.keys())

    def result(self, chain_id: str | None = None) -> DiagnosticResult:
        reports = [chain.result() for chain in self._chains.values()]
        return merge_diagnostics(reports, chain_id=chain_id)

    def __len__(self) -> int:
        return len(self._chains)


def diagnose_chains(
    chains: Sequence[Iterable[Any]],
    *,
    max_lag: int | str | None = "auto",
    acf_lags: int = DEFAULT_ACF_LAGS,
) -> DiagnosticResult:
    """Diagnose a sequence of independent chain iterables and merge them."""
    reports = [
        diagnose_series(
            chain,
            max_lag=max_lag,
            acf_lags=acf_lags,
            chain_id=f"chain-{index}",
        )
        for index, chain in enumerate(chains)
    ]
    return merge_diagnostics(reports)
