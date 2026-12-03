容器网络 CNI IPAM 插件在大规模多节点共享子网段上负责为 Pod 分配 IPv4/IPv6 双栈地址，既要支持配置多段非连续 `Range` 切片、剔除保留网关/广播地址与黑洞排除段（Exclude Ranges），又要保证按容器标识与网络接口名重放请求时的幂等返回（同一 `ContainerID+IfName` 重复请求必须返回已租地址而非重复消耗 IP，而不同容器强占同一指定静态 IP 必须原子报错拒绝），并在高并发下借由游标轮转防刚释放 IP 立刻回绕复用引发网络 ARP/邻居缓存污染。请为容器网络地址管理层实现可导入的 Go 双栈 CIDR 位图 IPAM 分配包（仅用标准库）。包需实现：严格基于 `128` 位算术与子网掩码边界的无溢出 IPv4/IPv6 偏移映射及重叠排除段校验、轮转游标驱动的冷地址优先分配与显式静态 IP 预订、基于 `(ContainerID, IfName)` 租约表的幂等重放与并发防双重分配锁保护、以及按过期时间戳清理孤儿租约。通过并发创建销毁撞库压测、排除区间边界穿越与大跨度 IPv6 /64 子网验证零地址冲突。

## 实现

可导入包位于 `ipam/`，生产代码仅依赖 Go 标准库（`net`、`sync`、`time`、`math/bits`、`sort`、`errors`）。

- `ipam/uint128.go`：显式 128 位无符号算术，加/减/乘/除/移位全部带溢出/下溢标志，杜绝静默回绕；测试用 `math/big` 做随机交叉校验。
- `ipam/cidr.go`：IPv4/IPv6 地址族判定、CIDR 解析、基于掩码边界的偏移 ↔ 地址映射，越界返回 `ErrOutOfRange`。
- `ipam/bitmap.go`：按 64 位字块懒分配的稀疏位图，支撑 IPv6 /64（2^64 容量）而不预分配内存。
- `ipam/config.go`：多段非连续 `Range`、网关/网络/广播保留、`Exclude Range` 重叠与掩码穿越校验、跨 Range 重叠检测、轮转窗口配置。
- `ipam/allocate.go`：轮转游标 + 窗口内回绕的冷地址优先动态分配，以及静态 IP 的原子 test-and-set 预订。
- `ipam/allocator.go`、`ipam/lease.go`：`(ContainerID, IfName)` 租约表、幂等重放、双栈租约、互斥锁防双重分配、TTL 过期清理与统计。

### 主要 API

- `ipam.New(Config, ...Option) (*Allocator, error)`
- `(*Allocator).Allocate(AllocateOptions) (Lease, error)`：动态分配或 `RequestedIP` 静态预订，同键重放幂等。
- `(*Allocator).Release(containerID, ifName string) (bool, error)`：CNI DEL，幂等无操作。
- `(*Allocator).CleanExpired() int`：按注入时钟清理过期孤儿租约。
- `(*Allocator).Get(...)`、`(*Allocator).Stats()`：租约快照与各 Range 用量。
- 哨兵错误：`ErrNoIPAvailable`、`ErrIPInUse`、`ErrIPReserved`、`ErrOutOfRange`、`ErrLeaseConflict`。

### 验证

```sh
go vet ./...
go test ./... -count=1 -race
go test ./ipam -cover
```

测试覆盖：5000 组 128 位随机运算交叉校验、排除区间边界穿越与重叠拒绝、/29 与 /24 全量耗尽、IPv6 /64 大跨度偏移与高地址静态预订、幂等重放与双栈、TTL 过期清理、100 goroutine 静态 IP 撞库（恰 1 胜）、64 worker × 40 轮并发创建销毁及双栈零冲突。
