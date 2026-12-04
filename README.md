深空与弱连通延迟容忍网络（DTN）在多跳转发 BPv7 数据束时，不可信中继可能剥离签名块或调换加密目标块号。请为 DTN 路由器宿主编写可嵌入的 C++17 BPSec（RFC 9172/9173）安全块引擎，不依赖任何外部库，纯标准库内实现确定性 CBOR 解码、HMAC-SHA-256 与 AES-128-GCM。

模块须解析 CBOR 数组编码的 Primary Block、Payload Block 及扩展块，抽取 BIB（Block Type 11）与 BCB（Block Type 12）中的 ASB（Abstract Security Block）：目标块号列表、Security Context ID、Flags、Security Source EID、上下文参数与安全结果数组。严格遵守先解密或验证 BCB、再核验 BIB 的处理次序，按 Integrity Scope Flags 把主块、目标块首部及载荷纳入认证。拦截同一目标块被多个同类安全块重复指向、策略要求的安全块遭剥离、目标块号替换、非规范 CBOR 整数编码及跨 EID 源伪造。配齐 CMake 构建与单元测试，验证嵌套 BCB+BIB 完整加解密验签与异常剥离阻断。
