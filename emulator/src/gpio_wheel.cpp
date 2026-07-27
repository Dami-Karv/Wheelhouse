#include "ipodemu/gpio_wheel.h"

#include "ipodemu/irq_controller.h"

namespace ipodemu {
namespace {
constexpr u32 kClickwheelI2cIrqLine = 40;

/*
 * PP5022 I2C controller shares this MMIO window. Rockbox's I2C driver
 * (firmware/target/arm/pp/i2c-pp.c) polls a status word at +0x1C for the
 * "transfer done / ack received" bits, and the WM8758 codec init spins on
 * the same word. With no real codec attached we synthesize the "idle+ack"
 * response so audiohw_init completes silently instead of hanging.
 */
constexpr u32 kI2cStatusAckReceived = 0x80u;
constexpr u32 kI2cStatusTransferDone = 0x40u;
constexpr u32 kI2cStatusBusy = 0x01u;

bool offset_is_i2c_status_poll(u32 addr) {
  // Classic PP5020/22 status word + aliased read paths used by newer builds.
  return addr == 0x11Cu || addr == 0x124u || addr == 0x128u ||
         addr == 0x12Cu;
}

bool offset_is_i2c_control_shadow(u32 addr) {
  return addr == 0x108u || addr == 0x110u || addr == 0x118u ||
         addr == 0x120u;
}

bool offset_is_i2c_data_or_count(u32 addr) {
  /*
   * PP5022 I2C RX-FIFO and byte-count registers within the GPIO+I2C window.
   */
  return addr == 0x130u || addr == 0x134u || addr == 0x138u ||
         addr == 0x13Cu;
}

/*
 * Minimal PCF50605 power-management IC register bank.  The Apple OF reads
 * a handful of registers during power-on to determine battery status, charger
 * state, and backlight availability.  Returning plausible "system healthy"
 * values prevents the firmware from entering error/shutdown paths.
 */
u32 pcf50605_register_value(u32 reg_addr) {
  switch (reg_addr & 0xFFu) {
  case 0x00: return 0x35u;         // ID: PCF50605
  case 0x01: return 0x00u;         // INT1: no interrupts
  case 0x02: return 0x00u;         // INT2: no interrupts
  case 0x03: return 0x00u;         // INT3: no interrupts
  case 0x04: return 0x00u;         // INT1M: all masked
  case 0x05: return 0x00u;         // INT2M
  case 0x06: return 0x00u;         // INT3M
  case 0x07: return 0x21u;         // OOCC: ONKEY pressed, system running
  case 0x08: return 0xFFu;         // DCDC1: all outputs enabled
  case 0x09: return 0xFFu;         // DCDC2
  case 0x0A: return 0xFFu;         // DCDC3
  case 0x0B: return 0xFFu;         // DCDC4
  case 0x0C: return 0x07u;         // DCDEC: regulators stable
  case 0x10: return 0x18u;         // BVMC: battery voltage good (~3.9V)
  case 0x28: return 0x01u;         // GPOC: GPIO output control (backlight on)
  case 0x29: return 0x01u;         // GPIO output status
  case 0x2D: return 0x00u;         // RTC seconds
  case 0x2E: return 0x00u;         // RTC minutes
  case 0x2F: return 0x00u;         // RTC hours
  default:   return 0x00u;
  }
}

} // namespace

void GpioWheel::set_irq_controller(IrqController* irq) {
  irq_ = irq;
  sync_packet_interrupt();
}

void GpioWheel::sync_packet_interrupt() {
  if (irq_ == nullptr) {
    return;
  }
  if (packet_queue_.empty()) {
    irq_->clear(kClickwheelI2cIrqLine);
  } else {
    irq_->raise(kClickwheelI2cIrqLine);
  }
}

u32 GpioWheel::wheel_button_bits(u32 buttons) {
  u32 bits = 0;
  if ((buttons & kButtonSelect) != 0) {
    bits |= 0x00000100u;
  }
  if ((buttons & kButtonNext) != 0) {
    bits |= 0x00000200u;
  }
  if ((buttons & kButtonPrev) != 0) {
    bits |= 0x00000400u;
  }
  if ((buttons & kButtonPlayPause) != 0) {
    bits |= 0x00000800u;
  }
  if ((buttons & kButtonMenu) != 0) {
    bits |= 0x00001000u;
  }
  return bits;
}

u32 GpioWheel::packet_for_state(bool touched, u32 wheel_value, u32 buttons) {
  u32 packet = 0x8000001au | wheel_button_bits(buttons);
  packet |= (sequence_ & 0x3Fu) << 24u;
  ++sequence_;
  if (touched) {
    packet |= 0x40000000u;
    packet |= (wheel_value & 0x7Fu) << 16u;
  }
  return packet;
}

void GpioWheel::queue_current_state_packet() {
  packet_queue_.push_back(packet_for_state(touched_, wheel_value_, buttons_));
  sync_packet_interrupt();
}

void GpioWheel::set_buttons(u32 bits) {
  bits &= (kButtonMenu | kButtonPlayPause | kButtonPrev | kButtonNext | kButtonSelect);
  if (bits == buttons_) {
    return;
  }
  buttons_ = bits;
  queue_current_state_packet();
}

void GpioWheel::set_wheel_value(u32 value) {
  value %= 96u;
  if (value == wheel_value_) {
    return;
  }
  wheel_value_ = value;
  if (touched_) {
    queue_current_state_packet();
  }
}

void GpioWheel::set_wheel_touched(bool touched) {
  if (touched_ == touched) {
    return;
  }
  touched_ = touched;
  queue_current_state_packet();
}

void GpioWheel::enqueue_wheel_delta(int delta_steps) {
  if (delta_steps == 0) {
    return;
  }

  if (!touched_) {
    touched_ = true;
    queue_current_state_packet();
  }

  int steps = delta_steps;
  const int direction = (steps > 0) ? 1 : -1;
  while (steps != 0) {
    int next = static_cast<int>(wheel_value_) + direction;
    if (next < 0) {
      next += 96;
    } else if (next >= 96) {
      next -= 96;
    }
    wheel_value_ = static_cast<u32>(next);
    queue_current_state_packet();
    steps -= direction;
  }
}

u32 GpioWheel::read32(u32 addr) {
  switch (addr) {
  case 0x00:
    return buttons_;
  case 0x04: {
    const u32 touch_bit = touched_ ? (1u << 31) : 0;
    return touch_bit | (wheel_value_ << 16);
  }
  case 0x08:
    return gpio_out_;
  case 0x20:
    return c020_;
  case 0x2C:
    return c02c_;
  case 0x30:
    return c030_;
  case 0x100:
    return c100_;
  case 0x104: {
    u32 v = c104_;
    if (!packet_queue_.empty()) {
      v |= 0x04000000u;
    }
    if (opto_start_pending_) {
      // Serializer/opto-keypad transfer complete — set done+ack bits so the
      // bootloader's ser_opto_keypad_cfg / opto_keypad_read poll loop exits.
      opto_start_pending_ = false;
      v |= 0xC0u;  // bit7=done, bit6=ack (same encoding as I2C status)
    }
    return v;
  }
  case 0x140:
    if (!packet_queue_.empty()) {
      const u32 packet = packet_queue_.front();
      packet_queue_.pop_front();
      sync_packet_interrupt();
      return packet;
    }
    sync_packet_interrupt();
    return 0x8000001au | wheel_button_bits(buttons_);
  default:
    if (offset_is_i2c_status_poll(addr)) {
      // Pretend the bus just completed a byte transfer and saw an ack.
      return kI2cStatusAckReceived | kI2cStatusTransferDone;
    }
    if (offset_is_i2c_control_shadow(addr)) {
      // Control shadows read back as "idle" (no busy bit) so kick-and-wait
      // sequences exit on the first status read.
      return kI2cStatusAckReceived & ~kI2cStatusBusy;
    }
    if (offset_is_i2c_data_or_count(addr)) {
      // Return PCF50605 register data based on last I2C register address
      // written. The i2c_sub_register_ tracks the most recent register byte
      // sent on the bus during the address phase.
      return pcf50605_register_value(i2c_sub_register_);
    }
    return 0;
  }
}

void GpioWheel::write32(u32 addr, u32 value) {
  switch (addr) {
  case 0x08:
    gpio_out_ = value;
    break;
  case 0x20:
    c020_ = value;
    break;
  case 0x2C:
    c02c_ = value;
    break;
  case 0x30:
    c030_ = value;
    break;
  case 0x100:
    c100_ = value;
    if (value != 0u) {
      opto_start_pending_ = true;
    }
    break;
  case 0x104:
    c104_ = value;
    break;
  default:
    /*
     * I2C data/control writes: capture the written value as the sub-register
     * address for subsequent PCF50605 read-back from the RX data registers.
     * The firmware typically writes the I2C device addr, then the register
     * index, then triggers a transfer.  We track the last non-zero byte
     * written to any I2C-region offset as the target register.
     */
    if (offset_is_i2c_control_shadow(addr) || offset_is_i2c_data_or_count(addr)) {
      if ((value & 0xFFu) != 0u) {
        i2c_sub_register_ = value & 0xFFu;
      }
    }
    break;
  }
}

GpioWheelState GpioWheel::snapshot() const {
  GpioWheelState state;
  state.buttons = buttons_;
  state.wheel_value = wheel_value_;
  state.touched = touched_ ? 1u : 0u;
  state.sequence = sequence_;
  state.gpio_out = gpio_out_;
  state.c020 = c020_;
  state.c02c = c02c_;
  state.c030 = c030_;
  state.c100 = c100_;
  state.c104 = c104_;
  state.packet_queue.assign(packet_queue_.begin(), packet_queue_.end());
  return state;
}

void GpioWheel::restore(const GpioWheelState& state) {
  buttons_ = state.buttons;
  wheel_value_ = state.wheel_value % 96u;
  touched_ = state.touched != 0;
  sequence_ = state.sequence & 0x3Fu;
  gpio_out_ = state.gpio_out;
  c020_ = state.c020;
  c02c_ = state.c02c;
  c030_ = state.c030;
  c100_ = state.c100;
  c104_ = state.c104;
  packet_queue_.assign(state.packet_queue.begin(), state.packet_queue.end());
  sync_packet_interrupt();
}

} // namespace ipodemu
