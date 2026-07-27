#pragma once

#include "ipodemu/mmio_device.h"
#include "ipodemu/types.h"

namespace ipodemu {

struct IrqControllerState {
  u32 pending_lo = 0;
  u32 cpu_en_lo = 0;
  u32 pending_hi = 0;
  u32 cpu_en_hi = 0;
};

class IrqController : public MmioDevice {
public:
  void set_fastlane(bool enabled) { fastlane_ = enabled; }

  u32 read32(u32 addr) override;
  void write32(u32 addr, u32 value) override;

  void raise(u32 irq_line);
  void clear(u32 irq_line);

  bool irq_asserted() const;

  IrqControllerState snapshot() const;
  void restore(const IrqControllerState& state);

private:
  static u32 bit_for_line(u32 irq_line);

  u32 pending_lo_ = 0;
  u32 cpu_en_lo_ = 0;
  u32 pending_hi_ = 0;
  u32 cpu_en_hi_ = 0;
  u32 cop_en_lo_ = 0;
  u32 cop_en_hi_ = 0;
  u32 forced_lo_ = 0;
  u32 forced_hi_ = 0;
  u32 cpu_priority_lo_ = 0;
  u32 cpu_priority_hi_ = 0;
  u32 cop_priority_lo_ = 0;
  u32 cop_priority_hi_ = 0;
  bool fastlane_ = false;
};

} // namespace ipodemu
