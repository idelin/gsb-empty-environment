# TACACS+ RFC 8907 AAA Server Library

零外部依赖的 C++17 TACACS+ 服务端协议状态机与授权仲裁库，目标场景为核心路由器、防火墙和数据中心交换机的运维登录认证与逐条命令授权。

## 安全边界

- 严格解析 12 字节大端头：`0xC` 主版本、`0x0`/`0x1` 次版本、合法消息类型、客户端奇数 / 服务端偶数序号、非零 32 位 `session_id`、精确 32 位负载长度和未定义保留位的拒绝。
- 默认禁止 `TAC_PLUS_UNENCRYPTED_FLAG`。只有显式启用 `HeaderLimits::allow_unencrypted` 才处理明文报文，响应会镜像该模式。
- RFC 8907 混淆流采用调用方注入的 `HashFunction`，按 `MD5(session_id || shared_secret || version || seq_no [|| prev_pad])` 分块链式生成。库内提供的 `md5_hash` 仅作为可选回调实现。
- `SessionTracker` 强制新会话从序号 1 开始、每次前进 2、拒绝乱序和旧序号，并在 0xFF 前终止会话防止 8 位回绕复用密钥流。已结束和近期会话 ID 仍保留在容量受限的重放缓存中。
- `AUTHEN START/CONTINUE/REPLY`、`AUTHOR REQUEST/REPLY` 和 accounting 正文均执行字段长度、参数长度表和正文总长的精确边界校验。
- 授权解析拒绝控制字符、重复 `cmd` 和重复权限参数；`priv_lvl` 必须在 `0..15`、不超过账号最大权限，且参数中的权限不得与头部冲突。
- `AuthorizationArbiter` 支持大小写不敏感命令通配白名单，以及高危 `cmd-arg` 阻断模式；重复 `cmd-arg` 合法保留，因为命令参数顺序有意义。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build --output-on-failure
```

测试不依赖第三方框架，覆盖认证授权全流程、明文降级阻断、序号奇偶/乱序/0xFF 回绕、跨连接会话重放、权限注入、重复 `cmd`、控制字符、高危参数和字段边界。

## 主要 API

公开接口位于 `include/tacacs/tacacs.hpp`：

```cpp
#include "tacacs/tacacs.hpp"

tacacs::PolicyStore policies;
policies.add({"admin", 10, true, {"show", "configure"}, {"*reload*"}});

tacacs::TacacsServer server(
    [](const tacacs::Bytes& input) { return tacacs::md5_hash(input); },
    [](const std::string& user, const std::string& password,
       const tacacs::AuthenStart&) {
        return user == "admin" && password == "s3cr3t";
    },
    policies);

tacacs::ProcessResult result =
    server.process(wire_packet, shared_secret);
```

`TacacsServer::process` 只接受完整客户端报文和该会话的共享密钥。`ProcessResult::status` 表示协议/安全处理状态；`replied` 表示是否生成服务端响应；`accepted` 表示认证 PASS 或授权放行。策略明确拒绝的合法请求会返回经过认证加密的 FAIL 响应，而头部、序号、重放、明文降级或正文结构攻击不会得到响应。

默认 `ServerOptions::require_authenticated_authorization` 为 `true`，即授权必须发生在同一已认证 TACACS+ 会话中。只在可信上游已经完成身份关联且需要独立 AUTHOR 会话时，才应显式关闭该约束；独立的 `AuthorizationArbiter` 不依赖会话状态。
