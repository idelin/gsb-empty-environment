// c_api.cpp - 稳定 C ABI 封装（异常安全边界：本层不向 C 抛出）

#include "avr32/c_api.h"

#include "avr32/avr32_engine.hpp"

namespace {

avr32sec::PrivMode to_priv_mode(int mode) {
  return mode == static_cast<int>(avr32sec::PrivMode::Supervisor)
             ? avr32sec::PrivMode::Supervisor
             : avr32sec::PrivMode::Application;
}

avr32sec::AccessType to_access(int access) {
  switch (access) {
  case static_cast<int>(avr32sec::AccessType::Write):
    return avr32sec::AccessType::Write;
  case static_cast<int>(avr32sec::AccessType::Execute):
    return avr32sec::AccessType::Execute;
  case static_cast<int>(avr32sec::AccessType::Read):
  default:
    return avr32sec::AccessType::Read;
  }
}

avr32sec::HmReg to_hm_reg(int reg) {
  switch (reg) {
  case 1:
    return avr32sec::HmReg::Scfg;
  case 2:
    return avr32sec::HmReg::Pras;
  case 3:
    return avr32sec::HmReg::SfrLock;
  case 4:
    return avr32sec::HmReg::SfrRoute;
  case 0:
  default:
    return avr32sec::HmReg::Mcfg;
  }
}

} // namespace

struct avr32_engine {
  avr32sec::Engine engine;
};

extern "C" avr32_engine *avr32_engine_create(void) {
  try {
    return new avr32_engine{};
  } catch (...) {
    return nullptr;
  }
}

extern "C" void avr32_engine_destroy(avr32_engine *engine) {
  delete engine;
}

extern "C" int avr32_load_stream(avr32_engine *engine, const uint8_t *data,
                                 size_t length) {
  if (engine == nullptr || data == nullptr) {
    return -1;
  }
  try {
    const avr32sec::LoadReport report = engine->engine.loadStream(data, length);
    return report.ok ? 1 : 0;
  } catch (...) {
    return -1;
  }
}

extern "C" int avr32_translate(avr32_engine *engine,
                               uint32_t virtual_address, int access, int mode,
                               uint8_t asid, avr32_translation_t *out) {
  if (engine == nullptr || out == nullptr) {
    return -1;
  }
  try {
    const avr32sec::TranslationResult result =
        engine->engine.translate(virtual_address, to_access(access),
                                 to_priv_mode(mode), asid);
    out->allowed = result.allowed ? 1 : 0;
    out->fault = static_cast<int>(result.fault);
    out->physical_address = result.pa;
    out->entry_index = result.entryIndex;
    out->segment_direct = result.segmentDirect ? 1 : 0;
    out->mmu_bypass = result.mmuBypass ? 1 : 0;
    out->candidate_count = result.candidates.size();
    return 0;
  } catch (...) {
    return -1;
  }
}

extern "C" int avr32_check_access(avr32_engine *engine,
                                  uint32_t virtual_address,
                                  uint16_t size_bytes, int access, int mode,
                                  uint8_t asid, avr32_access_t *out) {
  if (engine == nullptr || out == nullptr) {
    return -1;
  }
  try {
    const avr32sec::AccessResult result = engine->engine.checkAccess(
        virtual_address, size_bytes, to_access(access), to_priv_mode(mode),
        asid);
    out->allowed = result.allowed ? 1 : 0;
    out->fault = static_cast<int>(result.fault);
    out->wrapped = result.wrapped ? 1 : 0;
    out->unaligned = result.unaligned ? 1 : 0;
    out->crossed_boundary = result.crossedBoundary ? 1 : 0;
    out->first_physical = result.firstPhysical;
    out->chunk_count = result.chunks.size();
    out->multi_hit_count = result.multiHitIndices.size();
    return 0;
  } catch (...) {
    return -1;
  }
}

extern "C" int avr32_hm_check_slave(avr32_engine *engine, uint8_t slave_id,
                                    uint16_t master_id, int mode, int access,
                                    avr32_hm_result_t *out) {
  if (engine == nullptr || out == nullptr) {
    return -1;
  }
  try {
    const avr32sec::HmatrixResult result = engine->engine.checkSlaveAccess(
        slave_id, master_id, to_priv_mode(mode), to_access(access));
    out->allowed = result.allowed ? 1 : 0;
    out->fault = static_cast<int>(result.fault);
    out->master_id = result.masterId;
    out->slave_id = result.slaveId;
    return 0;
  } catch (...) {
    return -1;
  }
}

extern "C" int avr32_hm_check_config(avr32_engine *engine, int reg,
                                      uint8_t index, uint16_t master_id,
                                      int mode, uint32_t value,
                                      avr32_hm_result_t *out) {
  if (engine == nullptr || out == nullptr) {
    return -1;
  }
  try {
    const avr32sec::HmatrixResult result = engine->engine.checkConfigWrite(
        to_hm_reg(reg), index, master_id, to_priv_mode(mode), value);
    out->allowed = result.allowed ? 1 : 0;
    out->fault = static_cast<int>(result.fault);
    out->master_id = result.masterId;
    out->slave_id = result.slaveId;
    return 0;
  } catch (...) {
    return -1;
  }
}

extern "C" int avr32_tlb_entry_count(void) {
  return static_cast<int>(avr32sec::TLB_ENTRIES);
}

extern "C" int avr32_hm_slave_count(void) {
  return static_cast<int>(avr32sec::HM_SLAVES);
}
