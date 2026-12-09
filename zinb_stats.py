"""Stable, shard-mergeable statistics for zero-inflated negative-binomial counts.

The model is NB2 (variance = mean + dispersion * mean**2), with a structural
zero-inflation probability.  For a record ``(y, exposure, mean)`` the
conditional negative-binomial mean is ``lambda = exposure * mean``.  The
module uses only the Python standard library and never materialises a batch of
per-record terms.

All public summary statistics are additive over records.  An accumulator may
therefore be updated in batches and merged in any tree topology.
"""

from __future__ import annotations

import math
import operator
import sys
from dataclasses import dataclass
from typing import Any, Iterable, Iterator

__all__ = [
    "CountStatisticsResult",
    "OverdispersionTestResult",
    "ScoreStatistics",
    "ZINBAccumulator",
    "ZINB",
    "ZeroInflatedNegativeBinomial",
    "ZeroInflatedNegativeBinomialAccumulator",
    "accumulate",
    "deviance",
    "dispersion_test",
    "loglikelihood",
    "log_pmf",
    "log_likelihood",
    "nb_log_likelihood",
    "overdispersion_test",
    "score",
    "residual_deviance",
    "score_statistics",
    "total_log_likelihood",
    "zinb_log_likelihood",
    "zinb_logpmf",
    "zinb_overdispersion_p_value",
    "zinb_overdispersion_statistic",
    "zinb_overdispersion_test",
    "zinb_residual_deviance",
    "zinb_score_statistics",
]

_MAX_FLOAT = sys.float_info.max
__version__ = "0.1.0"
_NEG_INF = float("-inf")
_POS_INF = float("inf")
_SQRT_2 = math.sqrt(2.0)

# lgamma(y + 1) is extremely common for small counts.  A small table avoids a
# C call for the usual sparse-count workloads without affecting memory use.
_FACTORIAL_LOG_TABLE = tuple(math.lgamma(i + 1) for i in range(4097))


def _factorial_log(y: int) -> float:
    if y < len(_FACTORIAL_LOG_TABLE):
        return _FACTORIAL_LOG_TABLE[y]
    return math.lgamma(y + 1.0)


def _inv(x: float) -> float:
    return 0.0 if math.isinf(x) else 1.0 / x


def _inv_sq(x: float) -> float:
    q = _inv(x)
    return q * q


def _finite_or(value: float, fallback: float) -> float:
    if math.isnan(value):
        return fallback
    if value == _POS_INF:
        return _MAX_FLOAT
    if value == _NEG_INF:
        return -_MAX_FLOAT
    return value


def _log_add_exp(a: float, b: float) -> float:
    if a == _NEG_INF:
        return b
    if b == _NEG_INF:
        return a
    if a < b:
        a, b = b, a
    return a + math.log1p(math.exp(b - a))


def _as_nonnegative_int(value: Any, *, name: str = "count") -> int:
    if isinstance(value, bool):
        raise TypeError(f"{name} must be an integer, not bool")
    try:
        y = operator.index(value)
    except TypeError as exc:
        raise TypeError(f"{name} must be a non-negative integer") from exc
    if y < 0:
        raise ValueError(f"{name} must be a non-negative integer; got {y}")
    return y


def _as_positive_finite(value: Any, *, name: str) -> float:
    try:
        x = float(value)
    except (TypeError, ValueError, OverflowError) as exc:
        raise TypeError(f"{name} must be a positive finite number") from exc
    if not math.isfinite(x) or x <= 0.0:
        raise ValueError(f"{name} must be positive and finite; got {value!r}")
    return x


def _as_finite_probability(value: Any, *, name: str = "zero_inflation") -> float:
    try:
        p = float(value)
    except (TypeError, ValueError, OverflowError) as exc:
        raise TypeError(f"{name} must be a finite probability") from exc
    if not math.isfinite(p) or p < 0.0 or p > 1.0:
        raise ValueError(f"{name} must lie in [0, 1]; got {value!r}")
    return p


def _as_finite_dispersion(value: Any, *, name: str = "dispersion") -> float:
    try:
        a = float(value)
    except (TypeError, ValueError, OverflowError) as exc:
        raise TypeError(f"{name} must be a finite non-negative number") from exc
    if not math.isfinite(a) or a < 0.0:
        raise ValueError(f"{name} must be finite and non-negative; got {value!r}")
    return a


def _is_scalar(value: Any) -> bool:
    return not hasattr(value, "__iter__")


def _record_iterator(
    counts: Iterable[int],
    exposure: Any,
    mu: Any,
) -> Iterator[tuple[Any, Any, Any]]:
    """Yield records without constructing a materialised broadcast."""
    lengths = []
    for value in (counts, exposure, mu):
        if not _is_scalar(value) and hasattr(value, "__len__"):
            lengths.append(len(value))
    if lengths and any(length != lengths[0] for length in lengths[1:]):
        raise ValueError("counts, exposure and mu must have equal lengths")

    if _is_scalar(exposure) and _is_scalar(mu):
        for y in counts:
            yield y, exposure, mu
        return

    if _is_scalar(exposure):
        for y, m in zip(counts, mu):
            yield y, exposure, m
        return

    if _is_scalar(mu):
        for y, t in zip(counts, exposure):
            yield y, t, mu
        return

    for y, t, m in zip(counts, exposure, mu):
        yield y, t, m


def _alpha_log_terms(alpha: float, lam: float, log_lam: float) -> tuple[float, float]:
    """Return ``(log1p(alpha*lambda), log1p(alpha*lambda)/alpha)``."""
    if alpha == 0.0 or lam == 0.0:
        return 0.0, lam

    x = alpha * lam
    if not math.isfinite(x):
        log_x = math.log(alpha) + log_lam
        return log_x, log_x / alpha

    if x == 0.0:
        return 0.0, lam
    log_term = math.log1p(x)
    if x < 1.0e-8:
        # Avoid multiplying a tiny x by an enormous 1/alpha.
        mean_term = lam * (1.0 - x / 2.0 + x * x / 3.0 - x * x * x / 4.0 + x ** 4 / 5.0)
    else:
        mean_term = log_term / alpha
    return log_term, mean_term


def _log_gamma_ratio_correction(y: int, alpha: float) -> float:
    """Compute ``lgamma(y + 1/alpha) - lgamma(1/alpha) - y*log(1/alpha)``.

    The first two terms are individually enormous for small alpha.  The
    subtraction is grouped so no enormous number is formed.
    """
    if y == 0 or alpha == 0.0:
        return 0.0
    yf = float(y)

    if alpha > 0.01:
        reciprocal = 1.0 / alpha
        return math.lgamma(yf + reciprocal) - math.lgamma(reciprocal) - yf * math.log(reciprocal)

    u = yf * alpha
    if u == 0.0:
        return 0.0
    z = yf / u
    if u <= 0.1:
        # (1+u)log(1+u)-u expanded in u.  This avoids cancellation for tiny u.
        value = -u / 2.0
        power = u
        m = 2
        while m <= 64:
            sign = 1.0 if m % 2 == 0 else -1.0
            term = sign * (yf * power / (m * (m - 1)) + power * u / (2.0 * m))
            value += term
            power *= u
            if abs(term) <= 1.0e-19 * max(1.0, abs(value)):
                break
            m += 1
    else:
        log1pu = math.log1p(u)
        value = z * ((1.0 + u) * log1pu - u) - 0.5 * log1pu

    # Add the Bernoulli terms of Stirling's series.  They are significant for
    # moderately large u even when z is large.
    w = z + yf
    iz2 = _inv_sq(z)
    iw2 = _inv_sq(w)
    iz4 = iz2 * iz2
    iw4 = iw2 * iw2
    iz6 = iz4 * iz2
    iw6 = iw4 * iw2
    value += (iw2 - iz2) / 12.0 - (iw4 - iz4) / 360.0 + (iw6 - iz6) / 1260.0
    return value


def _psi_diff(alpha: float, y: int) -> float:
    """Return ``psi(y + 1/alpha) - psi(1/alpha)`` stably."""
    if y == 0:
        return 0.0

    if alpha <= 0.01:
        u = y * alpha
        if u == 0.0:
            return 0.0
        z = y / u
        w = z + y
        iz2 = _inv_sq(z)
        iw2 = _inv_sq(w)
        iz4 = iz2 * iz2
        iw4 = iw2 * iw2
        iz6 = iz4 * iz2
        iw6 = iw4 * iw2
        return (
            math.log1p(u)
            + 0.5 * (1.0 / z - 1.0 / w)
            + (iz2 - iw2) / 12.0
            - (iz4 - iw4) / 120.0
            + (iz6 - iw6) / 252.0
        )

    reciprocal = 1.0 / alpha
    return _digamma(reciprocal + y) - _digamma(reciprocal)


def _digamma(x: float) -> float:
    if x <= 0.0 or not math.isfinite(x):
        raise ValueError("digamma argument must be positive and finite")
    result = 0.0
    while x < 8.0:
        result -= 1.0 / x
        x += 1.0
    inv = 1.0 / x
    inv2 = inv * inv
    result += (
        math.log(x)
        - 0.5 * inv
        - inv2
        * (
            1.0 / 12.0
            - inv2
            * (
                1.0 / 120.0
                - inv2
                * (
                    1.0 / 252.0
                    - inv2
                    * (1.0 / 240.0 - inv2 * (1.0 / 132.0 - inv2 * 691.0 / 32760.0))
                )
            )
        )
    )
    return result


def _log_gamma_small_delta(z: float, r: float) -> float:
    """Return ``lgamma(z+r)-lgamma(z)`` for small positive ``r``."""
    if z < 100.0:
        return math.lgamma(z + r) - math.lgamma(z)
    u = r / z
    if u <= 0.1:
        value = -u / 2.0
        power = u
        m = 2
        while m <= 96:
            sign = 1.0 if m % 2 == 0 else -1.0
            term = sign * (r * power / (m * (m - 1)) + power * u / (2.0 * m))
            value += term
            power *= u
            if abs(term) <= 1.0e-19 * max(1.0, abs(value)):
                break
            m += 1
    else:
        log1pu = math.log1p(u)
        value = z * ((1.0 + u) * log1pu - u) - 0.5 * log1pu

    w = z + r
    iz2 = _inv_sq(z)
    iw2 = _inv_sq(w)
    iz4 = iz2 * iz2
    iw4 = iw2 * iw2
    iz6 = iz4 * iz2
    iw6 = iw4 * iw2
    value += (iw2 - iz2) / 12.0 - (iw4 - iz4) / 360.0 + (iw6 - iz6) / 1260.0
    return r * math.log(z) + value


def _nb_logpmf_large_alpha(
    y: int,
    lam: float,
    alpha: float,
    alpha_terms: tuple[float, float],
) -> float:
    """Stable NB log-pmf when ``alpha`` (and hence ``1/alpha``) is small."""
    yf = float(y)
    r = 1.0 / alpha
    gamma_delta = _log_gamma_small_delta(yf + 1.0, r)
    gamma_term = gamma_delta - math.log(yf + r) - math.lgamma(r)
    ratio = r / lam if lam > 0.0 else _POS_INF
    tail = alpha_terms[1] + yf * math.log1p(ratio)
    return gamma_term - tail


def _nb_logpmf(
    y: int,
    lam: float,
    log_lam: float,
    alpha: float,
    alpha_terms: tuple[float, float] | None = None,
) -> float:
    if alpha_terms is None:
        alpha_terms = _alpha_log_terms(alpha, lam, log_lam)
    log_term, mean_term = alpha_terms
    if y == 0:
        return -mean_term
    if alpha == 0.0:
        return -lam + y * log_lam - _factorial_log(y)
    if alpha >= 0.01:
        return _nb_logpmf_large_alpha(y, lam, alpha, alpha_terms)
    correction = _log_gamma_ratio_correction(y, alpha)
    return correction + y * log_lam - mean_term - y * log_term - _factorial_log(y)


def _nb_deviance(
    y: int,
    lam: float,
    alpha: float,
    log_lam: float | None = None,
) -> float:
    yf = float(y)
    if yf == lam:
        return 0.0
    if lam > 0.0 and not math.isfinite(lam):
        return _MAX_FLOAT
    if y == 0:
        if alpha == 0.0:
            return 2.0 * lam
        _, mean_term = _alpha_log_terms(
            alpha, lam, log_lam if log_lam is not None else math.log(lam)
        )
        return 2.0 * mean_term
    if alpha == 0.0:
        delta = yf - lam
        if lam > 0.0:
            ratio = delta / lam
            if abs(ratio) < 0.5:
                r2 = ratio * ratio
                polynomial = -0.5
                power = 1.0
                for denominator in range(3, 20):
                    power *= ratio
                    term = power / denominator
                    polynomial += term if denominator % 2 == 1 else -term
                    if abs(term) < 1.0e-18:
                        break
                half_deviance = delta * ratio + yf * r2 * polynomial
            else:
                half_deviance = yf * math.log1p(ratio) - delta
            value = 2.0 * half_deviance
        else:
            if log_lam is None:
                log_lam = _NEG_INF
            value = 2.0 * (yf * (math.log(yf) - log_lam) - delta)
    else:
        delta = yf - lam
        denominator = lam * (1.0 + alpha * yf)
        if lam > 0.0 and math.isfinite(denominator):
            second_denominator = 1.0 + alpha * lam
            q = delta / denominator
            s = alpha * delta / second_denominator
            main = delta * delta / (denominator * second_denominator)
            half_deviance = (
                main
                + yf * (math.log1p(q) - q)
                - (math.log1p(s) - s) / alpha
            )
            value = 2.0 * half_deviance
        else:
            if log_lam is None:
                log_lam = math.log(lam) if lam > 0.0 else _NEG_INF
            first = yf * (
                math.log(yf) - log_lam - math.log1p(alpha * yf)
            )
            second = _z_log1p_diff(y, lam, alpha)
            value = 2.0 * (first - second)
    if value < 0.0:
        # Near the saturated boundary only round-off can make this negative.
        if value > -1.0e-10 * max(1.0, abs(2.0 * (yf + lam))):
            return 0.0
        return 0.0
    return value


def _z_log1p_diff(y: int, lam: float, alpha: float) -> float:
    """Return ``(log1p(alpha*y)-log1p(alpha*lam))/alpha``."""
    if alpha == 0.0:
        return float(y) - lam
    delta = float(y) - lam
    alpha_y = alpha * y
    alpha_lam = alpha * lam
    if math.isfinite(alpha_y) and math.isfinite(alpha_lam):
        denominator = 1.0 + alpha_lam
        q = alpha * delta / denominator
        if q == 0.0 and delta != 0.0:
            return delta / denominator
        return math.log1p(q) / alpha
    # This path is only needed when alpha*lambda overflows.
    l_y = math.log1p(alpha_y) if math.isfinite(alpha_y) else math.log(alpha) + math.log(y)
    l_lam = math.log(alpha) + math.log(lam)
    return (l_y - l_lam) / alpha


def _score_pi_record(y: int, pi: float, nb_zero: float, log_p0: float) -> float:
    if y > 0:
        return -1.0 / (1.0 - pi) if pi < 1.0 else _NEG_INF
    if log_p0 == _NEG_INF:
        return 0.0
    # (1-q)/(pi+(1-pi)q) = exp(-logP0) - exp(logq-logP0)
    try:
        first = math.exp(-log_p0)
    except OverflowError:
        first = _MAX_FLOAT
    try:
        second = math.exp(nb_zero - log_p0)
    except OverflowError:
        second = _MAX_FLOAT
    value = first - second
    return value


def _score_dispersion_nb(
    y: int,
    lam: float,
    alpha: float,
    alpha_terms: tuple[float, float] | None = None,
) -> float:
    yf = float(y)
    if alpha == 0.0:
        return ((yf - lam) * (yf - lam) - yf) / 2.0

    scale = alpha * max(1.0, abs(yf), lam)
    if scale < 1.0e-7:
        # Small-alpha expansion.  The exact formula below subtracts two
        # nearly equal O(alpha) quantities.
        u0 = ((yf - lam) * (yf - lam) - yf) / 2.0
        lam2 = lam * lam
        lam3 = lam2 * lam
        y2 = yf * yf
        y3 = y2 * yf
        y4 = y2 * y2
        lam4 = lam2 * lam2
        u1 = (
            lam2 * yf
            - 2.0 * lam3 / 3.0
            - yf * (yf - 1.0) * (2.0 * yf - 1.0) / 6.0
        )
        u2 = (
            3.0 * lam4 / 4.0
            - lam3 * yf
            + y4 / 4.0
            - y3 / 2.0
            - yf / 40.0
        )
        return u0 + alpha * (u1 + alpha * u2)

    if alpha_terms is None:
        alpha_terms = _alpha_log_terms(
            alpha, lam, math.log(lam) if lam > 0.0 else _NEG_INF
        )
    log_term = alpha_terms[0]
    psi = _psi_diff(alpha, y)
    denominator = 1.0 + alpha * lam
    first = (log_term - psi) / (alpha * alpha)
    second = 0.0 if math.isinf(denominator) else (yf - lam) / (alpha * denominator)
    return first + second


def _score_alpha_record(
    y: int,
    lam: float,
    alpha: float,
    pi: float,
    nb_zero: float,
    log_p0: float,
    alpha_terms: tuple[float, float] | None = None,
) -> float:
    value = _score_dispersion_nb(y, lam, alpha, alpha_terms)
    if y > 0 or pi == 0.0:
        return value
    if pi == 1.0 or log_p0 == _NEG_INF:
        return 0.0

    # Conditional contribution when the structural-zero component is present.
    log_factor = math.log1p(-pi) + nb_zero - log_p0
    if log_factor <= -746.0:
        return 0.0
    return value * math.exp(log_factor)


def _poisson_logpmf(y: int, lam: float, log_lam: float) -> float:
    if y == 0:
        return -lam
    return -lam + y * log_lam - _factorial_log(y)


def _kahan_add(total: float, compensation: float, value: float) -> tuple[float, float]:
    y = value - compensation
    new_total = total + y
    if not math.isfinite(new_total):
        if math.isnan(new_total):
            return 0.0, 0.0
        return math.copysign(_MAX_FLOAT, new_total), 0.0
    compensation = (new_total - total) - y
    if not math.isfinite(compensation):
        compensation = 0.0
    return new_total, compensation


def _merge_kahan(
    total_a: float,
    comp_a: float,
    total_b: float,
    comp_b: float,
) -> tuple[float, float]:
    total, comp = total_a, comp_a
    for value in (total_b, comp_b):
        total, comp = _kahan_add(total, comp, value)
    return total, comp


@dataclass(frozen=True)
class ScoreStatistics:
    """Additive first derivatives of the total log likelihood."""

    zero_inflation: float
    dispersion: float

    @property
    def pi(self) -> float:
        return self.zero_inflation

    @property
    def alpha(self) -> float:
        return self.dispersion

    def __iter__(self) -> Iterator[float]:
        yield self.zero_inflation
        yield self.dispersion

    def as_dict(self) -> dict[str, float]:
        return {"zero_inflation": self.zero_inflation, "dispersion": self.dispersion}


@dataclass(frozen=True)
class OverdispersionTestResult:
    """A Cameron--Trivedi-style score test plus a likelihood-ratio metric.

    ``statistic`` is the one-sided normal score statistic for
    ``H0: dispersion = 0`` against ``H1: dispersion > 0``.  ``p_value`` is the
    corresponding upper-tail probability.  ``likelihood_ratio`` is
    ``2*(loglik(dispersion)-loglik(0))`` and is zero at the Poisson/ZIP limit.
    """

    score: float
    information: float
    statistic: float
    p_value: float
    likelihood_ratio: float

    @property
    def z(self) -> float:
        return self.statistic

    @property
    def pvalue(self) -> float:
        return self.p_value

    @property
    def lr_statistic(self) -> float:
        return self.likelihood_ratio

    def __iter__(self) -> Iterator[float]:
        yield self.statistic
        yield self.p_value

    def as_dict(self) -> dict[str, float]:
        return {
            "score": self.score,
            "information": self.information,
            "statistic": self.statistic,
            "p_value": self.p_value,
            "likelihood_ratio": self.likelihood_ratio,
        }


@dataclass(frozen=True)
class CountStatisticsResult:
    n: int
    log_likelihood: float
    residual_deviance: float
    nb_residual_deviance: float
    score_pi: float
    score_dispersion: float
    zero_fraction: float
    poisson_log_likelihood: float
    overdispersion_score: float
    overdispersion_information: float
    overdispersion_statistic: float
    overdispersion_p_value: float
    overdispersion_likelihood_ratio: float

    @property
    def total_log_likelihood(self) -> float:
        return self.log_likelihood

    @property
    def deviance(self) -> float:
        return self.residual_deviance

    @property
    def null_log_likelihood(self) -> float:
        return self.poisson_log_likelihood

    @property
    def score(self) -> tuple[float, float]:
        return self.score_pi, self.score_dispersion

    @property
    def score_statistics(self) -> ScoreStatistics:
        return ScoreStatistics(self.score_pi, self.score_dispersion)

    @property
    def overdispersion_test(self) -> OverdispersionTestResult:
        return OverdispersionTestResult(
            self.overdispersion_score,
            self.overdispersion_information,
            self.overdispersion_statistic,
            self.overdispersion_p_value,
            self.overdispersion_likelihood_ratio,
        )


class ZINBAccumulator:
    """Online ZINB statistics accumulator.

    Parameters
    ----------
    zero_inflation:
        Structural-zero probability ``pi`` in ``[0, 1]``.
    dispersion:
        NB2 dispersion ``alpha >= 0``.  ``alpha=0`` is Poisson.
    """

    __slots__ = (
        "_pi",
        "_alpha",
        "_n",
        "_zero_count",
        "_ll",
        "_ll_c",
        "_dev",
        "_dev_c",
        "_dev_nb",
        "_ll0",
        "_score_pi",
        "_score_alpha",
        "_od_score",
        "_od_information",
    )

    def __init__(
        self,
        zero_inflation: Any = 0.0,
        dispersion: Any = 0.0,
        *,
        pi: Any | None = None,
        alpha: Any | None = None,
    ) -> None:
        if pi is not None:
            if zero_inflation != 0.0:
                raise ValueError("specify either zero_inflation or pi, not both")
            zero_inflation = pi
        if alpha is not None:
            if dispersion != 0.0:
                raise ValueError("specify either dispersion or alpha, not both")
            dispersion = alpha
        self._pi = _as_finite_probability(zero_inflation)
        self._alpha = _as_finite_dispersion(dispersion)
        self._n = 0
        self._zero_count = 0
        self._ll = 0.0
        self._ll_c = 0.0
        self._dev = 0.0
        self._dev_c = 0.0
        self._dev_nb = 0.0
        self._ll0 = 0.0
        self._score_pi = 0.0
        self._score_alpha = 0.0
        self._od_score = 0.0
        self._od_information = 0.0

    @property
    def zero_inflation(self) -> float:
        return self._pi

    @property
    def pi(self) -> float:
        return self._pi

    @property
    def dispersion(self) -> float:
        return self._alpha

    @property
    def alpha(self) -> float:
        return self._alpha

    @property
    def n_observations(self) -> int:
        return self._n

    @property
    def count(self) -> int:
        return self._n

    def __len__(self) -> int:
        return self._n

    def reset(self) -> "ZINBAccumulator":
        self._n = 0
        self._zero_count = 0
        self._ll = self._ll_c = 0.0
        self._dev = self._dev_c = 0.0
        self._dev_nb = 0.0
        self._ll0 = 0.0
        self._score_pi = self._score_alpha = 0.0
        self._od_score = self._od_information = 0.0
        return self

    def update(
        self,
        counts: Iterable[int],
        exposure: Any = 1.0,
        mu: Any | None = None,
        *,
        exposures: Any | None = None,
        means: Any | None = None,
        predicted_mean: Any | None = None,
        offset: Any | None = None,
        _track_scores: bool = True,
        _track_profile: bool = True,
        _track_deviance: bool = True,
        _track_null: bool = True,
        _track_overdispersion: bool = True,
    ) -> "ZINBAccumulator":
        """Add one batch of ``(count, exposure, mean)`` records.

        ``mu`` (or ``predicted_mean`` / ``means``) is the mean multiplier.
        The conditional NB mean is ``exposure * mu``.  The batch is iterated
        once and no per-record list is allocated.
        """
        if exposures is not None:
            if exposure != 1.0:
                raise ValueError("specify either exposure or exposures, not both")
            exposure = exposures
        if offset is not None:
            if exposure != 1.0:
                raise ValueError("specify either exposure or offset, not both")
            exposure = offset
        if means is not None:
            if mu is not None:
                raise ValueError("specify either mu or means, not both")
            mu = means
        if predicted_mean is not None:
            if mu is not None:
                raise ValueError("specify either mu or predicted_mean, not both")
            mu = predicted_mean
        if mu is None:
            raise ValueError("mu (the predicted mean parameter) is required")
        if _is_scalar(counts):
            counts = (counts,)

        pi = self._pi
        alpha = self._alpha
        log_pi = _NEG_INF if pi == 0.0 else math.log(pi)
        log_1_minus_pi = _NEG_INF if pi >= 1.0 else math.log1p(-pi)

        exposure_scalar = _is_scalar(exposure)
        mu_scalar = _is_scalar(mu)
        t_const = _as_positive_finite(exposure, name="exposure") if exposure_scalar else None
        m_const = _as_positive_finite(mu, name="mu") if mu_scalar else None
        log_t_const = math.log(t_const) if t_const is not None else 0.0
        log_m_const = math.log(m_const) if m_const is not None else 0.0

        n = 0
        zero_count = 0
        ll = self._ll
        ll_c = self._ll_c
        dev = self._dev
        dev_c = self._dev_c
        dev_nb = self._dev_nb
        ll0 = self._ll0
        score_pi = self._score_pi
        score_alpha = self._score_alpha
        od_score = self._od_score
        od_information = self._od_information

        for raw_y, raw_t, raw_m in _record_iterator(counts, exposure, mu):
            if type(raw_y) is int and raw_y >= 0:
                y = raw_y
            else:
                y = _as_nonnegative_int(raw_y)
            t = t_const if t_const is not None else _as_positive_finite(raw_t, name="exposure")
            m = m_const if m_const is not None else _as_positive_finite(raw_m, name="mu")

            lam = t * m
            if lam == 0.0 or not math.isfinite(lam):
                log_lam = (
                    (log_t_const if exposure_scalar else math.log(t))
                    + (log_m_const if mu_scalar else math.log(m))
                )
            else:
                log_lam = math.log(lam)

            alpha_terms = _alpha_log_terms(alpha, lam, log_lam)
            nb_value = _nb_logpmf(y, lam, log_lam, alpha, alpha_terms)
            nb_zero = -alpha_terms[1]
            if y == 0:
                log_p0 = _log_add_exp(log_pi, log_1_minus_pi + nb_zero)
                ll_value = log_p0
                zero_count += 1
            else:
                log_p0 = _NEG_INF
                ll_value = log_1_minus_pi + nb_value
            ll_value = _finite_or(ll_value, -_MAX_FLOAT)

            if _track_profile and _track_deviance:
                dev_nb_value = _nb_deviance(y, lam, alpha, log_lam)
                if y == 0:
                    dev_value = -2.0 * log_p0
                    if dev_value < 0.0:
                        dev_value = 0.0
                else:
                    dev_value = dev_nb_value
                dev_nb_value = _finite_or(dev_nb_value, _MAX_FLOAT)
                dev_value = _finite_or(dev_value, _MAX_FLOAT)
            else:
                dev_nb_value = 0.0
                dev_value = 0.0

            if _track_scores:
                nb_dispersion_score = _score_dispersion_nb(y, lam, alpha, alpha_terms)
                if y == 0:
                    score_alpha_value = _score_alpha_record(
                        y, lam, alpha, pi, nb_zero, log_p0, alpha_terms
                    )
                    score_pi_value = _score_pi_record(y, pi, nb_zero, log_p0)
                else:
                    score_alpha_value = nb_dispersion_score
                    score_pi_value = -1.0 / (1.0 - pi) if pi < 1.0 else _NEG_INF
                score_pi_value = _finite_or(score_pi_value, 0.0)
                score_alpha_value = _finite_or(score_alpha_value, 0.0)
            else:
                score_alpha_value = 0.0
                score_pi_value = 0.0

            if _track_profile and _track_null:
                poisson_value = _poisson_logpmf(y, lam, log_lam)
                if y == 0:
                    ll0_value = _log_add_exp(log_pi, log_1_minus_pi + poisson_value)
                else:
                    ll0_value = log_1_minus_pi + poisson_value
                ll0_value = _finite_or(ll0_value, -_MAX_FLOAT)
            else:
                ll0_value = 0.0
            if _track_profile and _track_overdispersion:
                od_score_value = _finite_or(((y - lam) * (y - lam) - y) / 2.0, 0.0)
                od_information_value = _finite_or(lam * lam / 2.0, _MAX_FLOAT)
            else:
                od_score_value = 0.0
                od_information_value = 0.0

            ll, ll_c = _kahan_add(ll, ll_c, ll_value)
            dev, dev_c = _kahan_add(dev, dev_c, dev_value)
            dev_nb += dev_nb_value
            ll0 += ll0_value
            score_pi += score_pi_value
            score_alpha += score_alpha_value
            od_score += od_score_value
            od_information += od_information_value
            n += 1

        self._n += n
        self._zero_count += zero_count
        self._ll, self._ll_c = ll, ll_c
        self._dev, self._dev_c = dev, dev_c
        self._dev_nb = dev_nb
        self._ll0 = ll0
        self._score_pi = score_pi
        self._score_alpha = score_alpha
        self._od_score = od_score
        self._od_information = od_information
        return self

    add = update
    add_batch = update

    def merge(self, other: "ZINBAccumulator") -> "ZINBAccumulator":
        """Merge a shard accumulator; the operation is associative up to FP rounding."""
        if not isinstance(other, ZINBAccumulator):
            raise TypeError("other must be a ZINBAccumulator")
        if self._pi != other._pi or self._alpha != other._alpha:
            raise ValueError("cannot merge accumulators with different model parameters")

        self._ll, self._ll_c = _merge_kahan(self._ll, self._ll_c, other._ll, other._ll_c)
        self._dev, self._dev_c = _merge_kahan(self._dev, self._dev_c, other._dev, other._dev_c)
        self._n += other._n
        self._zero_count += other._zero_count
        self._dev_nb += other._dev_nb
        self._ll0 += other._ll0
        self._score_pi += other._score_pi
        self._score_alpha += other._score_alpha
        self._od_score += other._od_score
        self._od_information += other._od_information
        return self

    combine = merge

    def __iadd__(self, other: "ZINBAccumulator") -> "ZINBAccumulator":
        return self.merge(other)

    def __add__(self, other: "ZINBAccumulator") -> "ZINBAccumulator":
        result = self.copy()
        return result.merge(other)

    def copy(self) -> "ZINBAccumulator":
        result = ZINBAccumulator(self._pi, self._alpha)
        result._n = self._n
        result._zero_count = self._zero_count
        result._ll, result._ll_c = self._ll, self._ll_c
        result._dev, result._dev_c = self._dev, self._dev_c
        result._dev_nb = self._dev_nb
        result._ll0 = self._ll0
        result._score_pi = self._score_pi
        result._score_alpha = self._score_alpha
        result._od_score = self._od_score
        result._od_information = self._od_information
        return result

    @property
    def total_log_likelihood(self) -> float:
        value = self._ll + self._ll_c
        return _finite_or(value, -_MAX_FLOAT)

    @property
    def log_likelihood(self) -> float:
        return self.total_log_likelihood

    @property
    def loglikelihood(self) -> float:
        return self.total_log_likelihood

    @property
    def loglik(self) -> float:
        return self.total_log_likelihood

    @property
    def ll(self) -> float:
        return self.total_log_likelihood

    @property
    def residual_deviance(self) -> float:
        value = self._dev + self._dev_c
        if math.isnan(value):
            return _MAX_FLOAT
        if value <= 0.0:
            return 0.0
        return _finite_or(value, _MAX_FLOAT)

    @property
    def nb_residual_deviance(self) -> float:
        value = _finite_or(self._dev_nb, _MAX_FLOAT)
        return value if value > 0.0 else 0.0

    @property
    def deviance(self) -> float:
        return self.residual_deviance

    @property
    def total_residual_deviance(self) -> float:
        return self.residual_deviance

    @property
    def score_pi(self) -> float:
        return _finite_or(self._score_pi, 0.0)

    @property
    def score_dispersion(self) -> float:
        return _finite_or(self._score_alpha, 0.0)

    @property
    def dispersion_score(self) -> float:
        return self.score_dispersion

    @property
    def pi_score(self) -> float:
        return self.score_pi

    @property
    def score_statistics(self) -> ScoreStatistics:
        return ScoreStatistics(self.score_pi, self.score_dispersion)

    @property
    def score_statistic(self) -> ScoreStatistics:
        return self.score_statistics

    @property
    def score(self) -> tuple[float, float]:
        return self.score_pi, self.score_dispersion

    @property
    def zero_fraction(self) -> float:
        return self._zero_count / self._n if self._n else 0.0

    @property
    def poisson_log_likelihood(self) -> float:
        return _finite_or(self._ll0, -_MAX_FLOAT)

    @property
    def null_log_likelihood(self) -> float:
        return self.poisson_log_likelihood

    @property
    def overdispersion_likelihood_ratio(self) -> float:
        value = 2.0 * (self.total_log_likelihood - self._ll0)
        if not math.isfinite(value):
            return 0.0
        return value if value > 0.0 else 0.0

    @property
    def dispersion_lr(self) -> float:
        return self.overdispersion_likelihood_ratio

    @property
    def overdispersion_test(self) -> OverdispersionTestResult:
        information = _finite_or(self._od_information, _MAX_FLOAT)
        score = _finite_or(self._od_score, 0.0)
        if information > 0.0 and math.isfinite(information):
            statistic = score / math.sqrt(information)
        elif score == 0.0:
            statistic = 0.0
        else:
            statistic = math.copysign(_MAX_FLOAT, score)
        p_value = 0.5 * math.erfc(statistic / _SQRT_2)
        return OverdispersionTestResult(
            score,
            information,
            statistic,
            p_value,
            self.overdispersion_likelihood_ratio,
        )

    @property
    def overdispersion_statistic(self) -> float:
        return self.overdispersion_test.statistic

    @property
    def overdispersion_p_value(self) -> float:
        return self.overdispersion_test.p_value

    @property
    def overdispersion(self) -> OverdispersionTestResult:
        return self.overdispersion_test

    def result(self) -> CountStatisticsResult:
        test = self.overdispersion_test
        return CountStatisticsResult(
            self._n,
            self.total_log_likelihood,
            self.residual_deviance,
            self.nb_residual_deviance,
            self.score_pi,
            self.score_dispersion,
            self.zero_fraction,
            self.poisson_log_likelihood,
            test.score,
            test.information,
            test.statistic,
            test.p_value,
            test.likelihood_ratio,
        )

    def as_dict(self) -> dict[str, float | int]:
        result = self.result()
        return {
            "n": result.n,
            "log_likelihood": result.log_likelihood,
            "residual_deviance": result.residual_deviance,
            "nb_residual_deviance": result.nb_residual_deviance,
            "score_pi": result.score_pi,
            "score_dispersion": result.score_dispersion,
            "zero_fraction": result.zero_fraction,
            "poisson_log_likelihood": result.poisson_log_likelihood,
            "overdispersion_score": result.overdispersion_score,
            "overdispersion_information": result.overdispersion_information,
            "overdispersion_statistic": result.overdispersion_statistic,
            "overdispersion_p_value": result.overdispersion_p_value,
            "overdispersion_likelihood_ratio": result.overdispersion_likelihood_ratio,
        }


ZeroInflatedNegativeBinomialAccumulator = ZINBAccumulator
ZeroInflatedNegativeBinomial = ZINBAccumulator
ZINB = ZINBAccumulator


def accumulate(
    counts: Iterable[int],
    exposure: Any = 1.0,
    mu: Any | None = None,
    zero_inflation: Any = 0.0,
    dispersion: Any = 0.0,
    *,
    pi: Any | None = None,
    alpha: Any | None = None,
    predicted_mean: Any | None = None,
    track_scores: bool = True,
    track_profile: bool = True,
) -> ZINBAccumulator:
    """Create an accumulator from one batch."""
    accumulator = ZINBAccumulator(zero_inflation, dispersion, pi=pi, alpha=alpha)
    accumulator.update(
        counts,
        exposure=exposure,
        mu=mu,
        predicted_mean=predicted_mean,
        _track_scores=track_scores,
        _track_profile=track_profile,
    )
    return accumulator


def zinb_log_likelihood(
    counts: Iterable[int],
    exposure: Any = 1.0,
    mu: Any | None = None,
    zero_inflation: Any = 0.0,
    dispersion: Any = 0.0,
    *,
    pi: Any | None = None,
    alpha: Any | None = None,
    predicted_mean: Any | None = None,
) -> float:
    """Total ZINB log likelihood for one batch."""
    return accumulate(
        counts,
        exposure,
        mu,
        zero_inflation,
        dispersion,
        pi=pi,
        alpha=alpha,
        predicted_mean=predicted_mean,
        track_scores=False,
        track_profile=False,
    ).total_log_likelihood


def zinb_residual_deviance(
    counts: Iterable[int],
    exposure: Any = 1.0,
    mu: Any | None = None,
    zero_inflation: Any = 0.0,
    dispersion: Any = 0.0,
    *,
    pi: Any | None = None,
    alpha: Any | None = None,
    predicted_mean: Any | None = None,
) -> float:
    """Total non-negative ZINB residual deviance for one batch."""
    accumulator = ZINBAccumulator(zero_inflation, dispersion, pi=pi, alpha=alpha)
    accumulator.update(
        counts,
        exposure=exposure,
        mu=mu,
        predicted_mean=predicted_mean,
        _track_scores=False,
        _track_null=False,
        _track_overdispersion=False,
    )
    return accumulator.residual_deviance


def zinb_score_statistics(
    counts: Iterable[int],
    exposure: Any = 1.0,
    mu: Any | None = None,
    zero_inflation: Any = 0.0,
    dispersion: Any = 0.0,
    *,
    pi: Any | None = None,
    alpha: Any | None = None,
    predicted_mean: Any | None = None,
) -> ScoreStatistics:
    """Return the additive score vector for ``(pi, dispersion)``."""
    accumulator = ZINBAccumulator(zero_inflation, dispersion, pi=pi, alpha=alpha)
    accumulator.update(
        counts,
        exposure=exposure,
        mu=mu,
        predicted_mean=predicted_mean,
        _track_profile=False,
    )
    return accumulator.score_statistics


def zinb_overdispersion_test(
    counts: Iterable[int],
    exposure: Any = 1.0,
    mu: Any | None = None,
    zero_inflation: Any = 0.0,
    dispersion: Any = 0.0,
    *,
    pi: Any | None = None,
    alpha: Any | None = None,
    predicted_mean: Any | None = None,
) -> OverdispersionTestResult:
    """Return score-test and likelihood-ratio overdispersion diagnostics."""
    accumulator = ZINBAccumulator(zero_inflation, dispersion, pi=pi, alpha=alpha)
    accumulator.update(
        counts,
        exposure=exposure,
        mu=mu,
        predicted_mean=predicted_mean,
        _track_scores=False,
        _track_deviance=False,
    )
    return accumulator.overdispersion_test


def zinb_overdispersion_statistic(
    counts: Iterable[int],
    exposure: Any = 1.0,
    mu: Any | None = None,
    zero_inflation: Any = 0.0,
    dispersion: Any = 0.0,
    **kwargs: Any,
) -> float:
    """Return only the one-sided overdispersion score statistic."""
    return zinb_overdispersion_test(
        counts,
        exposure,
        mu,
        zero_inflation,
        dispersion,
        **kwargs,
    ).statistic


def zinb_overdispersion_p_value(
    counts: Iterable[int],
    exposure: Any = 1.0,
    mu: Any | None = None,
    zero_inflation: Any = 0.0,
    dispersion: Any = 0.0,
    **kwargs: Any,
) -> float:
    """Return only the one-sided overdispersion score-test p-value."""
    return zinb_overdispersion_test(
        counts,
        exposure,
        mu,
        zero_inflation,
        dispersion,
        **kwargs,
    ).p_value


# Short, conventional aliases.
log_likelihood = zinb_log_likelihood
loglikelihood = zinb_log_likelihood
total_log_likelihood = zinb_log_likelihood
deviance = zinb_residual_deviance
residual_deviance = zinb_residual_deviance
score = zinb_score_statistics
score_statistics = zinb_score_statistics
overdispersion_test = zinb_overdispersion_test
dispersion_test = zinb_overdispersion_test
nb_log_likelihood = zinb_log_likelihood
zinb_logpmf = zinb_log_likelihood
log_pmf = zinb_log_likelihood
