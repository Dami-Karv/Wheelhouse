#pragma once

#include "ipodemu/mmio_device.h"
#include "ipodemu/types.h"

namespace ipodemu {

class IrqController;

struct TimerBlockState {
  u32 counter0 = 0;
  u32 compare0 = 0;
  u32 control0 = 0;
  u32 counter1 = 0;
  u32 compare1 = 0;
  u32 control1 = 0;
  u32 usec_counter = 0;
  u32 ticks_per_instruction = 0;
  u32 tick_remainder = 0;
};

class TimerBlock : public MmioDevice {
public:
  explicit TimerBlock(IrqController& irq, u32 ticks_per_instruction);

  void tick(u32 cpu_instructions) override;
  u32 read32(u32 addr) override;
  void write32(u32 addr, u32 value) override;

  TimerBlockState snapshot() const;
  void restore(const TimerBlockState& state);

private:
  IrqController& irq_;

  struct Channel {
    u32 counter = 0;
    u32 compare = 0;
    u32 control = 0;    // supports both high-bit (31/30) and low-bit (1/0) enable/irq styles
    u32 irq_line = 0;
    bool irq_raised = false;  // tracks whether IRQ is currently asserted
  };

  // PP5020/PP5022 timers are IRQ 0 and IRQ 1 respectively.
  Channel channels_[2] = {{0, 0, 0, 0, false}, {0, 0, 0, 1, false}};
  u32 usec_counter_ = 0;
  u32 ticks_per_instruction_ = 8;
  u32 tick_remainder_ = 0;
};

} // namespace ipodemu
