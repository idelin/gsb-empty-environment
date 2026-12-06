# M68040 MMU 隔离组件

这是一个仅依赖 C++17 标准库的 M68040/M68060 页式 MMU 翻译与保护组件。它面向仿真内核，不持有客户机 RAM，也不依赖宿主字节序；描述符和寄存器字节流均按大端序解析。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

若本机 CMake 选择了无法工作的编译器包装器，可显式指定工具链，例如：

```sh
cmake -S . -B build \
  -DCMAKE_CXX_COMPILER=/Library/Developer/CommandLineTools/usr/bin/clang++ \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib \
  -DCMAKE_LINKER=/Library/Developer/CommandLineTools/usr/bin/ld
```

## 接入方式

客户机物理内存通过 `m68040::PhysicalMemory::readBytes` 注入。组件只读取描述符，不修改表项或 U/M 位：

```cpp
class GuestBus final : public m68040::PhysicalMemory {
public:
    bool readBytes(std::uint32_t address,
                   std::uint8_t* destination,
                   std::size_t length) override {
        // 越界、无映射设备等返回 false。
        return copyFromGuestPhysical(address, destination, length);
    }
};

GuestBus bus;
m68040::M68040Mmu mmu(bus);
mmu.setTc(0x8000);                 // E=1, 4KB 页
mmu.setSrp(supervisorRootPhysical);
mmu.setUrp(userRootPhysical);

const auto result = mmu.translate(
    logicalAddress,
    m68040::AccessType::DataWrite,
    m68040::Privilege::User,
    4);
if (!result.ok) {
    raiseBusError(result.fault, result.faultAddress,
                  result.faultDescriptorAddress);
}
// result.physicalAddress 是首个页段的物理地址。
// 跨页访问时 result.segments[0..segmentCount) 给出各页段。
```

寄存器写入既可传已装配的整数，也可直接传大端字节：

```cpp
const std::uint8_t tcBytes[2] = {0x80, 0x00};
mmu.setTcFromBigEndian(tcBytes, sizeof(tcBytes));
const std::uint8_t srpBytes[4] = {0x00, 0x00, 0x10, 0x00};
mmu.setSrpFromBigEndian(srpBytes, sizeof(srpBytes));
```

`translate` 一次最多接受跨两个页面的多字节访问。所有页面先完成翻译与权限检查，任何一页失败都不会返回部分页段，调用方应整次中止并触发总线错误。

## 已实现的硬件不变量

- `TC[15]=E` 控制页式翻译，`TC[14]=P` 选择 4KB (`0`) 或 8KB (`1`)。
- 取指只查 `ITT0`、`ITT1`；数据只查 `DTT0`、`DTT1`。同类寄存器按 0、1 顺序首次命中。
- TTR 命中为恒等映射，并强制执行 `W` 写保护；`S` 域为 `00` 仅用户、`01` 仅监管、`10`/`11` 两者。未命中且页式翻译关闭时使用默认恒等映射。与 68040 一致，页式翻译关闭不会关闭 TTR。
- 监管访问使用 `SRP`，用户访问使用 `URP`。
- 4KB 地址切分为 `7+7+6`，8KB 为 `7+7+5`；Root/Pointer 表为 512 字节，页表按 256 字节对齐边界校验。
- 所有表、表项和目标描述符地址均检查 32 位物理边界，拒绝回绕。
- Root/Pointer/页描述符的 `W` 位逐级 OR；父级只读不能被叶子描述符重新放开。
- 用户访问 `S=1` 页立即失败；写或读改写访问命中累积只读属性立即失败。
- 页级 `PDT=10` 只允许一次间接跳转。目标仍为间接描述符时返回 `IndirectChain`，不会继续遍历。

## 描述符位布局

| 描述符 | 关键字段 |
| --- | --- |
| Root/Pointer | `[31:9]` 表地址，`[3]` U，`[2]` W，`[1:0]` UDT |
| 4KB Page | `[31:12]` 物理页，`[10]` G，`[7]` S，`[6:5]` CM，`[4]` M，`[3]` U，`[2]` W，`[1:0]` PDT |
| 8KB Page | `[31:13]` 物理页，`[11]` G，`[8]` S，`[7:6]` CM，`[5]` M，`[4]` U，`[3]` W，`[1:0]` PDT |
| Indirect Page | `[31:2]` 目标页描述符物理地址，`[1:0]=10` |

UDT/PDT 编码：`00` 无效；`01`、`11` 常驻；`10` 间接。间接码仅允许出现在页级，且只允许一层。

## 错误模型

`TranslationResult::ok == false` 即表示本次访问应触发总线错误。`FaultCode` 区分表未对齐/越界、描述符读取失败、非法 Root/Pointer/Page、非法上层间接、间接链、监管独占、页或 TTR 写保护等。`faultAddress` 是逻辑访问地址，`faultDescriptorAddress` 在描述符相关错误时给出物理位置。

## 测试覆盖

`tests/m68040_mmu_tests.cpp` 使用零依赖测试框架，覆盖：

- 大端 `TC`/`SRP`/`URP`/`ITT` 字节解析，4KB 与 8KB 模式。
- 4KB/8KB 三级索引、页属性与物理地址拼接。
- ITT/DTT 空间隔离、同类 TTR 首命中优先级、TTR `S` 域与 `W`。
- Root、Pointer、Page 三级 WP 累积与不可提权。
- 单次间接成功、二次间接链拦截、上层间接拒绝、目标不可读。
- 跨页访问第二页 `S`/`W` 违例时整次原子失败，以及合法跨页两段结果。
- Root 指针未对齐、非法 Root、页式关闭后的默认/TTR 路径、逻辑地址回绕。
