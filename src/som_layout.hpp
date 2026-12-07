// Internal wire-layout constants for HP-UX SOM containers.
//
// Offsets and record sizes are derived from the documented SOM structures
// (HP-UX a.out(4) manual, the historical Linux include/linux/som.h and the
// binutils include/som/aout.h external wire definitions). SOM is big-endian
// (HP-PA); all multi-byte integers are decoded explicitly by the reader.

#pragma once

#include <cstdint>

namespace somgate::layout {

// ---------------------------------------------------------------------------
// Main file header ("struct header" / "struct som_hdr").
// The core prefix through subspace_total is 60 bytes; the full external
// header with all table pointers is 116 bytes.
// ---------------------------------------------------------------------------
constexpr std::size_t HDR_SYSTEM_ID         = 0x00; // u16 BE
constexpr std::size_t HDR_A_MAGIC           = 0x02; // u16 BE
constexpr std::size_t HDR_VERSION_ID        = 0x04; // u32 BE (YYMMDDHH)
constexpr std::size_t HDR_FILE_TIME         = 0x08; // struct sys_clock { u32 secs; u32 nanosecs; }
constexpr std::size_t HDR_ENTRY_SPACE       = 0x10; // u32
constexpr std::size_t HDR_ENTRY_SUBSPACE    = 0x14; // u32
constexpr std::size_t HDR_ENTRY_OFFSET      = 0x18; // u32
constexpr std::size_t HDR_AUX_LOC           = 0x1C; // u32 file offset of aux header area
constexpr std::size_t HDR_AUX_SIZE          = 0x20; // u32 size of aux header area
constexpr std::size_t HDR_SOM_LENGTH        = 0x24; // u32 length of object module
constexpr std::size_t HDR_PRESUMED_DP       = 0x28; // u32
constexpr std::size_t HDR_SPACE_LOC         = 0x2C; // u32
constexpr std::size_t HDR_SPACE_TOTAL       = 0x30; // u32
constexpr std::size_t HDR_SUBSPACE_LOC      = 0x34; // u32
constexpr std::size_t HDR_SUBSPACE_TOTAL    = 0x38; // u32
constexpr std::size_t HDR_LOADER_FIX_LOC    = 0x3C; // u32
constexpr std::size_t HDR_LOADER_FIX_TOTAL  = 0x40; // u32
constexpr std::size_t HDR_SPACE_STR_LOC     = 0x44; // u32 (space/subspace name string table)
constexpr std::size_t HDR_SPACE_STR_SIZE    = 0x48; // u32
constexpr std::size_t HDR_INIT_ARRAY_LOC    = 0x4C; // u32
constexpr std::size_t HDR_COMPILER_LOC     = 0x50; // u32
constexpr std::size_t HDR_SYMBOL_LOC        = 0x54; // u32
constexpr std::size_t HDR_SYMBOL_TOTAL      = 0x58; // u32
constexpr std::size_t HDR_FIXUP_LOC        = 0x5C; // u32
constexpr std::size_t HDR_FIXUP_TOTAL      = 0x60; // u32
constexpr std::size_t HDR_SYMBOL_STR_LOC   = 0x64; // u32 (symbol name string table)
constexpr std::size_t HDR_SYMBOL_STR_SIZE  = 0x68; // u32
constexpr std::size_t HDR_UNLOADABLE_LOC    = 0x6C; // u32
constexpr std::size_t HDR_CHECKSUM         = 0x70; // u32

constexpr std::size_t HEADER_SIZE_CORE = 0x3C; // fields through HDR_SUBSPACE_TOTAL
constexpr std::size_t HEADER_SIZE_FULL = 0x74; // complete external header

// ---------------------------------------------------------------------------
// Known identity values (include/linux/som.h / SomConstants).
// ---------------------------------------------------------------------------
constexpr std::uint16_t SOM_SID_PARISC_1_0 = 0x020Bu;
constexpr std::uint16_t SOM_SID_PARISC_1_1 = 0x0210u;
constexpr std::uint16_t SOM_SID_PARISC_2_0 = 0x0214u;

constexpr std::uint16_t SOM_LIB_EXEC       = 0x0104u;
constexpr std::uint16_t SOM_RELOCATABLE     = 0x0106u;
constexpr std::uint16_t SOM_EXEC_NONSHARE   = 0x0107u;
constexpr std::uint16_t SOM_EXEC_SHARE       = 0x0108u;
constexpr std::uint16_t SOM_EXEC_DEMAND     = 0x010Bu;
constexpr std::uint16_t SOM_LIB_DYN          = 0x010Du;
constexpr std::uint16_t SOM_LIB_SHARE        = 0x010Eu;

// ---------------------------------------------------------------------------
// Space dictionary record (som_external_space_dictionary_record): 8 x u32.
// ---------------------------------------------------------------------------
constexpr std::size_t SP_NAME             = 0x00; // name_pt byte offset in space strings
constexpr std::size_t SP_FLAGS            = 0x04; // big-endian flag word
constexpr std::size_t SP_NUMBER           = 0x08; // architectural space number
constexpr std::size_t SP_SUB_INDEX        = 0x0C; // first subspace record index
constexpr std::size_t SP_SUB_QUANTITY    = 0x10; // number of subspace records
constexpr std::size_t SP_LOADER_FIX_IDX  = 0x14; // first loader fixup record index
constexpr std::size_t SP_LOADER_FIX_QTY  = 0x18; // loader fixup record count
constexpr std::size_t SP_INIT_PTR_QTY     = 0x1C;
constexpr std::size_t SPACE_RECORD_SIZE   = 32;

// Space flag bits (big-endian word, MSB first).
constexpr std::uint32_t SPF_IS_LOADABLE            = 1u << 31;
constexpr std::uint32_t SPF_IS_DEFINED            = 1u << 30;
constexpr std::uint32_t SPF_IS_PRIVATE             = 1u << 29;
constexpr std::uint32_t SPF_HAS_INTERMEDIATE_CODE  = 1u << 28;
constexpr std::uint32_t SPF_IS_TSPECIFIC           = 1u << 27;

// ---------------------------------------------------------------------------
// Subspace dictionary record (som_external_subspace_dictionary_record): 10 x u32.
// ---------------------------------------------------------------------------
constexpr std::size_t SS_SPACE_INDEX      = 0x00; // index into space dictionary
constexpr std::size_t SS_FLAGS            = 0x04;
constexpr std::size_t SS_FILE_LOC_INIT    = 0x08; // file offset of init data (0 for BSS)
constexpr std::size_t SS_INIT_LENGTH      = 0x0C; // initialized byte count
constexpr std::size_t SS_START            = 0x10; // start address within its space
constexpr std::size_t SS_LENGTH           = 0x14; // subspace byte length
constexpr std::size_t SS_ALIGNMENT        = 0x18;
constexpr std::size_t SS_NAME             = 0x1C; // name_pt offset in space strings
constexpr std::size_t SS_FIX_INDEX        = 0x20; // first fixup request record index
constexpr std::size_t SS_FIX_QUANTITY     = 0x24; // fixup record count (stream length)
constexpr std::size_t SUBSPACE_RECORD_SIZE = 40;

// A PA-RISC SOM space spans four 2^30-byte quadrants = 2^32 bytes.
constexpr std::uint64_t SOM_SPACE_ADDRESS_LIMIT = 0x100000000ULL;

// ---------------------------------------------------------------------------
// Fixup (relocation) request record: 5 x u32 = 20 bytes.
// ---------------------------------------------------------------------------
constexpr std::size_t FX_BITS             = 0x00; // packed fixup bitfields
constexpr std::size_t FX_SUBSPACE_OFFSET  = 0x04; // patched word offset in subspace
constexpr std::size_t FX_SYMBOL_ONE       = 0x08; // primary symbol dictionary index
constexpr std::size_t FX_SYMBOL_TWO       = 0x0C; // secondary symbol / expression operand
constexpr std::size_t FX_CONSTANT         = 0x10; // fixup constant
constexpr std::size_t FIXUP_RECORD_SIZE   = 20;

// Fixup bitfield extraction (big-endian word).
constexpr unsigned FXB_NEED_DATA_REF_SHIFT   = 31;
constexpr unsigned FXB_ARG_RELOC_SHIFT       = 21; // 10 bits
constexpr unsigned FXB_ARG_RELOC_MASK        = 0x3FFu;
constexpr unsigned FXB_EXPR_TYPE_SHIFT       = 16; // 5 bits
constexpr unsigned FXB_EXPR_TYPE_MASK        = 0x1Fu;
constexpr unsigned FXB_EXEC_LEVEL_SHIFT      = 14; // 2 bits
constexpr unsigned FXB_FIXUP_FORMAT_SHIFT   = 8;  // 6 bits
constexpr unsigned FXB_FIXUP_FORMAT_MASK     = 0x3Fu;
constexpr unsigned FXB_FIXUP_FIELD_MASK      = 0xFFu;

// ---------------------------------------------------------------------------
// Symbol dictionary record (som_external_symbol_dictionary_record).
// The wire record is 24 bytes: two flag words, name, qualifier, info and
// value. `name` (a byte offset into the symbol string table) is at +4 in
// every variant of the record, which is what the string-index audit uses.
// ---------------------------------------------------------------------------
constexpr std::size_t SYM_FLAGS          = 0x00;
constexpr std::size_t SYM_NAME            = 0x04; // name_pt offset in symbol strings
constexpr std::size_t SYM_FLAGS2          = 0x08;
constexpr std::size_t SYM_QUALIFIER       = 0x0C; // symbol dictionary index
constexpr std::size_t SYM_INFO            = 0x10;
constexpr std::size_t SYM_VALUE           = 0x14;
constexpr std::size_t SYMBOL_RECORD_SIZE  = 24;

// Executable auxiliary header (after the 12-byte aux_id): 10 x s32.
constexpr std::size_t AUX_ID_SIZE          = 12; // aux_id, aux_flags, aux_length
constexpr std::size_t EXEC_TSIZE          = AUX_ID_SIZE + 0 * 4;
constexpr std::size_t EXEC_TMEM           = AUX_ID_SIZE + 1 * 4;
constexpr std::size_t EXEC_TFILE          = AUX_ID_SIZE + 2 * 4;
constexpr std::size_t EXEC_DSIZE          = AUX_ID_SIZE + 3 * 4;
constexpr std::size_t EXEC_DMEM           = AUX_ID_SIZE + 4 * 4;
constexpr std::size_t EXEC_DFILE          = AUX_ID_SIZE + 5 * 4;
constexpr std::size_t EXEC_BSIZE          = AUX_ID_SIZE + 6 * 4;
constexpr std::size_t EXEC_ENTRY         = AUX_ID_SIZE + 7 * 4;
constexpr std::size_t EXEC_FLAGS          = AUX_ID_SIZE + 8 * 4;
constexpr std::size_t EXEC_BFILL          = AUX_ID_SIZE + 9 * 4;
constexpr std::size_t EXEC_AUXHDR_SIZE     = AUX_ID_SIZE + 10 * 4; // 52

} // namespace somgate::layout
