// avr32_inspect.cpp - AVR32 寄存器字节流检视/演示工具（零第三方依赖）
//
// 用法：
//   avr32_inspect <stream.bin>        解析并打印大端寄存器映像与事件裁决
//   avr32_inspect --demo              构造内置安全验证场景并打印结果
//   avr32_inspect --write-sample <f>  写出内置样本字节流到文件

#include "avr32/avr32_engine.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace avr32sec;

namespace {

std::vector<uint8_t> buildSampleStream() {
  StreamWriter writer;

  // MMUCR: E=1 M=1(共享) S=1(分段) -> 0x13
  writer.addRegister(REG_MMUCR, MMUCR_E | MMUCR_M | MMUCR_S);

  // TLB[0]: 4KiB 用户读写页  VA=0x80000000 -> PA=0x10000000 ASID=5 AP=3 W=1
  writer.addRegister(tlbehiRegister(0),
                     0x80000000u | (5u & TLBEHI_ASID_MASK) | TLBEHI_V_BIT);
  writer.addRegister(tlbeloRegister(0),
                     0x10000000u | TLBELO_W_BIT |
                         (static_cast<uint32_t>(PageSize::KiB4)
                          << TLBELO_SZ_SHIFT) |
                         (3u << TLBELO_AP_SHIFT) | TLBELO_C_BIT);

  // TLB[1]: 64KiB 用户代码页 VA=0x80010000 -> PA=0x10010000 ASID=5 AP=5 RX
  writer.addRegister(tlbehiRegister(1),
                     0x80010000u | (5u & TLBEHI_ASID_MASK) |
                         TLBEHI_I_BIT | TLBEHI_V_BIT);
  writer.addRegister(tlbeloRegister(1),
                     0x10010000u | TLBELO_D_BIT |
                         (static_cast<uint32_t>(PageSize::KiB64)
                          << TLBELO_SZ_SHIFT) |
                         (5u << TLBELO_AP_SHIFT) | TLBELO_C_BIT);

  // HMATRIX: SCFG[0] 只读外设从机（WP=1）；SCFG[2] 要求特权（PRIV=1）
  writer.addRegister(scfgRegister(0), SCFG_WRITE_PROTECT | 0x10u);
  writer.addRegister(scfgRegister(2), SCFG_PRIV_REQUIRED | 0x08u);
  // PRAS[1]: 主控 0..3 优先级 nibble = 7,6,5,4
  writer.addRegister(prasRegister(1), 0x4567u);
  // SFR 锁位：锁定从机 3 的路由
  writer.addRegister(REG_SFR_LOCK, 1u << 3);
  writer.addRegister(sfrRouteRegister(3), 0x00000002u); // 固定路由到 master2

  // 事件：Application 读用户页（允许）
  writer.addMemoryEvent(PrivMode::Application, AccessType::Read, 0,
                         0x80000123u, 4, 5);
  // 事件：Application 写 P1 特权直映段（分段越权，拒绝）
  writer.addMemoryEvent(PrivMode::Application, AccessType::Write, 0,
                         0x10000000u, 4, 0);
  // 事件：非特权主控试图写已锁定的 SCFG[3]（拒绝）
  writer.addHmConfigEvent(4, PrivMode::Application, scfgRegister(3),
                           SCFG_WRITE_PROTECT);
  // 事件：Supervisor 试图改写已锁定的 SFR 路由（锁止，拒绝）
  writer.addHmConfigEvent(0, PrivMode::Supervisor, sfrRouteRegister(3),
                           0x00000001u);
  // 事件：Application 写只读从机 S0（拒绝）
  writer.addHmSlaveEvent(3, PrivMode::Application, AccessType::Write, 0,
                         0xFFF00000u);

  return writer.finish();
}

void printReport(const LoadReport &report) {
  std::cout << "== 解析报告 ==\n";
  std::cout << "容器有效: " << (report.ok ? "是" : "否")
            << "，记录数: " << report.records
            << "，诊断: " << report.diagnostics.size()
            << "，事件裁决: " << report.events.size() << "\n";
  for (const Diagnostic &diag : report.diagnostics) {
    const char *level = diag.severity == Diagnostic::Error   ? "ERROR"
                        : diag.severity == Diagnostic::Warning ? "WARN "
                                                               : "INFO ";
    std::cout << "  [" << level << "] reg=0x" << std::hex << diag.regId
              << std::dec << " " << diag.message << "\n";
  }
  std::cout << "== 事件裁决 ==\n";
  for (const EventVerdict &event : report.events) {
    std::cout << "  #" << event.recordIndex << " class="
              << static_cast<unsigned>(event.eventClass) << " "
              << (event.allowed ? "ALLOW" : "DENY ") << " "
              << faultName(event.fault) << " " << event.detail << "\n";
  }
}

void printState(const Engine &engine) {
  const MmuControl &mmu = engine.mmu();
  std::cout << "== MMUCR == raw=0x" << std::hex << mmu.raw << std::dec
            << " E=" << mmu.enable << " M=" << mmu.shared
            << " S=" << mmu.segment << "\n";

  std::cout << "== TLB 有效表项 ==\n";
  for (std::size_t i = 0; i < TLB_ENTRIES; ++i) {
    const TlbEntry &entry = engine.tlb()[i];
    if (!entry.valid) {
      continue;
    }
    std::cout << "  TLB[" << i << "] " << pageSizeName(entry.size)
              << " VA=0x" << std::hex << entry.vaBase << " PA=0x"
              << entry.paBase << std::dec << " ASID="
              << static_cast<unsigned>(entry.asid) << " AP="
              << static_cast<unsigned>(entry.ap)
              << (entry.global ? " G" : "") << (entry.cacheable ? " C" : "")
              << (entry.bufferable ? " B" : "")
              << (entry.dirty ? " D" : "") << (entry.writable ? " W" : "")
              << (entry.instructionTag ? " I" : "")
              << (entry.alignmentValid ? " 对齐OK" : " 对齐失败") << "\n";
  }

  const HmatrixState &hm = engine.hmatrix();
  std::cout << "== HMATRIX == SFR_LOCK=0x" << std::hex
            << hm.sfrLockMask << std::dec << "\n";
  for (std::size_t s = 0; s < HM_SLAVES; ++s) {
    const SlaveConfig &scfg = hm.scfg[s];
    if (scfg.raw == 0 && hm.pras[s].raw == 0 && hm.sfrRoute[s] == 0 &&
        (hm.sfrLockMask & (1u << s)) == 0) {
      continue;
    }
    std::cout << "  S" << s << " SCFG=0x" << std::hex << scfg.raw
              << std::dec << " slot=" << static_cast<unsigned>(scfg.slotCycle)
              << " defType=" << static_cast<unsigned>(scfg.defmstrType)
              << " fixedMaster="
              << static_cast<unsigned>(scfg.fixedDefmstr)
              << (scfg.writeProtect ? " WP" : "")
              << (scfg.privRequired ? " PRIV" : "")
              << " PRAS=0x" << std::hex << hm.pras[s].raw << std::dec
              << " ROUTE=0x" << std::hex << hm.sfrRoute[s] << std::dec
              << ((hm.sfrLockMask & (1u << s)) ? " LOCKED" : "") << "\n";
  }
  for (std::size_t m = 0; m < HM_MASTERS; ++m) {
    if (hm.mcfg[m].raw == 0) {
      continue;
    }
    std::cout << "  M" << m << " MCFG=0x" << std::hex << hm.mcfg[m].raw
              << std::dec << " ULBT="
              << static_cast<unsigned>(hm.mcfg[m].ulbt) << "\n";
  }
}

int runDemo() {
  Engine engine;
  const std::vector<uint8_t> bytes = buildSampleStream();
  const LoadReport report = engine.loadStream(bytes);

  printState(engine);

  printReport(report);

  // 演示若干直接裁决。
  const TranslationResult ok =
      engine.translate(0x80000123u, AccessType::Read,
                       PrivMode::Application, 5);
  std::cout << "== 直接裁决 ==\n";
  std::cout << "  App R 0x80000123 ASID5 -> "
            << (ok.allowed ? "ALLOW" : "DENY") << " PA=0x" << std::hex
            << ok.pa << std::dec << " " << faultName(ok.fault) << "\n";
  const TranslationResult seg =
      engine.translate(0x20000000u, AccessType::Write,
                       PrivMode::Application, 0);
  std::cout << "  App W 0x20000000(P2) -> "
            << (seg.allowed ? "ALLOW" : "DENY") << " "
            << faultName(seg.fault) << "\n";
  const HmatrixResult hmAttack = engine.checkConfigWrite(
      HmReg::Scfg, 3, 4, PrivMode::Application, SCFG_WRITE_PROTECT);
  std::cout << "  App master4 写锁定 S3 SCFG -> "
            << (hmAttack.allowed ? "ALLOW" : "DENY") << " "
            << faultName(hmAttack.fault) << "\n";

  return report.ok && !report.hasError() ? 0 : 1;
}

int writeSample(const std::string &path) {
  const std::vector<uint8_t> bytes = buildSampleStream();
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    std::cerr << "无法写入文件: " << path << "\n";
    return 2;
  }
  out.write(reinterpret_cast<const char *>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  std::cout << "已写出 " << bytes.size() << " 字节样本到 " << path << "\n";
  return 0;
}

int inspectFile(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::cerr << "无法打开文件: " << path << "\n";
    return 2;
  }
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
  Engine engine;
  const LoadReport report = engine.loadStream(bytes);
  printState(engine);
  printReport(report);
  return report.ok && !report.hasError() ? 0 : 1;
}

int inspectRawFile(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::cerr << "无法打开文件: " << path << "\n";
    return 2;
  }
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
  Engine engine;
  const LoadReport report = engine.loadRawRegisterImage(bytes);
  std::cout << "== 裸寄存器映像解析（520 字节固定布局） ==\n";
  printState(engine);
  printReport(report);
  return report.ok && !report.hasError() ? 0 : 1;
}

} // namespace

int main(int argc, char **argv) {
  if (argc == 2 && std::string(argv[1]) == "--demo") {
    return runDemo();
  }
  if (argc == 3 && std::string(argv[1]) == "--write-sample") {
    return writeSample(argv[2]);
  }
  if (argc == 3 && std::string(argv[1]) == "--raw") {
    return inspectRawFile(argv[2]);
  }
  if (argc == 2) {
    return inspectFile(argv[1]);
  }
  std::cout << "AVR32 MMU/HMATRIX 验证引擎检视工具\n"
               "用法:\n"
               "  avr32_inspect <stream.bin>        解析 AV32 容器字节流\n"
               "  avr32_inspect --raw <image.bin>   解析 520 字节裸寄存器映像\n"
               "  avr32_inspect --demo\n"
               "  avr32_inspect --write-sample <out.bin>\n";
  return 2;
}
