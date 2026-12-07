// Generates the CLI corpus under tests/corpus (or the directory passed as
// argv[1]). The binaries double as end-to-end fixtures for cli_check.sh and
// as reproducible attack samples for manual `ljbc-scan` runs.

#include "ljbc_builder.hpp"

#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace ljbctest;

namespace {

Proto minimal_proto(uint32_t framesize = 2) {
  Proto p;
  p.framesize = framesize;
  p.insns = {ad("FUNCF", framesize, 0), ad("RET0", 0, 1)};
  return p;
}

void write_file(const std::string& dir, const std::string& name,
                const std::vector<uint8_t>& bytes) {
  std::string path = dir + "/" + name;
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    std::cerr << "cannot write " << path << '\n';
    std::exit(2);
  }
  if (!bytes.empty()) {
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
  }
  std::cout << "wrote " << name << " (" << bytes.size() << " bytes)\n";
}

std::vector<uint8_t> residual_bytes() {
  Writer w;
  w.u8(0x1B);
  w.u8('L');
  w.u8('J');
  w.u8(2);
  w.u8(0x02);
  w.uleb(0); // numparams
  w.uleb(2); // framesize
  w.uleb(0); // sizeuv
  w.uleb(1); // sizekgc
  w.uleb(0); // sizekn
  w.uleb(2); // sizebc
  w.u32(ad("FUNCF", 2, 0), false);
  w.u32(ad("RET0", 0, 1), false);
  w.u8(0); // BCDUMP_KGC_CHILD
  w.u8(0); // child numparams only, then EOF
  return w.take();
}

std::vector<uint8_t> depth_bomb_bytes() {
  std::vector<uint8_t> next = minimal_proto(2).body();
  for (int i = 0; i < 8; ++i) {
    Proto wrapper;
    wrapper.framesize = 4;
    wrapper.insns = {ad("FUNCF", 4, 0), ad("RET0", 0, 1)};
    wrapper.kgc.push_back(kgc_child(next));
    next = wrapper.body();
  }
  return raw_chunk(2, 0x02, next);
}

Proto clean_full_proto() {
  Proto p;
  p.framesize = 6;
  p.sizeuv = 2;
  p.uv_table = {0x00, 0x01};
  p.kgc = {kgc_string("a"), kgc_string("bb")};
  p.kn = {knum_integer(1), knum_integer(2)};
  p.insns = {
      ad("FUNCF", 6, 0),
      ad("KSTR", 0, 0),
      ad("KNUM", 1, 1),
      ad("UGET", 2, 1),
      ad("MOV", 3, 0),
      abc("ADDVV", 4, 0, 1),
      abc("ADDVN", 4, 0, 0),
      abc("TGETS", 5, 0, 1),
      ad("USETV", 0, 3),
      ad("RET0", 0, 1),
  };
  return p;
}

Proto register_oob_proto() {
  Proto p;
  p.framesize = 3;
  p.insns = {
      ad("FUNCF", 3, 0),
      ad("MOV", 5, 0),
      ad("MOV", 0, 9),
      abc("ADDVV", 0, 7, 1),
      abc("ADDVV", 0, 1, 8),
      ad("RET0", 0, 1),
  };
  return p;
}

Proto jump_valid_proto() {
  Proto p;
  p.framesize = 4;
  p.insns = {
      ad("FUNCF", 4, 0),
      ad("JMP", 0, jump_d(3)),
      ad("KSHORT", 1, 1),
      ad("RET1", 1, 2),
      ad("JMP", 0, jump_d(-2)),
      ad("RET0", 0, 1),
  };
  return p;
}

} // namespace

int main(int argc, char** argv) {
  std::string dir = argc > 1 ? argv[1] : "tests/corpus";

  Chunk clean_min;
  clean_min.root = minimal_proto(2);
  write_file(dir, "clean_min.bin", clean_min.build());

  Chunk clean_full;
  clean_full.root = clean_full_proto();
  write_file(dir, "clean_full.bin", clean_full.build());

  write_file(dir, "bad_magic.bin",
             std::vector<uint8_t>{'n', 'o', 't', '-', 'l', 'u', 'a', 'j',
                                  'i', 't', '-', 'b', 'y', 't', 'e', 'c',
                                  'o', 'd', 'e'});
  write_file(dir, "bad_flags.bin", {0x1B, 'L', 'J', 2, 0x10});
  write_file(dir, "uleb_noncanonical.bin",
             raw_chunk(2, 0x02, {0x80, 0x00}));
  write_file(dir, "uleb_overflow.bin",
             raw_chunk(2, 0x02, {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x1F}));
  write_file(dir, "uleb_toolong.bin",
             raw_chunk(2, 0x02,
                       {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00}));
  {
    Writer product;
    product.uleb(0);       // numparams
    product.uleb(2);       // framesize
    product.uleb(0);       // sizeuv
    product.uleb(0);       // sizekgc
    product.uleb(0);       // sizekn
    product.uleb(0x40000001u); // sizebc * 4 overflows 32 bits
    write_file(dir, "length_product.bin", raw_chunk(2, 0x02, product.take()));
  }
  write_file(dir, "depth_bomb.bin", depth_bomb_bytes());
  write_file(dir, "stack_residual.bin", residual_bytes());

  Chunk reg;
  reg.root = register_oob_proto();
  write_file(dir, "register_oob.bin", reg.build());

  Proto uv;
  uv.framesize = 2;
  uv.sizeuv = 1;
  uv.uv_table = {0x00};
  uv.insns = {ad("FUNCF", 2, 0), ad("UGET", 0, 2), ad("USETV", 3, 0),
              ad("RET0", 0, 1)};
  Chunk uv_chunk;
  uv_chunk.root = uv;
  write_file(dir, "upvalue_oob.bin", uv_chunk.build());

  Proto kn;
  kn.framesize = 2;
  kn.kn = {knum_integer(1)};
  kn.insns = {ad("FUNCF", 2, 0), ad("KNUM", 0, 5), abc("ADDVN", 0, 0, 4),
              ad("RET0", 0, 1)};
  Chunk kn_chunk;
  kn_chunk.root = kn;
  write_file(dir, "const_knum_oob.bin", kn_chunk.build());

  Proto kgc;
  kgc.framesize = 2;
  kgc.kgc = {kgc_string("x")};
  kgc.insns = {ad("FUNCF", 2, 0), ad("KSTR", 0, 3),
               abc("TGETS", 0, 0, 2), ad("GGET", 0, 7), ad("FNEW", 0, 0),
               ad("RET0", 0, 1)};
  Chunk kgc_chunk;
  kgc_chunk.root = kgc;
  write_file(dir, "const_kgc_oob.bin", kgc_chunk.build());

  Proto badop;
  badop.framesize = 2;
  badop.insns = {ad("FUNCF", 2, 0),
                 ljbcscan::detail::pack_abc(200, 0, 0, 0),
                 ad("RET0", 0, 1)};
  Chunk badop_chunk;
  badop_chunk.root = badop;
  write_file(dir, "bad_opcode.bin", badop_chunk.build());

  Proto jmp_low;
  jmp_low.framesize = 2;
  jmp_low.insns = {ad("FUNCF", 2, 0), ad("JMP", 0, 0x0000),
                   ad("RET0", 0, 1)};
  Chunk jmp_low_chunk;
  jmp_low_chunk.root = jmp_low;
  write_file(dir, "jump_oob.bin", jmp_low_chunk.build());

  Proto forl;
  forl.framesize = 2;
  forl.insns = {ad("FUNCF", 2, 0), ad("MOV", 0, 0), ad("FORL", 1, 0x0001),
                ad("RET0", 0, 1)};
  Chunk forl_chunk;
  forl_chunk.root = forl;
  write_file(dir, "jump_forl_oob.bin", forl_chunk.build());

  Proto iterl;
  iterl.framesize = 2;
  iterl.insns = {ad("FUNCF", 2, 0), ad("MOV", 0, 0),
                 ad("ITERL", 1, 0xFFFF), ad("RET0", 0, 1)};
  Chunk iterl_chunk;
  iterl_chunk.root = iterl;
  write_file(dir, "jump_iterl_oob.bin", iterl_chunk.build());

  Proto jtarget;
  jtarget.framesize = 4;
  jtarget.insns = {ad("FUNCF", 4, 0), ad("JMP", 0, jump_d(3)),
                   ad("KSHORT", 1, 1), ad("MOV", 1, 0), ad("RET0", 0, 1),
                   ljbcscan::detail::pack_abc(200, 0, 0, 0)};
  Chunk jtarget_chunk;
  jtarget_chunk.root = jtarget;
  write_file(dir, "jump_invalid_target.bin", jtarget_chunk.build());

  Chunk jump_valid;
  jump_valid.root = jump_valid_proto();
  write_file(dir, "jump_valid.bin", jump_valid.build());

  Chunk be_clean;
  be_clean.flags = 0x03;
  be_clean.root = jump_valid_proto();
  write_file(dir, "be_clean.bin", be_clean.build(true));

  Chunk be_bad;
  be_bad.flags = 0x03;
  be_bad.root = jmp_low;
  write_file(dir, "be_jump_oob.bin", be_bad.build(true));

  Proto dbg = minimal_proto(2);
  dbg.with_debug_tail = true;
  Chunk dbg_chunk;
  dbg_chunk.flags = 0x00;
  dbg_chunk.chunkname = "=corpus";
  dbg_chunk.root = dbg;
  write_file(dir, "nonstrip_debug.bin", dbg_chunk.build());

  std::vector<uint8_t> trailing = clean_min.build();
  trailing.push_back(0x00);
  trailing.push_back(0x00);
  write_file(dir, "trailing_data.bin", trailing);

  return 0;
}
