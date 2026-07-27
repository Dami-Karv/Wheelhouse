#include "ipodemu/irq_controller.h"

namespace ipodemu {

u32 IrqController::bit_for_line(u32 irq_line) {
  return 1u << (irq_line & 31u);
}

u32 IrqController::read32(u32 addr) {
  const u32 raw_lo = pending_lo_ | forced_lo_;
  const u32 raw_hi = pending_hi_ | forced_hi_;
  switch (addr) {
  case 0x00:
    return raw_lo & cpu_en_lo_;
  case 0x04:
    return raw_lo & cop_en_lo_;
  case 0x08:
    return 0;
  case 0x0C:
    return 0;
  case 0x10:
    return raw_lo;
  case 0x14:
    return forced_lo_;
  case 0x20:
    return cpu_en_lo_;
  case 0x24:
    return cpu_en_lo_;
  case 0x28:
    return cpu_en_lo_;
  case 0x2C:
    return cpu_priority_lo_;
  case 0x30:
    return cop_en_lo_;
  case 0x34:
    return cop_en_lo_;
  case 0x38:
    return cop_en_lo_;
  case 0x3C:
    return cop_priority_lo_;
  case 0x100:
    return raw_hi & cpu_en_hi_;
  case 0x104:
    return raw_hi & cop_en_hi_;
  case 0x108:
    return 0;
  case 0x10C:
    return 0;
  case 0x110:
    return raw_hi;
  case 0x114:
    return forced_hi_;
  case 0x120:
    return cpu_en_hi_;
  case 0x124:
    return cpu_en_hi_;
  case 0x128:
    return cpu_en_hi_;
  case 0x12C:
    return cpu_priority_hi_;
  case 0x130:
    return cop_en_hi_;
  case 0x134:
    return cop_en_hi_;
  case 0x138:
    return cop_en_hi_;
  case 0x13C:
    return cop_priority_hi_;
  default:
    return 0;
  }
}

void IrqController::write32(u32 addr, u32 value) {
  switch (addr) {
  case 0x18:
    forced_lo_ |= value;
    break;
  case 0x1C:
    forced_lo_ &= ~value;
    break;
  case 0x24:
    cpu_en_lo_ |= value;
    break;
  case 0x28:
    cpu_en_lo_ &= ~value;
    break;
  case 0x2C:
    cpu_priority_lo_ = value;
    break;
  case 0x34:
    cop_en_lo_ |= value;
    break;
  case 0x38:
    cop_en_lo_ &= ~value;
    break;
  case 0x3C:
    cop_priority_lo_ = value;
    break;
  case 0x118:
    forced_hi_ |= value;
    break;
  case 0x11C:
    forced_hi_ &= ~value;
    break;
  case 0x124:
    cpu_en_hi_ |= value;
    break;
  case 0x128:
    cpu_en_hi_ &= ~value;
    break;
  case 0x12C:
    cpu_priority_hi_ = value;
    break;
  case 0x134:
    cop_en_hi_ |= value;
    break;
  case 0x138:
    cop_en_hi_ &= ~value;
    break;
  case 0x13C:
    cop_priority_hi_ = value;
    break;
  default:
    break;
  }

  // Fastlane-only nudge: some OF paths poll COP_HI_INT_EN_STAT for a wake bit.
  // Expose it once until firmware explicitly disables it through COP_HI_INT_DIS.
  if (fastlane_ && addr == 0x138) {
    forced_hi_ &= ~value;
  }
}

void IrqController::raise(u32 irq_line) {
  if (irq_line < 32) {
    pending_lo_ |= bit_for_line(irq_line);
  } else {
    pending_hi_ |= bit_for_line(irq_line - 32);
  }
}

void IrqController::clear(u32 irq_line) {
  if (irq_line < 32) {
    pending_lo_ &= ~bit_for_line(irq_line);
  } else {
    pending_hi_ &= ~bit_for_line(irq_line - 32);
  }
}

bool IrqController::irq_asserted() const {
  const u32 raw_lo = pending_lo_ | forced_lo_;
  const u32 raw_hi = pending_hi_ | forced_hi_;
  return ((raw_lo & cpu_en_lo_) != 0) || ((raw_hi & cpu_en_hi_) != 0);
}

IrqControllerState IrqController::snapshot() const {
  IrqControllerState state;
  state.pending_lo = pending_lo_;
  state.cpu_en_lo = cpu_en_lo_;
  state.pending_hi = pending_hi_;
  state.cpu_en_hi = cpu_en_hi_;
  return state;
}

void IrqController::restore(const IrqControllerState& state) {
  pending_lo_ = state.pending_lo;
  cpu_en_lo_ = state.cpu_en_lo;
  pending_hi_ = state.pending_hi;
  cpu_en_hi_ = state.cpu_en_hi;
  cop_en_lo_ = 0;
  cop_en_hi_ = 0;
  forced_lo_ = 0;
  forced_hi_ = 0;
  cpu_priority_lo_ = 0;
  cpu_priority_hi_ = 0;
  cop_priority_lo_ = 0;
  cop_priority_hi_ = 0;
}

} // namespace ipodemu
