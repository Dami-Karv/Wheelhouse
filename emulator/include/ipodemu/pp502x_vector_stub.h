#pragma once

#include "ipodemu/cache_ctl_stub.h"
#include "ipodemu/mmio_device.h"
#include "ipodemu/types.h"

#include <array>
#include <unordered_map>

namespace ipodemu {

/*
 * PP502x vector/remap neighborhood for the 0x6000E000..0x61000000 band.
 *
 * Key decoded regions (offsets relative to kPp502xGap2Base = 0x6000E000):
 *
 *   0x1100..0x117C : INT_VECTOR_ENTRY(0..31) — local IRQ vector table
 *                    (absolute 0x6000F100..0x6000F17C, per pp5020.h)
 *                    Firmware writes handler addresses here, reads them
 *                    back during IRQ dispatch when CACHE_CTL_VECT_REMAP is set.
 *
 *   0xF100        : INT_VECTOR_ENTRY read (legacy offset in some code paths)
 *   0xF104        : Vector base register
 *   0xF108        : Vector control (enable/disable remap)
 *   0xF10C        : Vector acknowledge
 */
class Pp502xVectorStub : public MmioDevice {
public:
  explicit Pp502xVectorStub(CacheCtlStub& cache_ctl) : cache_ctl_(cache_ctl) {}

  u32 read32(u32 offset) override;
  void write32(u32 offset, u32 value) override;

private:
  void apply_vector_control(u32 offset, u32 value);

  CacheCtlStub& cache_ctl_;
  std::unordered_map<u32, u32> regs_;

  /* INT_VECTOR_ENTRY table: 32 entries for IRQ vector handlers.
   * Index maps to INT_VECTOR_ENTRY(v) = 0x6000F100 + v*4
   * Offset from Gap2 base: 0x1100 + v*4 */
  static constexpr u32 kVectorTableBase = 0x1100u;
  static constexpr u32 kVectorTableEntries = 32u;
  static constexpr u32 kVectorTableLast =
      kVectorTableBase + (kVectorTableEntries - 1u) * 4u;
  std::array<u32, kVectorTableEntries> vector_table_{};
};

} // namespace ipodemu
