#pragma once

#include "ipodemu/mmio_device.h"
#include "ipodemu/types.h"

#include <unordered_map>

namespace ipodemu {

/*
 * CF/peripheral bridge with PP5002-compatible register decode.
 *
 * Apple OF firmware (even on PP5022 hardware) probes the 0xCF004xxx region
 * using PP5002-era register semantics.  This stub implements the registers
 * the firmware actually touches during early boot so it can progress past
 * its init polling loops.
 *
 * Key registers (offsets relative to 0xCF000000):
 *   0x4000  TIMING1_CTL
 *   0x4008  TIMING2_CTL
 *   0x4024  CACHE_CTL   (PP5002: RUN=0x1, INIT=0x2)
 *   0x4030  PP_VER1
 *   0x4034  PP_VER2
 *   0x4038  PP_VER3
 *   0x403C  PP_VER4
 *   0x4050  PROC_STAT   (CPU_SLEEPING=0x8000, COP_SLEEPING=0x4000)
 *   0x4054  CPU_CTL     (PP5002: SLEEP=0xCA, WAKE=0xCE)
 *   0x4058  COP_CTL     (PP5002: SLEEP=0xCA, WAKE=0xCE)
 *   0x5030  Mailbox (existing)
 */
class CfBridgeStub : public MmioDevice {
public:
  void set_fastlane(bool enabled) { fastlane_ = enabled; }

  u32 read32(u32 offset) override;
  void write32(u32 offset, u32 value) override;
  void tick(u32 cpu_instructions) override;

private:
  void maybe_schedule_transition(u32 value);

  std::unordered_map<u32, u32> regs_;
  bool fastlane_ = false;
  u32 status_read_count_ = 0;
  u32 transition_ticks_ = 0;
  u32 command_write_count_ = 0;
  u32 mailbox_seq_ = 0;

  /* PP5002 cache control at 0x4024 */
  u32 cache_ctl_ = 0;
  u32 cache_init_ticks_ = 0;

  /* PP5002 processor control */
  bool cpu_sleeping_ = false;
  bool cop_sleeping_ = true;  /* COP starts asleep */
};

} // namespace ipodemu
