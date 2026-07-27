#pragma once

#include "ipodemu/mmio_device.h"
#include "ipodemu/types.h"

namespace ipodemu {

/*
 * Reads-as-zero / writes-ignored MMIO filler. One instance is shared across every
 * address band that isn't yet decoded — bus.cpp registers it per band so each range
 * still shows up in the registry (and in arm_cpu.cpp's Unicorn mmio map) but does
 * not need its own class or state.
 */
class RazWiDevice : public MmioDevice {
public:
  u32 read32(u32 /*offset*/) override { return 0; }
  void write32(u32 /*offset*/, u32 /*value*/) override {}
};

} // namespace ipodemu
