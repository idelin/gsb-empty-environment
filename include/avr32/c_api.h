// c_api.h - AVR32 安全验证引擎的稳定 C ABI（供 C/其他语言宿主嵌入）
//
// 引擎本体为零第三方依赖的 C++17 实现；本头文件仅暴露 POD 接口，
// 不暴露 C++ 类型与异常。所有函数均不抛异常，句柄为空时返回 -1。

#ifndef AVR32_SEC_C_API_H
#define AVR32_SEC_C_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct avr32_engine avr32_engine;

avr32_engine *avr32_engine_create(void);
void avr32_engine_destroy(avr32_engine *engine);

// 加载大端寄存器字节流（格式见 avr32_engine.hpp 顶部文档）。
// 返回 1 表示容器解析成功；0 表示魔数/版本/截断等容器级失败。
int avr32_load_stream(avr32_engine *engine, const uint8_t *data,
                      size_t length);

// 故障码取值与 avr32sec::FaultCode 枚举顺序一致。
typedef struct {
  int allowed; // 1=放行 0=拒绝
  int fault; // FaultCode 整数值，0=None
  uint32_t physical_address;
  size_t entry_index; // 命中 TLB 索引；无命中为 (size_t)-1
  int segment_direct; // P1–P4 分段直映
  int mmu_bypass; // MMUCR.E=0 旁路
  size_t candidate_count; // 匹配表项数（>1 即多命中）
} avr32_translation_t;

// access: 0=Read 1=Write 2=Execute；mode: 0=Application 1=Supervisor。
int avr32_translate(avr32_engine *engine, uint32_t virtual_address,
                    int access, int mode, uint8_t asid,
                    avr32_translation_t *out);

typedef struct {
  int allowed;
  int fault;
  int wrapped; // 32 位地址回绕
  int unaligned; // 宽度自然未对齐（标记）
  int crossed_boundary; // 跨 4KiB 边界
  uint32_t first_physical;
  size_t chunk_count; // 拆块核验块数
  size_t multi_hit_count;
} avr32_access_t;

int avr32_check_access(avr32_engine *engine, uint32_t virtual_address,
                       uint16_t size_bytes, int access, int mode,
                       uint8_t asid, avr32_access_t *out);

typedef struct {
  int allowed;
  int fault;
  uint16_t master_id;
  uint8_t slave_id;
} avr32_hm_result_t;

// HMATRIX 从机数据访问裁决。access: 0=Read 1=Write。
int avr32_hm_check_slave(avr32_engine *engine, uint8_t slave_id,
                         uint16_t master_id, int mode, int access,
                         avr32_hm_result_t *out);

// HMATRIX 配置写裁决。reg: 0=MCFG 1=SCFG 2=PRAS 3=SFR_LOCK 4=SFR_ROUTE。
int avr32_hm_check_config(avr32_engine *engine, int reg, uint8_t index,
                          uint16_t master_id, int mode, uint32_t value,
                          avr32_hm_result_t *out);

int avr32_tlb_entry_count(void);
int avr32_hm_slave_count(void);

#ifdef __cplusplus
}
#endif

#endif // AVR32_SEC_C_API_H
