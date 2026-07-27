#pragma once

#include "ipodemu/types.h"

namespace ipodemu {

class MmioDevice {
public:
  virtual ~MmioDevice() = default;

  virtual u32 read32(u32 offset) = 0;
  virtual void write32(u32 offset, u32 value) = 0;

  /*
   * Most PP peripherals are word-oriented, but BCM2722 and ATA both use
   * architecturally meaningful half-word transfers.  The default keeps the
   * historical word-register behaviour for simple devices.  Devices with a
   * FIFO or latch override these methods so the bus never has to manufacture
   * a read/modify/write transaction with guest-visible side effects.
   */
  virtual u64 read(u32 offset, unsigned size);
  virtual void write(u32 offset, unsigned size, u64 value);
  virtual void tick(u32 cpu_instructions) { (void)cpu_instructions; }
};

struct MmioRegion {
  u32 base = 0;
  u32 size = 0;
  MmioDevice* device = nullptr;
};

} // namespace ipodemu
