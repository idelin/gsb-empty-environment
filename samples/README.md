# 预生成测试样本

这些镜像由 `tools/gen_samples.cpp` 配合 `tests/image_builder.hpp` 逐字节构造，
用于手动验证 CLI 与库的检出能力。重新生成：

```sh
cmake --build ../build --target gen_samples   # 或在工程根目录已构建后：
./build/gen_samples samples
```

| 文件 | 攻击/验证点 | 主要规则 | CLI 退出码 |
| --- | --- | --- | --- |
| `normal.iso` | 干净 PVD+SVD、路径表、SP/NM/安全 SL、无环 CE 链 | （无发现） | 0 |
| `reloc_benign.iso` | 规范 CL/PL/RE 深度重定位（误报对照） | （无发现） | 0 |
| `ce_cycle.iso` | CE 窗口 A→B→A 环路 | `ISO9660-CE-CYCLE` | 1 |
| `ce_oob.iso` | CE 窗口跨扇区越过镜像末尾 | `ISO9660-CE-OOB` | 1 |
| `cl_loop.iso` | CL 条目在 LBA 40/50 间成环 | `ISO9660-RELOC-CYCLE` | 1 |
| `pl_loop.iso` | 两个 `..` 记录的 PL 指针互指成环 | `ISO9660-RELOC-CYCLE` | 1 |
| `overlap.iso` | 文件/目录与同 LBA 目录扇区区间重叠别名 | `ISO9660-SECTOR-OVERLAP` | 1 |
| `nm_attacks.iso` | NM 内嵌 NUL 与 `../` 路径逃逸 | `ISO9660-NM-NUL-INJECTION` / `ISO9660-NM-PATH-ESCAPE` | 1 |
| `sl_escape.iso` | 深目录中 5 个 PARENT 组件逃出根 | `ISO9660-SL-PATH-ESCAPE` | 1 |
| `sl_nul.iso` | SL 组件文本内嵌 NUL | `ISO9660-SL-NUL-INJECTION` | 1 |
| `sl_component_oob.iso` | SL 组件长度声明超出条目 | `ISO9660-SUSP-MALFORMED` | 1 |
| `endian_disguise.iso` | PVD/目录记录/CL/CE 双端值不一致 | `ISO9660-ENDIAN-MISMATCH` | 1 |
| `integer_overflow.iso` | 0xFFFFFF00 LBA + 0xFFFFFFFF 长度 | `ISO9660-INTEGER-OVERFLOW` / `ISO9660-EXTENT-OOB` | 1 |

所有样本均为确定性字节构造，单元测试 `tests/test_attacks.cpp` 对其规则、计数与
精确偏移有断言；`ctest` 中的 `cli_*` 用例覆盖 CLI 退出码。
