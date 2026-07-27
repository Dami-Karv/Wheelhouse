#pragma once

#include "ipodemu/mmio_device.h"
#include "ipodemu/types.h"

#include <unordered_map>
#include <utility>
#include <vector>

namespace ipodemu {

struct Hw700StubState {
  std::vector<std::pair<u32, u32>> entries;
};

/*
 * 0x70000000 window catch-all (USB, ADC, MMC, misc) with latched writes.
 * GPIO/clickwheel (0x7000C000) is dispatched before this.
 * See Rockbox firmware/target/arm/pp sources and ipod/lcd-video.c.
 */
class Hw700Stub : public MmioDevice {
public:
  void set_fastlane(bool enabled) { fastlane_ = enabled; }

  u32 read32(u32 offset) override;
  void write32(u32 offset, u32 value) override;
  void tick(u32 cpu_instructions) override;

  Hw700StubState snapshot() const;
  void restore(const Hw700StubState& state);

private:
  struct RegisterRule {
    u32 offset = 0;
    u32 reset_value = 0;
    u32 set_only_mask = 0;
    u32 clear_only_mask = 0;
    u32 sticky_mask = 0;
    u32 ro_mask = 0;
  };

  u32 latched(u32 offset) const;
  static const RegisterRule* find_rule(u32 offset);

  std::unordered_map<u32, u32> regs_;
  bool fastlane_ = false;
  u32 read_counter_24_ = 0;
  u32 read_counter_28_ = 0;
  u32 read_counter_30_ = 0;
  u32 read_counter_3800_ = 0;
  u32 busy_ticks_30_ = 0;
  u32 busy_ticks_3800_ = 0;
};

} // namespace ipodemu
