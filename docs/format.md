# RPM v4 线格式与检测规则对照

本文档记录 `rpmscan` 实现所依据的二进制布局与判定公式，便于宿主集成与
审计。所有多字节整数均为大端（network byte order）。

## 1. 文件总体布局

```
Offset 0        Lead（固定 96 字节）
Offset 96       Signature Header（Header 结构，长度 = 16 + 16*nindex_sig + hsize_sig）
                随后填充 0x00 至相对文件起点的 8 字节边界
mainOffset      Main Header（Header 结构，长度 = 16 + 16*nindex_main + hsize_main）
mainHeaderEnd   Payload（文件剩余全部字节，长度 = fileSize - mainHeaderEnd）
```

Lead 字段偏移：

| 偏移 | 长度 | 字段 | 校验 |
| --- | --- | --- | --- |
| 0 | 4 | magic | `ED AB EE DB` |
| 4 | 1 | major | `3` |
| 5 | 1 | minor | `0` |
| 6 | 2 | type | `0`（二进制）或 `1`（源码） |
| 8 | 2 | archnum | 不强制 |
| 10 | 66 | name | 66 字节内必须存在 `0x00` |
| 76 | 2 | osnum | 不强制 |
| 78 | 2 | signature_type | `5` |
| 80 | 16 | reserved | 不强制 |

## 2. Header 结构（Signature 与 Main 相同）

```
Header Intro (16):
  u32 magic   = 0x8EAD E801
  u32 reserved = 0
  u32 nindex
  u32 hsize
Index entries (nindex * 16), each:
  u32 tag
  u32 type        # 1 CHAR, 2 INT8, 3 INT16, 4 INT32, 5 INT64,
                  # 6 STRING, 7 BIN, 8 STRING_ARRAY, 9 I18NSTRING
  s32 offset     # 相对数据区起点；区域尾标使用负值
  u32 count
Data region (hsize bytes)
```

解析前先以 64 位运算校验 `16 + 16*nindex + hsize <= 剩余字节`，否则判定
`HeaderTruncated` 并停止该 Header 的解析；后续所有数据访问均在已校验跨度
内进行。

## 3. 不可变区域（Immutable Region）

采用上游 RPM v4 的区域尾标语义（与任务公式一致）：

1. Signature Header 中 `RPMSIGTAG_HEADERSIGNATURES = 62`；Main Header 中
   `RPMTAG_HEADERIMMUTABLE = 63`。
2. 该 tag 的**外层索引项**为 `type=BIN(7)`、`count=16`，其（非负）`offset`
   指向数据区内的 16 字节**区域尾标**；`[offset, offset+16)` 必须落在
   `[0, hsize)` 内。
3. 尾标本身是一条 16 字节索引记录：
   - `tag` 必须等于区域 tag（62 或 63）；
   - `type` 必须为 `BIN(7)`；
   - `count` 必须为 `16`；
   - `offset` 为有符号 32 位，合法值为 `-ril * 16`，其中
     `ril = -offset / 16` 必须整除且 `1 <= ril <= nindex`；
   - 合规的完整不可变头满足 `ril == nindex`。
4. 攻击模型：签名后追加/替换索引项以走私未签名标签时，当前 `nindex` 大于
   尾标编码的 `ril`，触发 `RegionRilMismatch`；伪造正偏移、非 16 倍数、
   越界尾标、错误类型/长度、重复 tag 分别触发对应错误码。

## 4. 数据区完整性

- 对齐：`INT16/INT32/INT64` 的 `offset` 分别模 `2/4/8` 为 0。
- 长度：固定宽度类型有效长度 `count * elem_size` 使用溢出检查；
  `offset + length <= hsize`。
- 重叠：为每个索引项计算数据坐标有效区间（字符串类型为从偏移到第 `count`
  个 NUL 之后；无法终止时保守取到 `hsize`），排序扫描检测任意重叠。
- 字符串：`STRING` 的 `count` 约定为 1；`STRING_ARRAY`/`I18NSTRING` 的
  `count` 即字符串条数；逐条在 `[offset, hsize)` 内查找 `0x00`，缺失即
  `StringUnterminated`。
- 重复 tag：同一 Header 内 tag 出现多次即 `DuplicateTag`（覆盖/走私风险）。

## 5. SHA-256 完整性

`RPMSIGTAG_SHA256 = 273`（Signature Header，`STRING`，64 个十六进制
字符）。摘要覆盖 **Main Header 的原始字节流**
`[mainOffset, mainOffset + 16 + 16*nindex_main + hsize_main)`，即 Intro、
全部索引项与数据区的逐字节序列；与内置 SHA-256 的小写十六进制结果
（大小写不敏感比较）不一致即 `Sha256Mismatch`。

## 6. 文件表与路径

| Tag | 数值 | 类型 | 含义 |
| --- | --- | --- | --- |
| `RPMTAG_DIRINDEXES` | 1116 | INT32[] | 每个文件对应的 DIRNAMES 下标 |
| `RPMTAG_BASENAMES` | 1117 | STRING_ARRAY | 每个文件的基名 |
| `RPMTAG_DIRNAMES` | 1118 | STRING_ARRAY | 目录名（夹具中每文件一条） |
| `RPMTAG_FILESIZES` | 1028 | INT32[] | 每个文件大小（旧） |
| `RPMTAG_LONGFILESIZES` | 5008 | INT64[] | 每个文件大小（64 位，优先） |
| `RPMTAG_FILEMODES` | 1030 | INT16[] | 每个文件模式 |

规则：

- `DIRINDEXES`、`BASENAMES`、`DIRNAMES` 与尺寸表的索引 `count` 严格相等；
  `FILEMODES` 存在时其 count 同样必须相等。
- 每个 `DIRINDEXES[i] < DIRNAMES.count`，否则 `DirIndexOutOfRange`。
- 目标路径 `path = DIRNAMES[DIRINDEXES[i]] + BASENAMES[i]`：
  - `BASENAMES[i]` 为空 → `EmptyBasename`；
  - `path` 不以 `/` 开头 → `PathNotAbsolute`；
  - 按 `/` 切分后任一组分恰为 `..` → `PathTraversal`；
  - 拼接结果重复 → `DuplicatePath`。
- 尺寸累加按 64 位溢出检查（`LONGFILESIZES` 两项 `UINT64_MAX + 1` 触发
  `FileSizeOverflow`）。

## 7. 签名尺寸记账

- `RPMSIGTAG_SIZE = 1000`（通常 INT32）与 `RPMSIGTAG_PAYLOADSIZE = 1019`
  （整数族）存在时，其首元素数值必须等于 Main Header 之后的实际剩余字节数
  `fileSize - mainHeaderEnd`；不符分别给出 `SignatureSizeMismatch` /
  `PayloadSizeMismatch`。标签缺失不报错（可选签名标签），但 SHA-256 标签
  缺失/畸形/不匹配为硬错误。
