#include "ipodemu/pp502x_reg_stub.h"

#include "ipodemu/address_map.h"
#include "ipodemu/bus.h"

#include <array>

namespace ipodemu {
namespace {
constexpr u32 kDevRs = 0x04u;
constexpr u32 kDevRs2 = 0x08u;
constexpr u32 kDevEn = 0x0Cu;
constexpr u32 kDevEn2 = 0x10u;
constexpr u32 kClockSource = 0x20u;
constexpr u32 kPllControl = 0x34u;
constexpr u32 kPllStatus = 0x3Cu;
constexpr u32 kCachePriority = 0x44u;
constexpr u32 kCopCtl = 0x1004u;

constexpr u32 kCopSleep = 0x80000000u;
constexpr u32 kCopWakeLatencyTicks = 64u;
constexpr u32 kPllEnableBit = 0x80000000u;
constexpr u32 kPllStatusLocked = 0x80000000u;


constexpr u32 kGapReady = 0x1u;
} // namespace

Pp502xRegStub::Pp502xRegStub(u32 byte_size, Kind kind)
    : words_(static_cast<std::size_t>((byte_size + 3u) / 4u), 0u), kind_(kind) {
  if (kind_ == Kind::GapClockDma) {
    // Hot first-fault channels seen in traces at 0x600090{00,20,40,60} and
    // 0x6000b0{00,20,...,e0}, each with adjacent status words (+0x4).
    static constexpr std::array<u32, 12> kControlOffsets = {
        0x1000u, 0x1020u, 0x1040u, 0x1060u, 0x3000u, 0x3020u,
        0x3040u, 0x3060u, 0x3080u, 0x30A0u, 0x30C0u, 0x30E0u,
    };
    gap_channels_.reserve(kControlOffsets.size());
    for (const u32 off : kControlOffsets) {
      gap_channels_.push_back(GapChannel{off, off + 4u, 0u});
    }
  }
}

u32 Pp502xRegStub::read32(u32 offset) {
  if (kind_ == Kind::LowWithMailbox) {
    switch (offset) {
    case 0x00: {
      // PROC_ID read: keep stable main-CPU identity for PP502x firmware probes.
      const std::size_t idx = 0x00u / 4u;
      if (idx < words_.size()) {
        return words_[idx];
      }
      return 0x55u;
    }
    case 0x1000:
      return words_[0x1000u / 4u];
    case 0x1010: {
      const std::size_t iq = 0x1010u / 4u;
      return words_[iq];
    }
    case 0x1020:
      return words_[0x1020u / 4u];
    default:
      break;
    }
  }

  if (kind_ == Kind::DevController) {
    return read_dev_controller(offset);
  }

  if (kind_ == Kind::GapClockDma) {
    return read_gap_clock_dma(offset);
  }

  const std::size_t index = static_cast<std::size_t>(offset / 4u);
  if (index >= words_.size()) {
    return 0;
  }
  return words_[index];
}

void Pp502xRegStub::write32(u32 offset, u32 value) {
  if (kind_ == Kind::LowWithMailbox) {
    switch (offset) {
    case 0x1004:
      words_[0x1000u / 4u] |= value;
      return;
    case 0x1008:
      words_[0x1000u / 4u] &= ~value;
      return;
    case 0x100C: {
      const std::size_t i = 0x100Cu / 4u;
      if (i < words_.size()) {
        words_[i] = value;
      }
      // CPU_DATA write: immediately signal readiness in CPU_QUEUE (bit 29)
      {
        const std::size_t iq = 0x1010u / 4u;
        if (iq < words_.size()) {
          words_[iq] |= (1u << 29);
        }
      }
      return;
    }
    case 0x1010: {
      const std::size_t i = 0x1010u / 4u;
      if (i < words_.size()) {
        words_[i] = value;
      }
      return;
    }
    case 0x1020: {
      const std::size_t ic = 0x1020u / 4u;
      const std::size_t iq = 0x1010u / 4u;
      if (ic < words_.size()) {
        words_[ic] = value;
      }
      /*
       * Minimal “COP answered” model: CPU posts at COP_QUEUE; CPU_QUEUE gains bit 29
       * for the main CPU to observe (Rockbox MBX semantics, simplified).
       */
      if (iq < words_.size()) {
        words_[iq] |= (1u << 29);
      }
      return;
    }
    default:
      break;
    }
  }

  if (kind_ == Kind::GapClockDma) {
    write_gap_clock_dma(offset, value);
    return;
  }

  const std::size_t index = static_cast<std::size_t>(offset / 4u);
  if (index >= words_.size()) {
    return;
  }
  words_[index] = value;
  if (kind_ == Kind::DevController) {
    update_dev_controller_side_effects(offset, value);
  }
}

void Pp502xRegStub::tick(u32 cpu_instructions) {
  if (kind_ == Kind::DevController) {
    if (pll_lock_ticks_ > cpu_instructions) {
      pll_lock_ticks_ -= cpu_instructions;
    } else if (pll_lock_ticks_ != 0u) {
      pll_lock_ticks_ = 0u;
      const std::size_t status_idx = static_cast<std::size_t>(kPllStatus / 4u);
      if (status_idx < words_.size()) {
        words_[status_idx] |= kPllStatusLocked;
      }
    }
    if (cop_wake_ticks_ > cpu_instructions) {
      cop_wake_ticks_ -= cpu_instructions;
    } else if (cop_wake_ticks_ != 0u) {
      cop_wake_ticks_ = 0u;
      cop_sleeping_ = true;
      const std::size_t mbx_idx = 0x1000u / 4u;
      if (mbx_idx < words_.size()) {
        words_[mbx_idx] |= 0x10u;
      }
      if (lo_stub_ != nullptr) {
        lo_stub_->write32(0x1020u, 1u);
      }
    }
    return;
  }
  if (kind_ == Kind::GapClockDma) {
    tick_gap_clock_dma(cpu_instructions);
  }
}

u32 Pp502xRegStub::read_dev_controller(u32 offset) {
  const std::size_t index = static_cast<std::size_t>(offset / 4u);
  if (index >= words_.size()) {
    return 0;
  }
  if (offset == kCopCtl) {
    /*
     * COP status: The firmware writes 0x80000000 to put COP to sleep,
     * and reads it back to check.  We track the last written value.
     * If the firmware wrote with the sleep bit set, report sleeping.
     * If it wrote without (wake), report awake briefly then auto-sleep.
     */
    u32 control = words_[index] & ~kCopSleep;
    if (cop_sleeping_) {
      control |= kCopSleep;
    }
    return control;
  }
  if (offset == kPllStatus) {
    if (pll_lock_ticks_ == 0u) {
      words_[index] |= kPllStatusLocked;
    } else {
      words_[index] &= ~kPllStatusLocked;
    }
    return words_[index];
  }
  return words_[index];
}

u32 Pp502xRegStub::read_gap_clock_dma(u32 offset) {
  const std::size_t index = static_cast<std::size_t>(offset / 4u);
  if (index >= words_.size()) {
    return 0;
  }

  for (const auto& channel : gap_channels_) {
    if (offset == channel.status_offset) {
      // Report ready + latched status so poll loops can progress.
      return words_[index] | kGapReady;
    }
  }
  return words_[index];
}

void Pp502xRegStub::write_gap_clock_dma(u32 offset, u32 value) {
  const std::size_t index = static_cast<std::size_t>(offset / 4u);
  if (index >= words_.size()) {
    return;
  }
  words_[index] = value;

  for (auto& channel : gap_channels_) {
    if (offset == channel.control_offset) {
      const std::size_t status_idx =
          static_cast<std::size_t>(channel.status_offset / 4u);
      if (status_idx < words_.size()) {
        words_[status_idx] = value & ~kGapReady;
      }
      channel.busy_ticks = 8u;

      /*
       * Attempt an actual memory-to-memory copy if the channel descriptor
       * words immediately after the control register hold plausible source,
       * destination, and byte-count values.  Layout assumed (most common
       * ARM GAP DMA encoding):
       *   control_offset + 0x08 : source physical address
       *   control_offset + 0x0C : destination physical address
       *   control_offset + 0x10 : transfer byte count
       *
       * Guards: both addresses non-zero, they differ, byte count in (0, 4 MB].
       * If the firmware's actual layout differs from this assumption the copy
       * simply does not happen (addresses read as zero from uninitialised
       * words) and boot falls back to the existing busy/done polling model.
       */
      if (bus_ != nullptr && value != 0u) {
        const std::size_t src_idx = (channel.control_offset + 0x08u) / 4u;
        const std::size_t dst_idx = (channel.control_offset + 0x0Cu) / 4u;
        const std::size_t cnt_idx = (channel.control_offset + 0x10u) / 4u;
        if (src_idx < words_.size() && dst_idx < words_.size() &&
            cnt_idx < words_.size()) {
          const u32 src = words_[src_idx];
          const u32 dst = words_[dst_idx];
          const u32 byte_count = words_[cnt_idx];
          constexpr u32 kMaxDmaBytes = 4u * 1024u * 1024u;
          if (src != 0u && dst != 0u && src != dst &&
              byte_count > 0u && byte_count <= kMaxDmaBytes) {
            const u32 words_to_copy = byte_count / 4u;
            for (u32 i = 0; i < words_to_copy; ++i) {
              const u32 word = static_cast<u32>(bus_->read(src + i * 4u, 4u));
              bus_->write(dst + i * 4u, 4u, word);
            }
            // Handle any trailing bytes (sub-word tail)
            const u32 tail = byte_count & 3u;
            if (tail > 0u) {
              const u32 word =
                  static_cast<u32>(bus_->read(src + words_to_copy * 4u, 4u));
              bus_->write(dst + words_to_copy * 4u, tail, word);
            }
          }
        }
      }

      return;
    }
  }
}

void Pp502xRegStub::tick_gap_clock_dma(u32 cpu_instructions) {
  for (auto& channel : gap_channels_) {
    if (channel.busy_ticks > cpu_instructions) {
      channel.busy_ticks -= cpu_instructions;
      continue;
    }
    if (channel.busy_ticks == 0u) {
      continue;
    }
    channel.busy_ticks = 0u;
    const std::size_t status_idx =
        static_cast<std::size_t>(channel.status_offset / 4u);
    if (status_idx < words_.size()) {
      words_[status_idx] |= kGapReady;
    }
  }
}

void Pp502xRegStub::update_dev_controller_side_effects(u32 offset, u32 value) {
  if (offset == kPllControl) {
    const std::size_t status_idx = static_cast<std::size_t>(kPllStatus / 4u);
    if (status_idx >= words_.size()) {
      return;
    }
    if ((value & kPllEnableBit) != 0u) {
      pll_lock_ticks_ = 32u;
      words_[status_idx] &= ~kPllStatusLocked;
    } else {
      pll_lock_ticks_ = 0u;
      words_[status_idx] &= ~kPllStatusLocked;
    }
    return;
  }

  if (offset == kDevRs || offset == kDevRs2) {
    // A reset write clears corresponding enable bits when asserted.
    const bool is_second_bank = (offset == kDevRs2);
    const std::size_t en_idx =
        static_cast<std::size_t>((is_second_bank ? kDevEn2 : kDevEn) / 4u);
    if (en_idx < words_.size()) {
      words_[en_idx] &= ~value;
    }
    return;
  }

  if (offset == kClockSource || offset == kCachePriority ||
      offset == kDevEn || offset == kDevEn2) {
    return;
  }

  /*
   * COP_CTL writes: firmware alternates between 0x80000000 (sleep) and 0
   * (wake).  On wake writes we simulate the COP acknowledging immediately:
   *   1. Set bit 4 (0x10) in MBX_MSG at offset 0x1000 (address 0x60007000)
   *      so core_sleep() sees the COP-ready flag and skips physical sleep.
   *   2. Drive the LowWithMailbox COP_QUEUE (offset 0x1020) which cascades
   *      bit 29 into CPU_QUEUE (0x1010) for core_thread_init sync.
   */
  if (offset == kCopCtl) {
    if ((value & kCopSleep) != 0u) {
      cop_sleeping_ = true;
      cop_wake_ticks_ = 0u;
    } else {
      cop_sleeping_ = false;
      cop_wake_ticks_ = kCopWakeLatencyTicks;
    }
    return;
  }
}

Pp502xStubState Pp502xRegStub::snapshot() const {
  Pp502xStubState state;
  state.words = words_;
  return state;
}

void Pp502xRegStub::restore(const Pp502xStubState& state) {
  if (state.words.size() == words_.size()) {
    words_ = state.words;
  }
}

void seed_pp502x_low_defaults(Pp502xRegStub* stub) {
  if (stub == nullptr) {
    return;
  }
  /* PROC_ID: Rockbox / hwstub read byte at 0x60000000, expect 0x55 on main CPU. */
  stub->write32(0x00, 0x55u);
}

void seed_pp502x_dev_defaults(Pp502xRegStub* stub) {
  if (stub == nullptr) {
    return;
  }
  // Conservative PP502x defaults seen in Rockbox bring-up paths.
  stub->write32(kDevEn, 0xC2000124u);
  stub->write32(kDevEn2, 0x00000000u);
  stub->write32(kCachePriority, 0x0000003Fu);
  stub->write32(kClockSource, 0x20002222u);
  stub->write32(kPllControl, 0x8A220501u);
  stub->write32(kPllStatus, kPllStatusLocked);
  /* COP_CTL at 0x60007004: crt0.S waits until PROC_SLEEP (bit 31) is set. */
  const u32 cop_offset = 0x60007004u - kPp502xDevBase;
  stub->write32(cop_offset, 0x80000000u);
}

} // namespace ipodemu
