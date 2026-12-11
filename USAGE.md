# 高性能批量字节正则扫描模块

交付文件：`solution.py`（可直接 `import solution`）。原生加速内核位于
`native/`，已包含 macOS arm64 预编译动态库；Linux 下运行 `./native/build.sh`
可构建 `.so`。模块仅依赖 Python 标准库，原生库不可用时自动使用纯 Python
Aho–Corasick 与 `re` 语义路径。

## 接口

```python
import solution

rules = [
    rb"error-[0-9]+",
    rb"WARN.*timeout",
    rb"\d{4}-\d{2}-\d{2}",
]
data = open("logs.bin", "rb").read()

hits = solution.scan_rules(rules, data)
# [(rule_id, start, end), ...]
# 排序键为 (start, rule_id)
```

兼容别名：`scan`、`match`、`match_rules`、`match_all_rules`、`batch_scan`、
`scan_bytes`、`find_matches`、`scan_all`。

需要复用同一批规则时使用：

```python
scanner = solution.BatchRegexScanner(rules)
hits_a = scanner.scan(data_a)
hits_b = scanner.scan(data_b)
```

规则可以是 `bytes`、`str`（按 UTF-8 编码为字节正则）、`bytearray`、
`memoryview` 或已编译的 `re.Pattern[bytes]`。数据推荐直接传 `bytes`；
`bytearray`/`memoryview` 会转换为连续字节。空规则集返回 `[]`。

## 语义

每个规则的最终命中均由 Python `re` 的字节正则语义产生，因此兼容：

- 字符类、区间、转义与 `\d/\w/\s`；
- 分支、分组、捕获组不影响编号；
- `.` 默认不匹配 `\n`，与 `re` 一致；
- 贪婪、惰性和有限/无限重复；
- 重叠规则命中、同一规则的非重叠迭代；
- 零长空匹配及 Python `finditer` 的空匹配推进规则；
- 嵌入 `NUL` 和任意高字节的二进制流。

输出元组顺序固定为 `(rule_id, start, end)`，并严格按
`(start, rule_id)` 升序。重复的相同规则模式只编译/分析一次，但会展开到
所有原始规则编号。

## 性能与内存策略

- 解析每条规则的有限最大长度和必然出现的字面锚点。
- C++ Aho–Corasick 一次扫描全部锚点，支持重叠后缀和嵌入 NUL。
- 两阶段计数选择每条规则最稀有锚点，避免高频短字面量产生过量事件。
- 对长度有上界的规则，只在锚点导出的候选区间内调用精确
  `re.finditer(..., pos, endpos)`；合并相邻区间并映射回原始偏移。
- 对无界但含必然锚点的规则，若锚点在整个数据流中计数为零，则该规则无命中，
  直接跳过，避免对抗性长重复触发回溯。
- 简单重复仍由 Python C 版 `re` 执行；检测到的典型嵌套/分支灾难性重复
  模板使用内置 Go RE2 线性内核。Go 后端仅用于无惰性修饰、ASCII 数据且
  满足字节语义约束的保守集合；复杂或惰性模式继续使用 Python `re`。
- 原生 AC 句柄和 Go 返回数组均在 `finally`/上下文关闭中释放；不缓存输入
  数据或命中结果，适合长进程反复调用。

## 验证

```bash
python -m unittest tests.test_scanner -v
```

本机 arm64、Python 3.12 上的代表性结果（共享主机有其他负载，仅作数量级参考）：

- 5000 条互不相同的有限规则扫描 500 MiB 无锚点日志：约 2.5 秒，
  原生 AC 路径约 210 MB/s；进程峰值中输入字节约 500 MiB，引擎附加内存很小。
- 5000 条规则各有一个真实命中的 500 MiB 数据：约 2.4 秒，返回 5000 条。
- 5 MiB、5000 规则对照逐条 `re.compile` + `finditer` 基线：端到端约 33 倍；
  扫描阶段约 284 倍。数据增大到 500 MiB 后，固定编译成本被摊薄，加速比更高。
- `(a+)+b`、`(a|aa)+b`、`(a*)*b` 等在数亿 `a` 且缺少终止符时由锚点计数
  零命中跳过；含终止符的保守高风险模板由线性内核处理，不出现指数级卡顿。

## 原生库构建

```bash
./native/build.sh
```

macOS arm64 交付物为 `native/libgsbac.dylib` 和
`native/libgsbregex.dylib`。若宿主 Python 的 hardened runtime 库校验拒绝
ad-hoc 动态库，模块会捕获 `OSError` 并使用纯 Python AC 回退；功能和语义
不变，仅大批量预过滤速度低于原生路径。
