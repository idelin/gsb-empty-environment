# hawk_auth — 纯 C++17 Hawk 服务端签名鉴权静态库

面向高并发微服务 API 网关的嵌入式认证组件：零外部依赖（不链接 OpenSSL 等），
自行实现 SHA-256、HMAC-SHA256、Base64，完整实现 Hawk
（`hawk.1.header` / `hawk.1.payload` / `hawk.1.ts`）服务端持有证明校验、
严格头解析、恒定时间 MAC 核验、`(id, ts, nonce)` 防重放、时间漂移校正
与换行注入防护。

## 任务需求对照

- 严格解析 `Authorization: Hawk id="..", ts="..", nonce="..", mac="..",
  [hash=".."], [ext=".."]`：拒绝重复属性、未闭合引号、控制字符与非法语法。
- 按 Hawk 规范拼接多行规范化串 `hawk.1.header`（九行、每行含末尾 `\n`）；
  可选负载摘要串 `hawk.1.payload`，绑定 Content-Type 主类型
  （`;` 前部分 trim + 小写）与请求体原始字节。
- 内置 SHA-256 / HMAC-SHA256 / Base64 编解码；MAC 与摘要使用恒定时间比较。
- 可配置时间窗 `timestampSkewSec`（默认 60s）内校验时间戳；
  可配置 `replayTtlSec`（默认 300s）的线程安全 `(id, ts, nonce)` 防重放缓存。
- 时间戳超窗时返回 `TimestampOutOfWindow`，并生成
  `WWW-Authenticate: Hawk ts="<serverTs>", tsm="<base64 HMAC(key,
  \"hawk.1.ts\\n<serverTs>\\n\")>"` 漂移校正头。
- 规范化字段（`ts/nonce/method/uri/host/port/hash/ext`）含 CR/LF 时返回
  `NewlineInjection`；头解析层同时拒绝属性值中的控制字符，阻断经 ext/uri
  注入换行伪造多行规范串。

## 目录结构

```
include/hawk_auth.h            # 便捷伞头
include/hawk/hawk_auth.hpp     # 公共 API（唯一需要的头）
src/hawk_auth.cpp              # 全部实现（密码学 + 解析 + 校验 + 缓存 + 签名）
tests/test_hawk_auth.cpp       # 单元测试（自带断言框架，166 项检查）
CMakeLists.txt                 # CMake 构建：静态库 hawk_auth + 测试 hawk_tests + CTest
Makefile                       # 无 CMake 时的便捷构建入口
```

## 构建与测试

CMake（推荐，评测/CI 友好）：

```bash
cmake -S . -B build
cmake --build build
(cd build && ctest --output-on-failure)
```

Make（仅需 clang++/g++ 与 ar）：

```bash
make test        # 构建 libhawk_auth.a 与 hawk_tests 并运行
make lib         # 仅构建 build/libhawk_auth.a
```

测试覆盖：密码学 RFC/参考向量、Content-Type 主类型归约、头解析正反例
（重复属性 / 未闭合引号 / 控制字符 / 尾逗号 / 错误方案 / 缺字段）、
GET 无负载与 POST 带负载验签、Content-Type 大小写与参数容忍、
请求体/Content-Type 篡改、uri/ext/method 换行注入拦截、
重放拒绝与 TTL 过期、时间窗边界（`|now-ts| == skew` 放行）、
漂移 `ts/tsm` 与 `WWW-Authenticate` 逐字节向量、按挑战重签闭环、
签名器与 Node/OpenSSL 推导向量逐字节一致、16 线程并发重放恰好一次成功。

> 测试中的 Hawk 向量由 Node.js crypto（OpenSSL）独立计算，
> 包括 `mXNo...` 同格式的固定 GET/POST 向量与漂移 tsm 向量；
> 另经 AddressSanitizer + UndefinedBehaviorSanitizer 与 30 万次
> 畸形输入模糊测试验证。

## 网关集成示例

```cpp
#include "hawk_auth.h"

// 1) 注入服务端凭据查询（对接账号/密钥存储）
hawk::CredentialResolver resolver = [](const std::string& id)
    -> std::optional<hawk::Credential> {
    auto key = KeyStore::lookupHawkKey(id);   // 网关自己的密钥管理
    if (!key) return std::nullopt;
    return hawk::Credential{id, *key};
};

hawk::VerifierConfig cfg;
cfg.timestampSkewSec = 60;     // 时间漂移窗口
cfg.replayTtlSec = 300;        // nonce 记忆窗口

// 缓存可在多个 worker / 中间件实例间共享；内部带锁，线程安全
auto replayCache = std::make_shared<hawk::ReplayCache>(cfg.replayTtlSec);
hawk::Verifier verifier(resolver, cfg, replayCache);

// 2) 从 HTTP 请求组装上下文（body 为原始字节，勿做重编码）
hawk::RequestContext ctx;
ctx.method      = req.method;                 // "GET"/"POST" ...
ctx.uri         = req.target;                // path + query，与客户端签名一致
ctx.host        = req.hostWithoutPort();
ctx.port        = req.portString();           // "443"/"80" ...
ctx.contentType= req.header("Content-Type");// 可含 charset 参数
ctx.body        = req.rawBody();

// 3) 校验（可注入时钟便于测试；线上用默认系统时钟）
hawk::VerifyResult r = verifier.verify(req.header("Authorization"), ctx);

if (r.error == hawk::HawkError::TimestampOutOfWindow) {
    response.setStatus(401);
    response.setHeader("WWW-Authenticate", r.wwwAuthenticate); // 含 ts/tsm
    return;
}
if (!r.ok) {
    response.setStatus(401);                       // BadMac / Replay / 注入 ...
    response.setHeader("X-Hawk-Error", hawk::errorToString(r.error));
    return;
}
// 鉴权通过：r.fields.id 即已认证客户端标识
```

## 安全设计要点

- **规范串防注入**：Hawk 规范化格式是行结构，任何字段夹带 CR/LF 都可能
  改变行语义。解析层对引号内值拒绝全部 C0 控制字符与 DEL；规范化层对
  八个入串字段再次检查 `\r`/`\n` 并返回独立错误码 `NewlineInjection`，
  形成纵深防御。
- **恒定时间核验**：先 Base64 解码并检查摘要长度，再以无提前退出的
  OR 累加循环比较 32 字节 MAC/摘要，降低时序侧信道。
- **重放防护**：`(id, ts, nonce)` 以 NUL 分隔为键存入带互斥锁的哈希表，
  条目按 TTL 过期；并发重放由 `checkAndInsert` 的原子“检查+插入”保证
  同一请求仅一次通过。
- **失败不污染缓存**：只有 MAC 与负载摘要均核验通过后才登记 nonce，
  避免伪造流量撑大缓存。
- **漂移校正不泄露密钥**：`tsm` 是用该客户端既有对称密钥对
  `hawk.1.ts\n<serverTs>\n` 的 HMAC，客户端可据此校准时钟后重签。

## 兼容性说明

- 仅使用 C++17 标准库（`<cstdint>`/`<string>`/`<mutex>` 等），
  可直接编入固件/网关静态库；`src/hawk_auth.cpp` 与
  `include/hawk/hawk_auth.hpp` 即可完成集成。
- 解析器刻意不处理反斜杠转义，与 Hawk 官方正则解析行为一致：
  属性值以首个未转义 `"` 结束，值内不应出现引号或控制字符。
- 仅支持 Hawk `sha256` 算法（任务要求的 SHA-256/HMAC-SHA256）。
