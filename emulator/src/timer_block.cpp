#include "ipodemu/timer_block.h"

#include "ipodemu/irq_controller.h"

namespace ipodemu {
namespace {
/*
 * PP5022 timer register layout:
 *   Channel 0: 0x00 = CFG (bits[31:30]=enable|irq, bits[29:0]=compare)
 *              0x04 = VAL (counter value)
 *   Channel 1: 0x08 = CFG
 *              0x0C = VAL
 *   0x10 = USEC counter (free-running microsecond timer)
 *
 * Note: The Apple OF expects bits 31 = enable, bit 30 = IRQ enable in the
 * config word.  The compare value occupies bits[29:0].
 */
constexpr u32 kTimerEnableBit   = 1u << 31;
constexpr u32 kTimerIrqEnBit    = 1u << 30;
constexpr u32 kTimerEnableBitCompat = 1u << 0;
constexpr u32 kTimerIrqEnBitCompat = 1u << 1;
constexpr u32 kCompareMask      = 0x3FFFFFFFu;
constexpr u32 kDefaultTicksPerInstruction = 8;
constexpr u32 kMinTicksPerInstruction = 1;
constexpr u32 kPeripheralTicksPerInstructionUnit = 64;

bool channel_enabled(u32 control) {
  if ((control & (kTimerEnableBit | kTimerIrqEnBit)) != 0u) {
    return (control & kTimerEnableBit) != 0u;
  }
  return (control & kTimerEnableBitCompat) != 0u;
}

bool channel_irq_enabled(u32 control) {
  if ((control & (kTimerEnableBit | kTimerIrqEnBit)) != 0u) {
    return (control & kTimerIrqEnBit) != 0u;
  }
  return (control & kTimerIrqEnBitCompat) != 0u;
}

} // namespace

TimerBlock::TimerBlock(IrqController& irq, u32 ticks_per_instruction)
    : irq_(irq),
      ticks_per_instruction_(ticks_per_instruction == 0 ? kDefaultTicksPerInstruction
                                                        : ticks_per_instruction) {}

void TimerBlock::tick(u32 cpu_instructions) {
  if (cpu_instructions == 0) {
    return;
  }

  const u64 accumulated_ticks =
      static_cast<u64>(cpu_instructions) * ticks_per_instruction_ + tick_remainder_;
  const u32 scaled_ticks = static_cast<u32>(
      accumulated_ticks / kPeripheralTicksPerInstructionUnit);
  tick_remainder_ = static_cast<u32>(
      accumulated_ticks % kPeripheralTicksPerInstructionUnit);
  if (scaled_ticks == 0) {
    return;
  }
  usec_counter_ += scaled_ticks;
  for (Channel& channel : channels_) {
    if (!channel_enabled(channel.control)) {
      continue;
    }

    const u32 compare_val = channel.compare;
    if (compare_val == 0) {
      continue;
    }
    channel.counter += scaled_ticks;
    if (channel.counter >= compare_val) {
      channel.counter %= compare_val;
      if (channel_irq_enabled(channel.control)) {
        irq_.raise(channel.irq_line);
        channel.irq_raised = true;
      }
    }
  }
}

u32 TimerBlock::read32(u32 addr) {
  if (addr == 0x10 || addr == 0x1C) {
    // PP502x OF/Rockbox delay loops poll 0x60005010 as a free-running timer source.
    return usec_counter_;
  }
  if (addr == 0x18) {
    return ticks_per_instruction_;
  }

  /*
   * PP5022 on-chip RTC shadow registers at timer block offset 0x40-0x5C.
   * Rockbox rtc-pp.c reads these for display; a value of 0 (epoch) is safe
   * but returning seconds-elapsed from the usec counter gives a consistent
   * timeline within a session.  Writes are silently absorbed.
   */
  if (addr == 0x40) {
    // Seconds (0-59)
    return (usec_counter_ / 1000000u) % 60u;
  }
  if (addr == 0x44) {
    // Minutes (0-59)
    return (usec_counter_ / 60000000u) % 60u;
  }
  if (addr == 0x48) {
    // Hours (0-23), emulation always starts at 00:xx:xx
    return 0u;
  }
  if (addr == 0x4C) {
    return 1u;  // Day-of-month placeholder (1)
  }
  if (addr == 0x50) {
    return 1u;  // Month placeholder (January)
  }
  if (addr == 0x54) {
    return 2024u;  // Year placeholder
  }

  /* Reading TIMERx_VAL acknowledges its interrupt on real PP502x parts. */
  if (addr == 0x00) return channels_[0].control;
  if (addr == 0x04) {
    irq_.clear(channels_[0].irq_line);
    channels_[0].irq_raised = false;
    return channels_[0].counter;
  }
  if (addr == 0x08) return channels_[1].control;
  if (addr == 0x0C) {
    irq_.clear(channels_[1].irq_line);
    channels_[1].irq_raised = false;
    return channels_[1].counter;
  }

  return 0;
}

void TimerBlock::write32(u32 addr, u32 value) {
  if (addr == 0x18) {
    ticks_per_instruction_ =
        (value < kMinTicksPerInstruction) ? kMinTicksPerInstruction : value;
    return;
  }
  if (addr == 0x1C) {
    usec_counter_ = value;
    return;
  }
  // RTC shadow registers: absorb writes silently.
  if (addr >= 0x40 && addr <= 0x5C) {
    return;
  }

  if (addr == 0x00) {
    channels_[0].control = value;
    channels_[0].compare = value & kCompareMask;
    channels_[0].counter = 0;  // reset counter on config write
    channels_[0].irq_raised = false;
    irq_.clear(channels_[0].irq_line);
    return;
  }
  if (addr == 0x08) {
    channels_[1].control = value;
    channels_[1].compare = value & kCompareMask;
    channels_[1].counter = 0;
    channels_[1].irq_raised = false;
    irq_.clear(channels_[1].irq_line);
    return;
  }
  if (addr == 0x0C) {
    // TIMER2_VAL is read/ack only; writes are ignored.
    return;
  }
  if (addr == 0x10) {
    usec_counter_ = value;
    return;
  }
}

TimerBlockState TimerBlock::snapshot() const {
  TimerBlockState state;
  state.counter0 = channels_[0].counter;
  state.compare0 = channels_[0].compare;
  state.control0 = channels_[0].control;
  state.counter1 = channels_[1].counter;
  state.compare1 = channels_[1].compare;
  state.control1 = channels_[1].control;
  state.usec_counter = usec_counter_;
  state.ticks_per_instruction = ticks_per_instruction_;
  state.tick_remainder = tick_remainder_;
  return state;
}

void TimerBlock::restore(const TimerBlockState& state) {
  channels_[0].counter = state.counter0;
  channels_[0].compare = state.compare0;
  channels_[0].control = state.control0;
  channels_[0].irq_raised = false;
  channels_[1].counter = state.counter1;
  channels_[1].compare = state.compare1;
  channels_[1].control = state.control1;
  channels_[1].irq_raised = false;
  usec_counter_ = state.usec_counter;
  ticks_per_instruction_ = state.ticks_per_instruction == 0
                               ? kDefaultTicksPerInstruction
                               : state.ticks_per_instruction;
  tick_remainder_ = state.tick_remainder % kPeripheralTicksPerInstructionUnit;
}

} // namespace ipodemu
