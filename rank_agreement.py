"""多维秩相关矩阵与多指标整体一致度聚合模块（纯标准库）。

提供:
    RankAgreementAggregator: 流式分块喂入、跨块精确汇总的聚合器。
    RankAgreementResult:     矩阵、一致度系数、退化标记等结果。
    compute_rank_agreement / rank_correlation_matrix /
    agreement_coefficient / kendall_w: 一次性便捷函数。

核心约定
--------
1. 成对秩相关为带平均秩（midrank）并列校正的 Spearman rho，其值由
   居中平均秩向量的 Pearson 积得到，数学上恒在 [-1, 1]。
2. 多指标整体一致度为带并列校正的 Kendall W（和谐系数），恒在 [0, 1]。
3. 秩统计在整数缩放域精确累加。令列长为 n，某取值的平均秩为 r，则
   定义整数 Z = 2r - (n + 1)。于是
       Q_j  = sum_i Z_ij^2            （精确整数）
       C_jk = sum_i Z_ij Z_ik         （精确整数）
       rho_jk = C_jk / sqrt(Q_j Q_k)
       W = (sum_j Q_j + 2 sum_{j<k} C_jk) / (d * sum_j Q_j)
   所有充分统计量只依赖取值的相对次序与并列分组计数，因此任意严格单调
   递增映射（指数、十亿级平移等）不改变结果；行置换与分片拼接只改变
   累加次序，不改变统计量。
4. 流式喂入时每列以最窄的紧凑定长数组保存（高并列打分会落到 1/2 字节
   整型），跨块直接拼接，不保留 Python 对象矩阵；Gram 内核优先经
   ctypes 调用系统 BLAS（macOS Accelerate 等）分块 dgemm，不可用时
   回退到基于列联表的精确整数点积路径。

输入数值必须全部有限；维度不一致或出现 NaN/Inf 会抛出
``RankAgreementError``（``ValueError`` 子类）。
"""

from __future__ import annotations

import ctypes
import math
import os
from array import array
from collections import Counter
from typing import Any, Iterable, Sequence

__all__ = [
    "RankAgreementError",
    "RankAgreementResult",
    "RankAgreementAggregator",
    "StreamingRankAgreement",
    "RankCorrelationAggregator",
    "compute_rank_agreement",
    "rank_agreement",
    "aggregate_rank_agreement",
    "multi_rank_correlation",
    "evaluate",
    "rank_and_agreement",
    "rank_correlation_matrix",
    "spearman_matrix",
    "correlation_matrix",
    "rank_correlation",
    "spearman_correlation_matrix",
    "agreement_coefficient",
    "overall_agreement",
    "concordance_coefficient",
    "kendall_w",
]

# CBLAS 枚举常量
_CBLAS_COL_MAJOR = 102
_CBLAS_NO_TRANS = 111
_CBLAS_TRANS = 112

# 流式转置时的子批大小：限制 zip 转置产生的临时迭代器/元组内存。
_SUB_BATCH = 50_000

# BLAS 分块列宽：单个 float64 块缓冲目标约 32 MiB；
# 与 int32 缩放秩列（d*n*4）合计后，百万 x32 峰值仍低于 256 MiB。
_BLOCK_TARGET_BYTES = 32 * 1024 * 1024

_INT_LADDER = ("b", "h", "i", "q")


class RankAgreementError(ValueError):
    """维度不符、非有限值或空输入等契约错误。"""


_dgemm: Any = None
_blas_loaded = False


def _load_dgemm() -> Any:
    """惰性加载 cblas_dgemm；失败返回 None（调用方走纯标准库回退）。"""
    global _dgemm, _blas_loaded
    if _blas_loaded:
        return _dgemm
    _blas_loaded = True
    if os.environ.get("RANK_AGREEMENT_NO_BLAS"):
        _dgemm = None
        return None
    candidates = (
        "/System/Library/Frameworks/Accelerate.framework/Accelerate",
        "libopenblas.so.0",
        "libopenblas.so",
        "libblas.so.3",
        "libblas.so",
        "libblas",
        "libmkl_rt.so.2",
        "libmkl_rt.so",
    )
    for name in candidates:
        try:
            library = ctypes.CDLL(name)
            function = getattr(library, "cblas_dgemm")
        except (OSError, AttributeError):
            continue
        try:
            function.argtypes = [
                ctypes.c_int,  # Order
                ctypes.c_int,  # TransA
                ctypes.c_int,  # TransB
                ctypes.c_int,  # M
                ctypes.c_int,  # N
                ctypes.c_int,  # K
                ctypes.c_double,  # alpha
                ctypes.c_void_p,  # A
                ctypes.c_int,  # lda
                ctypes.c_void_p,  # B
                ctypes.c_int,  # ldb
                ctypes.c_double,  # beta
                ctypes.c_void_p,  # C
                ctypes.c_int,  # ldc
            ]
            function.restype = None
        except (AttributeError, TypeError):
            continue
        _dgemm = function
        return _dgemm
    _dgemm = None
    return None


def _dgemm_gram_block(
    dgemm: Any,
    a_buf: "array[float]",
    n: int,
    ca: int,
    b_buf: "array[float]",
    cb: int,
    out: "array[float]",
) -> None:
    """计算列主序块 Gram：out(ca x cb) = A^T (ca x n) @ B (n x cb)。"""
    dgemm(
        _CBLAS_COL_MAJOR,
        _CBLAS_TRANS,
        _CBLAS_NO_TRANS,
        ca,
        cb,
        n,
        1.0,
        a_buf.buffer_info()[0],
        n,
        b_buf.buffer_info()[0],
        n,
        0.0,
        out.buffer_info()[0],
        ca,
    )


class _CompactColumn:
    """单列紧凑数值缓冲，按取值范围自动提升 array 类型。"""

    __slots__ = ("arr",)

    def __init__(self) -> None:
        self.arr: array = array("b")

    def extend(self, values: Iterable[Any]) -> None:
        arr = self.arr
        start = len(arr)
        try:
            arr.extend(values)
            return
        except (OverflowError, TypeError, ValueError):
            pass
        # array.extend 可能在中途失败并留下部分元素，先回滚到本次之前。
        if len(arr) > start:
            try:
                del arr[start:]
            except (IndexError, TypeError):
                pass
        self._promote(values)

    def _promote(self, values: Iterable[Any]) -> None:
        current = self.arr.typecode
        if current in _INT_LADDER:
            index = _INT_LADDER.index(current)
            for typecode in _INT_LADDER[index + 1 :]:
                promoted = array(typecode)
                try:
                    promoted.extend(self.arr)
                    promoted.extend(values)
                except (OverflowError, TypeError, ValueError):
                    continue
                self.arr = promoted
                return
        float_arr = array("d")
        float_arr.extend(self.arr)
        float_arr.extend(values)
        self.arr = float_arr


class RankAgreementResult:
    """秩相关矩阵与整体一致度结果。

    Attributes:
        n: 样本数。
        dim: 指标列数 d。
        matrix: d x d 对称矩阵（``list[list[float]]``）；对角恒为 1.0，
            常量列对应的非对角元素为 0.0。
        agreement: 多指标整体一致度（并列校正 Kendall W），∈ [0, 1]。
        kendall_w: 与 ``agreement`` 相同的 Kendall W 别名。
        mean_rho: 矩阵上三角（含退化列填充的 0.0）的平均 Spearman rho。
        mean_agreement: ``(1 + mean_rho) / 2``，另一种 [0, 1] 聚合口径。
        degenerate: 每列是否为常量列（True 表示退化）。
        degenerate_columns: 退化列的 0-based 索引元组。
    """

    __slots__ = (
        "n",
        "dim",
        "matrix",
        "agreement",
        "kendall_w",
        "mean_rho",
        "mean_agreement",
        "degenerate",
        "degenerate_columns",
    )

    def __init__(
        self,
        n: int,
        dim: int,
        matrix: Sequence[Sequence[float]],
        agreement: float,
        mean_rho: float,
        mean_agreement: float,
        degenerate: Sequence[bool],
    ) -> None:
        self.n = n
        self.dim = dim
        self.matrix = [list(row) for row in matrix]
        self.agreement = agreement
        self.kendall_w = agreement
        self.mean_rho = mean_rho
        self.mean_agreement = mean_agreement
        self.degenerate = tuple(bool(flag) for flag in degenerate)
        self.degenerate_columns = tuple(
            index for index, flag in enumerate(self.degenerate) if flag
        )

    def to_dict(self) -> dict[str, Any]:
        return {
            "n": self.n,
            "dim": self.dim,
            "matrix": self.matrix,
            "agreement": self.agreement,
            "kendall_w": self.kendall_w,
            "mean_rho": self.mean_rho,
            "mean_agreement": self.mean_agreement,
            "degenerate": list(self.degenerate),
            "degenerate_columns": list(self.degenerate_columns),
        }

    def __repr__(self) -> str:
        return (
            "RankAgreementResult(n={n}, dim={dim}, agreement={w:.12g}, "
            "degenerate={deg})".format(
                n=self.n,
                dim=self.dim,
                w=self.agreement,
                deg=list(self.degenerate_columns),
            )
        )


class RankAgreementAggregator:
    """流式多维秩相关/一致度聚合器。

    典型用法::

        agg = RankAgreementAggregator(dim=32)
        for chunk in row_chunks:           # 每个 chunk 是 n_chunk x d 的行序列
            agg.add_chunk(chunk)
        result = agg.finish()
        result.matrix                      # 32x32 对称矩阵
        result.agreement                   # Kendall W ∈ [0,1]

    也可用 :meth:`add_columns` 直接喂入列式分块，或用 :meth:`merge`
    合并两个聚合器。
    """

    def __init__(self, dim: int | None = None, *, backend: str = "auto") -> None:
        if dim is not None:
            dim = int(dim)
            if dim < 1:
                raise RankAgreementError("维度 dim 必须为正整数")
        if backend not in ("auto", "blas", "pure"):
            raise RankAgreementError("backend 仅支持 'auto' / 'blas' / 'pure'")
        self._d = dim
        self._cols: list[_CompactColumn] = (
            [_CompactColumn() for _ in range(dim)] if dim is not None else []
        )
        self._backend = backend
        self._chunk_count = 0
        self._result: RankAgreementResult | None = None

    @property
    def dim(self) -> int | None:
        return self._d

    @property
    def n(self) -> int:
        return len(self._cols[0].arr) if self._cols else 0

    @property
    def chunk_count(self) -> int:
        return self._chunk_count

    def add_chunk(self, chunk: Iterable[Sequence[Any]]) -> "RankAgreementAggregator":
        """喂入一个行式分块：``chunk`` 为若干行，每行含 d 个数值。"""
        if isinstance(chunk, (list, tuple)):
            rows = chunk
        else:
            rows = list(chunk)
        if len(rows) == 0:
            return self
        self._chunk_count += 1
        chunk_id = self._chunk_count
        d = self._d
        for start in range(0, len(rows), _SUB_BATCH):
            part = rows[start : start + _SUB_BATCH]
            if d is None:
                first_row = part[0]
                try:
                    d = len(first_row)  # type: ignore[arg-type]
                except TypeError as exc:
                    raise RankAgreementError(
                        "第 {} 个分片的首行不是有序序列，无法确定维度".format(chunk_id)
                    ) from exc
                if d < 1:
                    raise RankAgreementError("指标维度必须至少为 1")
                self._d = d
                self._cols = [_CompactColumn() for _ in range(d)]
            for row in part:
                try:
                    row_len = len(row)  # type: ignore[arg-type]
                except TypeError:
                    row_len = -1
                if row_len != d:
                    raise RankAgreementError(
                        "维度不符：第 {} 个分片存在每行 {} 列，期望 {} 列".format(
                            chunk_id, row_len, d
                        )
                    )
            column_index = -1
            try:
                for column_index, column in enumerate(zip(*part)):
                    self._cols[column_index].extend(column)
            except RankAgreementError:
                raise
            except (TypeError, ValueError, OverflowError) as exc:
                raise RankAgreementError(
                    "第 {} 个分片第 {} 列包含无法解析为有限数值的元素: {}".format(
                        chunk_id, column_index + 1, exc
                    )
                ) from exc
        self._result = None
        return self

    add_rows = add_chunk
    add = add_chunk
    update = add_chunk

    def add_row(self, row: Sequence[Any]) -> "RankAgreementAggregator":
        """逐行喂入（便捷接口；大批量请用 :meth:`add_chunk`）。"""
        return self.add_chunk([row])

    def add_columns(self, columns: Iterable[Sequence[Any]]) -> "RankAgreementAggregator":
        """喂入一个列式分块：``columns`` 为 d 列，每列长度为该块样本数。"""
        column_list = list(columns)
        d = self._d
        if d is None:
            d = len(column_list)
            if d < 1:
                raise RankAgreementError("指标维度必须至少为 1")
            self._d = d
            self._cols = [_CompactColumn() for _ in range(d)]
        elif len(column_list) != d:
            raise RankAgreementError(
                "维度不符：列式分块包含 {} 列，聚合器期望 {} 列".format(
                    len(column_list), d
                )
            )
        lengths = {len(column) for column in column_list}
        if len(lengths) != 1:
            raise RankAgreementError("同一列式分块内各列长度不一致: {}".format(sorted(lengths)))
        for index, column in enumerate(column_list):
            try:
                self._cols[index].extend(column)
            except (TypeError, ValueError, OverflowError) as exc:
                raise RankAgreementError(
                    "第 {} 列包含无法解析为有限数值的元素: {}".format(index + 1, exc)
                ) from exc
        self._chunk_count += 1
        self._result = None
        return self

    def merge(self, other: "RankAgreementAggregator") -> "RankAgreementAggregator":
        """合并另一个聚合器已累积的全部紧凑列（跨分片/跨进程汇总）。"""
        if not isinstance(other, RankAgreementAggregator):
            raise TypeError("merge 只接受 RankAgreementAggregator 实例")
        if self._d is None:
            if other._d is None:
                return self
            self._d = other._d
            self._cols = [_CompactColumn() for _ in range(other._d)]
        if other._d != self._d:
            raise RankAgreementError(
                "无法合并：两个聚合器维度分别为 {} 和 {}".format(self._d, other._d)
            )
        for target, source in zip(self._cols, other._cols):
            target.extend(source.arr)
        self._chunk_count += other._chunk_count
        self._result = None
        return self

    def finish(self) -> RankAgreementResult:
        """汇总全部已喂入数据并返回 :class:`RankAgreementResult`。"""
        if self._result is not None:
            return self._result
        d = self._d
        if d is None or not self._cols:
            raise RankAgreementError("尚未喂入任何样本，无法计算秩相关")
        n = len(self._cols[0].arr)
        if n == 0:
            raise RankAgreementError("样本数为 0，无法计算秩相关")
        for index, column in enumerate(self._cols):
            if len(column.arr) != n:
                raise RankAgreementError(
                    "各列样本数不一致：第 1 列为 {}，第 {} 列为 {}".format(
                        n, index + 1, len(column.arr)
                    )
                )

        zcols: list[array] = [None] * d  # type: ignore[list-item]
        q2 = [0] * d
        degenerate = [False] * d
        for j, column in enumerate(self._cols):
            arr = column.arr
            frequency = Counter(arr)
            z_map: dict[Any, int] = {}
            sum_q = 0
            cumulative = 0
            for value in sorted(frequency):
                if isinstance(value, float) and not math.isfinite(value):
                    raise RankAgreementError(
                        "第 {} 列包含非有限值（NaN/Inf）；秩相关要求全部为有限数值".format(
                            j + 1
                        )
                    )
                count = frequency[value]
                # Z = 2 * midrank - (n + 1)；midrank = cumulative + (count+1)/2
                z = 2 * cumulative + count + 1 - (n + 1)
                z_map[value] = z
                sum_q += count * z * z
                cumulative += count
            if cumulative != n:
                raise RankAgreementError("第 {} 列计数汇总异常".format(j + 1))
            q2[j] = sum_q
            degenerate[j] = len(frequency) == 1 or sum_q == 0
            # map + array 构造把逐格查表/转换放在 C 层循环，避免 32M 次
            # Python 字节码迭代；z_map.get 对全部取值必然命中。
            try:
                zcols[j] = array("i", map(z_map.get, arr))
            except OverflowError:
                zcols[j] = array("q", map(z_map.get, arr))

        # 保留紧凑列缓冲：finish 结果会缓存；若宿主在 finish 后继续喂入或
        # merge，聚合器仍可在完整累积数据上重新汇总。高并列基准下原始列
        # 为 1 字节/样本，32 列仅约 32 MiB，配合分块 Gram 仍在内存预算内。

        gram = self._gram_matrix(zcols)
        result = self._build_result(n, d, q2, degenerate, gram)
        self._result = result
        return result

    def _gram_matrix(self, zcols: Sequence[array]) -> list[list[float]]:
        d = len(zcols)
        dgemm = None if self._backend == "pure" else _load_dgemm()
        if dgemm is not None:
            try:
                return self._gram_blas(dgemm, zcols)
            except (ctypes.ArgumentError, OSError, MemoryError):
                pass
        return self._gram_exact(zcols)

    def _gram_blas(self, dgemm: Any, zcols: Sequence[array]) -> list[list[float]]:
        d = len(zcols)
        gram = [[0.0] * d for _ in range(d)]
        n = len(zcols[0])
        block = max(1, min(8, _BLOCK_TARGET_BYTES // max(1, n * 8)))
        blocks = [(start, min(start + block, d)) for start in range(0, d, block)]
        for ai, (a, b) in enumerate(blocks):
            block_a = self._float_block(zcols, a, b)
            ca = b - a
            for bi in range(ai, len(blocks)):
                c, e = blocks[bi]
                cb = e - c
                block_b = block_a if bi == ai else self._float_block(zcols, c, e)
                output = array("d", [0.0]) * (ca * cb)
                _dgemm_gram_block(dgemm, block_a, n, ca, block_b, n, cb, output)
                for i in range(ca):
                    for j in range(cb):
                        value = output[i + j * ca]
                        gram[a + i][c + j] = value
                        gram[c + j][a + i] = value
                if bi != ai:
                    del block_b
            del block_a
        return gram

    @staticmethod
    def _float_block(zcols: Sequence[array], a: int, b: int) -> array:
        buffer = array("d")
        for j in range(a, b):
            buffer.extend(array("d", zcols[j]))
        return buffer

    @staticmethod
    def _gram_exact(zcols: Sequence[array]) -> list[list[float]]:
        """无 BLAS 时的精确整数列联表 Gram（小数据回退路径）。"""
        d = len(zcols)
        gram = [[0.0] * d for _ in range(d)]
        for j in range(d):
            gram[j][j] = float(sum(z * z for z in zcols[j]))
        for j in range(d):
            zj = zcols[j]
            for k in range(j + 1, d):
                contingency = Counter(zip(zj, zcols[k]))
                cross = 0
                for (zj_value, zk_value), count in contingency.items():
                    cross += count * zj_value * zk_value
                gram[j][k] = float(cross)
                gram[k][j] = float(cross)
        return gram

    @staticmethod
    def _build_result(
        n: int,
        d: int,
        q2: Sequence[int],
        degenerate: Sequence[bool],
        gram: Sequence[Sequence[float]],
    ) -> RankAgreementResult:
        matrix = [[0.0] * d for _ in range(d)]
        for j in range(d):
            matrix[j][j] = 1.0
        for j in range(d):
            for k in range(j + 1, d):
                if degenerate[j] or degenerate[k] or q2[j] == 0 or q2[k] == 0:
                    rho = 0.0
                else:
                    denominator = math.sqrt(q2[j]) * math.sqrt(q2[k])
                    rho = gram[j][k] / denominator if denominator > 0.0 else 0.0
                    if rho > 1.0:
                        rho = 1.0
                    elif rho < -1.0:
                        rho = -1.0
                    # 理论上完全单调（含同构并列）的对，浮点舍入可能给出
                    # 1±1e-16；在远小于 1e-10 容差的窗口内吸附到精确边界。
                    if rho >= 1.0 - 1e-12:
                        rho = 1.0
                    elif rho <= -1.0 + 1e-12:
                        rho = -1.0
                    if not math.isfinite(rho):
                        rho = 0.0
                matrix[j][k] = rho
                matrix[k][j] = rho

        total_q = sum(q2)
        if total_q == 0:
            agreement = 1.0
        else:
            cross_sum = math.fsum(
                gram[j][k] for j in range(d) for k in range(j + 1, d)
            )
            numerator = float(total_q) + 2.0 * cross_sum
            denominator = float(d) * float(total_q)
            agreement = numerator / denominator
            if agreement > 1.0:
                agreement = 1.0
            elif agreement < 0.0:
                agreement = 0.0
            if not math.isfinite(agreement):
                agreement = 1.0

        pair_count = d * (d - 1) // 2
        if pair_count:
            mean_rho = math.fsum(
                matrix[j][k] for j in range(d) for k in range(j + 1, d)
            ) / pair_count
        else:
            mean_rho = 1.0
        mean_agreement = 0.5 * (1.0 + mean_rho)
        if mean_agreement > 1.0:
            mean_agreement = 1.0
        elif mean_agreement < 0.0:
            mean_agreement = 0.0

        return RankAgreementResult(
            n=n,
            dim=d,
            matrix=matrix,
            agreement=agreement,
            mean_rho=mean_rho,
            mean_agreement=mean_agreement,
            degenerate=degenerate,
        )


# 语义别名
StreamingRankAgreement = RankAgreementAggregator
RankCorrelationAggregator = RankAgreementAggregator


def compute_rank_agreement(
    data: Iterable[Sequence[Any]],
    dim: int | None = None,
    *,
    columns: bool = False,
    backend: str = "auto",
) -> RankAgreementResult:
    """一次性计算：``data`` 默认是 n x d 行序列；``columns=True`` 时为 d 列。"""
    aggregator = RankAgreementAggregator(dim=dim, backend=backend)
    if columns:
        aggregator.add_columns(data)
    else:
        aggregator.add_chunk(data)
    return aggregator.finish()


rank_agreement = compute_rank_agreement
aggregate_rank_agreement = compute_rank_agreement
multi_rank_correlation = compute_rank_agreement
evaluate = compute_rank_agreement


def rank_and_agreement(
    data: Iterable[Sequence[Any]],
    dim: int | None = None,
    *,
    columns: bool = False,
    backend: str = "auto",
) -> tuple[list[list[float]], float]:
    """便捷返回 ``(矩阵, Kendall W 一致度)``。"""
    result = compute_rank_agreement(
        data, dim=dim, columns=columns, backend=backend
    )
    return result.matrix, result.agreement


def rank_correlation_matrix(
    data: Iterable[Sequence[Any]],
    dim: int | None = None,
    *,
    columns: bool = False,
    backend: str = "auto",
) -> list[list[float]]:
    """返回严格对称、对角恒为 1 的 Spearman 秩相关矩阵。"""
    return compute_rank_agreement(
        data, dim=dim, columns=columns, backend=backend
    ).matrix


spearman_matrix = rank_correlation_matrix
correlation_matrix = rank_correlation_matrix
rank_correlation = rank_correlation_matrix
spearman_correlation_matrix = rank_correlation_matrix


def agreement_coefficient(
    data: Iterable[Sequence[Any]],
    dim: int | None = None,
    *,
    columns: bool = False,
    method: str = "kendall_w",
    backend: str = "auto",
) -> float:
    """返回多指标整体一致度系数（默认并列校正 Kendall W ∈ [0,1]）。

    ``method="mean_spearman"`` 时返回 ``(1 + 平均成对 rho) / 2``。
    """
    result = compute_rank_agreement(
        data, dim=dim, columns=columns, backend=backend
    )
    if method in ("kendall_w", "w", "concordance", "kendall"):
        return result.agreement
    if method in ("mean_spearman", "mean_rho", "pairwise"):
        return result.mean_agreement
    raise RankAgreementError(
        "未知 method={!r}，支持 'kendall_w' 或 'mean_spearman'".format(method)
    )


overall_agreement = agreement_coefficient
concordance_coefficient = agreement_coefficient


def kendall_w(
    data: Iterable[Sequence[Any]],
    dim: int | None = None,
    *,
    columns: bool = False,
    backend: str = "auto",
) -> float:
    """计算带并列校正的 Kendall W 整体一致度系数。"""
    return compute_rank_agreement(
        data, dim=dim, columns=columns, backend=backend
    ).agreement


def _benchmark() -> None:
    import random
    import resource
    import time

    n_rows = 1_000_000
    d = 32
    distinct = 6
    rng = random.Random(20261210)
    # 高度离散：约 82% 样本落在取值 0/1 两个高频档，其余分散在少量取值。
    def draw() -> int:
        roll = rng.random()
        if roll < 0.46:
            return 0
        if roll < 0.82:
            return 1
        if roll < 0.92:
            return 2
        if roll < 0.97:
            return 3
        return 4 + rng.randrange(distinct - 4)

    aggregator = RankAgreementAggregator(dim=d)
    fed = 0
    feed_elapsed = 0.0
    chunk_size = 50_000
    while fed < n_rows:
        size = min(chunk_size, n_rows - fed)
        chunk = [
            [draw() for _ in range(d)]
            for _ in range(size)
        ]
        feed_started = time.perf_counter()
        aggregator.add_chunk(chunk)
        feed_elapsed += time.perf_counter() - feed_started
        fed += size

    finish_started = time.perf_counter()
    result = aggregator.finish()
    finish_elapsed = time.perf_counter() - finish_started
    total_elapsed = feed_elapsed + finish_elapsed

    max_rss = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    rss_mb = max_rss / (1024 * 1024) if os.uname().sysname == "Darwin" else max_rss / 1024
    offdiag = [
        result.matrix[i][j]
        for i in range(d)
        for j in range(i + 1, d)
    ]
    print("rows={} dim={} distinct~={}".format(n_rows, d, distinct))
    print("feed+aggregate  total={:.3f}s  feed={:.3f}s  finish={:.3f}s".format(
        total_elapsed, feed_elapsed, finish_elapsed
    ))
    print("agreement(Kendall W)={:.10f}  mean_rho={:.10f}".format(
        result.agreement, result.mean_rho
    ))
    print(
        "matrix symmetric={} diag_all_one={} offdiag_range=[{:.6f},{:.6f}]".format(
            all(
                result.matrix[i][j] == result.matrix[j][i]
                for i in range(d)
                for j in range(d)
            ),
            all(result.matrix[i][i] == 1.0 for i in range(d)),
            min(offdiag),
            max(offdiag),
        )
    )
    print("peak RSS ~= {:.1f} MiB (ru_maxrss={})".format(rss_mb, max_rss))


if __name__ == "__main__":
    _benchmark()
