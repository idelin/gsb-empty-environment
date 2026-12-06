科学数据接入网关与图像预处理服务摄取不可信 FITS（Flexible Image Transport System）文件时，攻击者常篡改 80 字节头卡中的维度关键字或变长数组堆区描述符，触发 64 位整数回绕、超大分配与堆区越界读。请用 C++17 纯标准库编写可嵌入文件摄取管线的 FITS 安全校验与阻断库，供前端解析服务调用。

不可信输入由若干 2880 字节对齐的 HDU（Header and Data Unit）组成：每段头块由 80 字节定长 ASCII 卡序列构成直至 `END` 卡，紧跟 2880 字节补齐的数据块。库须解析 Primary HDU 与扩展 HDU（`XTENSION = 'IMAGE'`/`'TABLE'`/`'BINTABLE'`），校验 `SIMPLE`、`BITPIX`、`NAXIS`、`NAXIS1`..`NAXISn`、`PCOUNT`、`GCOUNT`、`TFIELDS`、`TFORMn` 与 `THEAP`。

必须拦截的漏洞面：
1. 关键字顺序与语法走私：校验 Primary HDU 必选关键字顺序与唯一性，阻断缺失 `END` 卡、控制字符注入、重复冲突声明及非法 `BITPIX`（仅允许 `8, 16, 32, 64, -32, -64`）。
2. 维度乘积回绕与体积伪造：计算 `(|BITPIX|/8) * GCOUNT * (PCOUNT + prod(NAXIS_i))` 时全程无符号安全乘加防溢出，阻断负维度、超大 `NAXIS` 及声明体积超出剩余字节或配额。
3. `BINTABLE` 堆区越界：解析 `P`/`Q` 变长数组列时校验 `(count, heap_offset)` 叠加 `THEAP` 后严格落于 `PCOUNT` 堆区内，阻断负偏移、回绕与跨 HDU 越界。

交付 C++17 源码、头文件、构建配置与单元测试，覆盖合法多 HDU 样本及维度溢出、关键字走私、截断块与堆区越界阻断。
