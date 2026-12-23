// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp test-vector file format (.prv), shared by the Dolphin recorder and the replay runner.
// No Dolphin dependencies. All fields little-endian (host order on x86-64 / ARM64).
//
// File:   PrvFileHeader, then records until EOF.
// Record: PrvRecordHeader, then (sizes from the header):
//   n_read  x { u32 addr, u32 len, u8 bytes[len], pad to 4 }   live-in data: first read of each byte
//                                                              that the call had not written itself
//   n_write x { u32 addr, u32 len, u8 bytes[len], pad to 4 }   final value of every byte written
//   n_code  x { u32 addr, u32 len, u8 bytes[len] }             instruction words executed (big-endian,
//                                                              as in memory; len % 4 == 0)
//   n_mmio  x PrvMmio                                          hardware accesses, in order. Since
//                                                              version 2 also SPR accesses outside
//                                                              PrvState (see PRV_SPR_ADDR)
// Addresses of read/write ranges are physical-style: MEM1 0x00000000.., MEM2 0x10000000..,
// locked cache 0xE0000000.. (effective 0x8/0xC -> 0x0, 0x9/0xD -> 0x1). Code addresses are effective.
#pragma once
#include <cstdint>

namespace PrimeRecomp
{
constexpr uint32_t PRV_FILE_MAGIC = 0x31565250;    // "PRV1"
constexpr uint32_t PRV_RECORD_MAGIC = 0x31434556;  // "VEC1"
constexpr uint32_t PRV_VERSION = 2;
// Version 2: mftb, and mfspr / mtspr of any SPR not held in PrvState (all but XER, LR, CTR, GQR0-7,
// HID2), are logged in the mmio list as 4-byte accesses at PRV_SPR_ADDR + SPR number (TBL 268, TBU 269),
// with the value read into / written from the GPR.
constexpr uint32_t PRV_SPR_ADDR = 0xFFFF0000;
inline bool PrvSprInState(uint32_t spr)
{
  return spr == 1 || spr == 8 || spr == 9 || (spr >= 912 && spr <= 920);
}

enum PrvFlags : uint32_t
{
  PRV_FLAG_HLE = 1,          // Dolphin HLE replaced a function inside the call (accesses missing)
  PRV_FLAG_TIMEBASE = 2,     // mftb / mfspr TBL/TBU/DEC: result depends on timing
  PRV_FLAG_MMIO = 4,         // hardware registers accessed (see mmio list)
  PRV_FLAG_LC_DMA = 8,       // locked-cache DMA inside the call
  PRV_FLAG_RESERVATION = 16, // lwarx/stwcx.
};

#pragma pack(push, 1)
struct PrvFileHeader
{
  uint32_t magic;    // PRV_FILE_MAGIC
  uint32_t version;  // PRV_VERSION
  uint32_t state_size;  // sizeof(PrvState), for sanity checks
  uint32_t reserved;
};

struct PrvState
{
  uint32_t pc, lr, ctr, cr, xer, msr, fpscr, hid2;
  uint32_t gqr[8];
  uint32_t gpr[32];
  uint64_t ps0[32];
  uint64_t ps1[32];
};

struct PrvRecordHeader
{
  uint32_t magic;      // PRV_RECORD_MAGIC
  uint32_t body_size;  // bytes after this header
  char game[8];        // game tag from targets.txt, zero padded
  uint32_t func;       // function entry address
  uint32_t flags;      // PrvFlags
  uint32_t call_index; // which call of this function (1-based, counted from recorder start)
  uint32_t depth;      // number of enclosing recorded frames
  uint64_t instructions;
  uint32_t n_read, n_write, n_code, n_mmio;
  PrvState in;
  PrvState out;
};

struct PrvMmio
{
  uint32_t addr;  // effective address
  uint8_t size;   // 1, 2, 4, 8
  uint8_t write;  // 1 = write
  uint16_t pad;
  uint64_t value;
};
#pragma pack(pop)
}  // namespace PrimeRecomp
