# ShadowKV

C++17 实现的嵌入式键值存储内核：LMDB 风格的影子分页、双元页乒乓提交、
Path CoW、内存中的无锁 Reader Lock Table，以及基于 FreeDB 的安全旧页回收。

本库不依赖任何第三方库，也不使用 WAL。崩溃恢复只需要读取页 0/页 1，
校验 CRC-32C 并选择合法且 `txnid` 最大的元页，因此没有日志回放阶段。

## 构建与测试

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库和测试目标均使用以下选项，要求零告警：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

当前测试覆盖：

- 页 0/页 1 乒乓切换、单调 `txnid`、重开恢复；
- CRC-32C 标准校验向量；
- 根到叶整条路径 Path CoW 与快照隔离；
- 长读事务保护旧页，退出后下一次写立即复用；
- 8 个短读线程、4 个长读快照与 120 个高频写事务交错；
- FreeDB 记录增长、分裂和自举级联；
- 脏页写入中途断电、元页写入前/后断电；
- 单个元页损坏后的最高合法元页容灾；
- POSIX 文件设备持久化；
- Reader Table 容量与槽位复用。

## 快速使用

内存设备适合测试和嵌入到自定义块设备：

```cpp
#include "shadowkv/shadowkv.hpp"

using namespace shadowkv;

auto device = std::make_shared<MemoryBlockDevice>();
auto db = Database::open(device);

{
    WriteTxn txn = db->beginWrite();
    txn.put("user:1", "alice");
    txn.commit();
}

ReadTxn snapshot = db->beginRead();
std::string value;
if (snapshot.get("user:1", &value)) {
    // value == "alice"
}
```

文件持久化：

```cpp
auto db = Database::openFile("shadowkv.db");
```

也可以实现 `BlockDevice` 包装任意扇区/文件/内存介质，或在包装层注入
写失败和断电异常。测试中的 `FaultDevice` 就是这种故障注入示例。

## 磁盘结构

- 页大小固定为 4096 字节。
- 页 0 和页 1 都是 Meta Page，布局包含：
  - magic、version、header size；
  - 单调 `txnid`；
  - 主数据 B+ 树根页号；
  - FreeDB B+ 树根页号；
  - 已分配总页数；
  - 覆盖元数据头部的 CRC-32C。
- 数据页是带显式小端长度和偏移表的 B+ 树叶页/内部页。
- FreeDB 是一棵以 `txnid` 为键、以 `freed_pgnos` 向量为值的 B+ 树。

## 提交与回收规则

1. 写事务开始时读取当前已发布元页，获得 `write_txnid = current_txnid + 1`。
2. 主树修改沿根到叶复制整条路径；所有被替换的旧路径页进入本事务释放列表。
3. 提交时先把已被分配器消费的 FreeDB 记录删除对应页号，再插入
   `write_txnid -> freed_pgnos`。更新 FreeDB 自身产生的旧路径页会被纳入
   同一条释放记录，避免自举递归。
4. 所有新页和影子页先写入块设备并 sync，然后向当前活动元页槽的对侧槽
   写入新元页并 sync，最后发布内存中的当前元数据。
5. 读事务复制当前元快照后，把该快照 `txnid` 以 CAS 方式登记到固定容量
   Reader Table。槽位使用 `txnid + 1` 编码，因此合法的 `txnid = 0`
   不会与空槽哨兵冲突。
6. 写事务分配页时扫描 Reader Table 得到最老活跃读事务；无读者时使用当前
   写事务 `txnid`。只有满足 `entry_txnid < oldest_reader_txnid` 的
   FreeDB 页才可能被复用。

该条件保证：仍可能被旧快照沿旧根路径访问的历史页不会被覆写。长读退出后，
下一次写事务即可在同一提交周期中回收这些页。

## 并发模型

- 同一个 `Database` 实例支持多线程读事务并发。
- 写事务由内部 `std::mutex` 串行化，符合单写者影子分页模型。
- Reader Table 的登记、注销和最老事务扫描均使用原子操作，没有读锁。
- `ReadTxn` 是快照句柄；关闭或析构时释放读者槽。
- 当前实现面向单进程内多线程嵌入使用；多个进程同时打开同一文件不在支持范围内。

## 错误与恢复

元页 CRC 错误、magic/version 错误或范围非法时，该槽被视为无效。打开时
从两个槽中选择合法且 `txnid` 最高的元页。若两个元页都是全零，视为全新
设备并按空库初始化；若设备非空但两个元页均损坏，则抛出 `ShadowKvError`，
不会静默用空库覆盖未知数据。

提交过程中在数据页写入阶段失败时，旧元页仍指向完整旧快照；在元页写入前
失败同理。元页写入完成后，新元页本身已构成提交点，重开将选择新的最高
合法 `txnid`。
