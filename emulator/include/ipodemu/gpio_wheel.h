#pragma once

#include "ipodemu/mmio_device.h"
#include "ipodemu/types.h"

#include <deque>
#include <vector>

namespace ipodemu {

class IrqController;

enum GpioButtonBits : u32 {
  kButtonMenu = 1u << 0,
  kButtonPlayPause = 1u << 1,
  kButtonPrev = 1u << 2,
  kButtonNext = 1u << 3,
  kButtonSelect = 1u << 4,
};

struct GpioWheelState {
  u32 buttons = 0;
  u32 wheel_value = 0;
  u32 touched = 0;
  u32 sequence = 0;
  u32 gpio_out = 0;
  u32 c020 = 0;
  u32 c02c = 0;
  u32 c030 = 0;
  u32 c100 = 0;
  u32 c104 = 0;
  std::vector<u32> packet_queue;
};

class GpioWheel : public MmioDevice {
public:
  void set_buttons(u32 bits);
  void set_wheel_value(u32 value);
  void set_wheel_touched(bool touched);
  void enqueue_wheel_delta(int delta_steps);
  void set_irq_controller(IrqController* irq);
  u32 buttons() const { return buttons_; }
  u32 wheel_value() const { return wheel_value_; }
  bool touched() const { return touched_; }

  u32 read32(u32 addr) override;
  void write32(u32 addr, u32 value) override;

  GpioWheelState snapshot() const;
  void restore(const GpioWheelState& state);

private:
  u32 packet_for_state(bool touched, u32 wheel_value, u32 buttons);
  void queue_current_state_packet();
  void sync_packet_interrupt();
  static u32 wheel_button_bits(u32 buttons);

  u32 buttons_ = 0;
  u32 wheel_value_ = 0;
  bool touched_ = false;
  u32 sequence_ = 0;
  u32 gpio_out_ = 0;
  u32 c020_ = 0;
  u32 c02c_ = 0;
  u32 c030_ = 0;
  u32 c100_ = 0;
  u32 c104_ = 0;
  bool opto_start_pending_ = false;
  u32 i2c_sub_register_ = 0;  // last I2C register address byte for PCF50605
  std::deque<u32> packet_queue_;
  IrqController* irq_ = nullptr;
};

} // namespace ipodemu
