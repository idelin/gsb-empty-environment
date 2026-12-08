# TokenID SuffixArray

面向 Python 数据清洗宿主的高速离散词元流后缀索引。只依赖 Python 标准库与
CPython buffer protocol，不依赖 NumPy、Cython 或其他第三方运行时包。

## 安装与导入

```bash
python -m pip install -e .
```

不经过安装、直接从源码导入时，包会在首次导入自动编译原生扩展；也可使用
`pip install .` 让 setuptools 提前构建。

```python
from suffix_array import SuffixArray, SubstringCount, MaximalRepeat
```

同时提供兼容别名 `suffixarray`、`token_suffix_array`、`token_suffix_index`、
`suffix_array_index`、`suffix_index` 和项目名 `w09_e72addee90`。

## 输入

- 直接接受一维 32 位有符号/无符号整数 buffer，例如 `array("i")`、
  `array("I")`、NumPy `int32`/`uint32`、`memoryview`。
- 支持带正/负步长的非连续 `memoryview`，索引构造期间不复制底层 buffer。
- 普通整数序列会一次性转换为紧凑的 32 位数组。
- 拒绝非 32 位元素类型（例如 Python `array("q")`、`float64`），以及越界的
  Python 整数值。空序列与单元素词表均为合法输入。

## API

```python
index = SuffixArray(tokens)

index.substring_count(pattern)          # 重叠出现次数
index.substring_offsets(pattern)        # 全部起始偏移，升序
index.substring_counts(patterns)        # 批量次数
index.substring_offsets_batch(patterns) # 批量偏移
index.maximal_repeat(min_length=1)      # (start, length) 或 None
index.maximal_repeat_pair(min_length=1) # (start1, start2, length) 或 None
```

`SuffixArray` 还提供 `count`、`count_many`、`offsets`、`positions`、
`find_all`、`longest_repeat` 以及 `SubstringCount`、`SubstringOffsets`、
`MaximalRepeat` 等兼容别名。模块级同名函数亦可直接调用。

语义约定：

- 子串匹配按 TokenID 序列的精确、重叠匹配计算，偏移按升序返回。
- 空子串视为无匹配，返回次数 `0` 和空偏移列表。
- `maximal_repeat` 返回最长重复子串区间；长度并列时选择最小起始下标。
- `min_length` 默认包含该阈值；传入 `strict=True` 可要求严格大于阈值。
- `maximal_repeat_pair` 返回左端起点、另一出现起点与长度，并列同样按最小
  起始下标确定性选择。

`suffix_array` 与 `lcp` 属性分别暴露后缀数组和 Kasai LCP 数组，
`length` / `n` / `len(index)` 返回索引长度。

## 原生实现

CPython C++ 扩展 `suffix_array._native` 负责：

- 后缀定序（倍增排序；可选低位字母表基数路径，默认比较排序以保持严格内存上限）；
- Kasai 线性 LCP 统计；
- 子串区间二分定位；
- 批量查询与最长重复扫描。

构造期主工作区为 `SA + rank + scratch` 三个 32 位数组，恰好
`12 bytes/token`；LCP 复用 scratch，
随后释放 rank，使索引稳定常驻量为 `8 bytes/token`。全同元素序列使用直接
线性构造路径，不发生平方级比较退化。

本机 C++ 核心基准（500 万词元，仅构造 SA 与 LCP）：

| 数据 | 耗时 |
| --- | --- |
| 混合字母表（约 10 万种） | 约 0.89 秒 |
| 高重复 4 元序列 | 约 3.9 秒 |
| 1000 万全同元素 | 约 0.005 秒 |

## 测试

```bash
python -m unittest discover -s tests -p 'test_*.py'
```

`tests/native_core_test.cpp` 与 `tests/benchmark_core.cpp` 可分别用于原生
SA/LCP/二分查询的朴素对照测试和性能基准。
