#pragma once

#include "ipodemu/mmio_device.h"
#include "ipodemu/types.h"

#include <vector>

namespace ipodemu {

/* Forward-declare Bus so we can store a non-owning pointer for DMA copies. */
class Bus;

struct Pp502xStubState {
  std::vector<u32> words;
};

/* Word-backed PP502x register window (fill-on-write, used for low SoC + device blocks). */
class Pp502xRegStub : public MmioDevice {
public:
  enum class Kind { Generic, LowWithMailbox, DevController, GapClockDma };

  explicit Pp502xRegStub(u32 byte_size, Kind kind = Kind::Generic);

  u32 read32(u32 offset) override;
  void write32(u32 offset, u32 value) override;
  void tick(u32 cpu_instructions) override;

  /*
   * Provide a Bus reference so GapClockDma channels can perform real
   * memory-to-memory copies when a channel is kicked.  Must be called before
   * the first DMA transfer.  Not required for non-DMA kinds.
   */
  void set_bus(Bus* bus) { bus_ = bus; }

  /*
   * Provide a reference to the LowWithMailbox stub so the DevController can
   * simulate the COP posting to the CPU_QUEUE when the CPU wakes it via
   * COP_CTL.  Only needed for Kind::DevController.
   */
  void set_lo_stub(Pp502xRegStub* lo) { lo_stub_ = lo; }

  Pp502xStubState snapshot() const;
  void restore(const Pp502xStubState& state);

private:
  struct GapChannel {
    u32 control_offset = 0;
    u32 status_offset = 0;
    u32 busy_ticks = 0;
  };

  void update_dev_controller_side_effects(u32 offset, u32 value);
  u32 read_dev_controller(u32 offset);
  u32 read_gap_clock_dma(u32 offset);
  void write_gap_clock_dma(u32 offset, u32 value);
  void tick_gap_clock_dma(u32 cpu_instructions);

  std::vector<u32> words_;
  Kind kind_ = Kind::Generic;
  u32 pll_lock_ticks_ = 0;
  bool cop_sleeping_ = true;
  u32 cop_wake_ticks_ = 0;
  std::vector<GapChannel> gap_channels_;
  Bus* bus_ = nullptr;      // non-owning; set by Machine for GapClockDma DMA copies
  Pp502xRegStub* lo_stub_ = nullptr;  // non-owning; set by Machine for COP↔CPU mailbox
};

void seed_pp502x_low_defaults(Pp502xRegStub* stub);
void seed_pp502x_dev_defaults(Pp502xRegStub* stub);

} // namespace ipodemu
