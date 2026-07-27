#include "ipodemu/hw700_stub.h"

#include <algorithm>
#include <array>

namespace ipodemu {
namespace {

/*
 * PP5022 ADC: status + channel data at 0x70008A00..0x70008A40.
 * Status read always reports "conversion complete" so Rockbox power_init
 * poll loops fall through instead of spinning forever.
 */
constexpr u32 kAdcRegionBase = 0x8A00u;
constexpr u32 kAdcRegionEnd = 0x8A40u;
constexpr u32 kAdcStatusOffset = 0x8A00u;
constexpr u32 kAdcStatusConversionDone = 0x80u;

/*
 * Channel map derived from Rockbox target/arm/ipod/adc-ipod-pcf.c and
 * power-ipod.c. Values are 10-bit ADC codes scaled to land inside the
 * "healthy" bands used by Rockbox battery + thermal decisions:
 *   - Battery ~3.95 V so power_init does not trigger low-battery shutdown
 *   - Charger present but not actively charging
 *   - Temperature ~25 C so thermal throttle paths stay idle
 */
constexpr u32 kAdcChannelBatteryOffset = 0x8A18u;
constexpr u32 kAdcChannelChargerOffset = 0x8A1Au;
constexpr u32 kAdcChannelTemperatureOffset = 0x8A1Cu;
constexpr u32 kAdcChannelAccessoryOffset = 0x8A1Eu;
constexpr u32 kAdcChannelHeadphoneOffset = 0x8A20u;

constexpr u32 kAdcBatteryCode = 0x02D0u;   // ~720 -> ~3.95 V
constexpr u32 kAdcChargerCode = 0x0000u;   // no external charger
constexpr u32 kAdcTemperatureCode = 0x0200u;
constexpr u32 kAdcAccessoryCode = 0x0000u;
constexpr u32 kAdcHeadphoneCode = 0x0000u;

bool offset_in_adc_region(u32 offset) {
  return offset >= kAdcRegionBase && offset < kAdcRegionEnd;
}

u32 adc_value_for_offset(u32 offset) {
  switch (offset) {
  case kAdcStatusOffset:
    return kAdcStatusConversionDone;
  case kAdcChannelBatteryOffset:
    return kAdcBatteryCode;
  case kAdcChannelChargerOffset:
    return kAdcChargerCode;
  case kAdcChannelTemperatureOffset:
    return kAdcTemperatureCode;
  case kAdcChannelAccessoryOffset:
    return kAdcAccessoryCode;
  case kAdcChannelHeadphoneOffset:
    return kAdcHeadphoneCode;
  default:
    // Other ADC words (channel address, control shadows) read as zero which
    // Rockbox treats as "idle channel" and skips.
    return 0u;
  }
}

} // namespace

const Hw700Stub::RegisterRule* Hw700Stub::find_rule(u32 offset) {
  static const std::array<RegisterRule, 36> kRules = {{
      // ---- PP5022 chip-ID / clock / power (0x70000000 base) ----
      // Loader2 extracts bits 23:16 and expects ASCII '2' for PP5022.
      {0x00, 0x50325022u, 0u, 0u, 0u, 0u},        // CHIP_ID
      {0x04, 0x02000050u, 0u, 0u, 0u, 0u},        // CHIP_REVISION
      {0x08, 0x00000018u, 0u, 0u, 0u, 0u},
      {0x10, 0x40040000u, 0u, 0u, 0u, 0u},
      {0x14, 0x00000001u, 0x00000001u, 0u, 0u, 0u}, // clock-src ready
      {0x24, 0x00000000u, 0u, 0u, 0u, 0u},          // fastlane wobble (see read32)
      {0x28, 0x00000080u, 0x00000080u, 0u, 0u, 0u},
      {0x30, 0x00000000u, 0u, 0u, 0u, 0u},          // fastlane PLL
      {0x34, 0x00000001u, 0u, 0u, 0u, 0u},
      {0x38, 0x00000001u, 0u, 0u, 0u, 0u},
      {0x3C, 0x00000001u, 0u, 0u, 0u, 0u},
      {0x40, 0x00000001u, 0x00000001u, 0u, 0u, 0u}, // power-on status: on
      {0x44, 0x00000001u, 0x00000001u, 0u, 0u, 0u},
      {0x60, 0x00000020u, 0x00000020u, 0u, 0u, 0u},
      {0x88, 0x00000001u, 0x00000001u, 0u, 0u, 0u},
      {0x8C, 0x00000001u, 0x00000001u, 0u, 0u, 0u}, // wake-on-irq enable
      // ---- PP5022 I2C-0 / PCF50605 path (0x70002xxx) ----
      {0x2800, 0x00000000u, 0u, (1u << 31), 0u, 0u},
      {0x2808, 0x00000001u, 0x00000001u, 0u, 0u, 0u},
      {0x280C, 0x00000000u, 0u, 0u, 0u, 0u},
      {0x2840, 0x00000000u, 0u, 0u, 0u, 0u},
      {0x2880, 0x00000000u, 0u, 0u, 0u, 0u},
      // ---- ATA/clock glue (0x70003xxx) ----
      {0x3800, 0x00000000u, 0u, 0u, 0u, 0u},        // fastlane wobble
      // ---- USB OTG core (0x70004xxx) ----
      /*
       * GRSTCTL (0x7000400C): bit 31 = AHB master idle.  Rockbox usb-pp.c spins
       * on "while (!(USB_GRSTCTL & BIT31))" after a core soft-reset.  Always
       * report idle so that loop exits immediately when USB is not enumerated.
       */
      {0x400C, 0x80000000u, 0x80000000u, 0u, 0u, 0u},
      /*
       * GOTGCTL (0x70004024): bits 19:18 = A/B-session valid.  Return B-session
       * valid (0x40000) so OTG state machine stays in "peripheral" mode without
       * an active host on the bus.
       */
      {0x4024, 0x00040000u, 0x00040000u, 0u, 0u, 0u},
      /* GINTSTS (0x70004014): clear = no USB interrupts pending at start. */
      {0x4014, 0x00000000u, 0u, 0u, 0u, 0u},
      /* DSTS (0x70004408): device status — not suspended, full-speed. */
      {0x4408, 0x00000006u, 0u, 0u, 0u, 0u},
      // ---- PP5022 serial port / UART (0x70005xxx) ----
      /*
       * UART_STS (0x70005028): bit 5 = TX-not-full (ready to accept byte).
       * Rockbox serial_printf polls this bit; without it the write loop spins.
       */
      {0x5028, 0x00000020u, 0x00000020u, 0u, 0u, 0u},
      // ---- ADC / misc (0x70008xxx handled separately, but anchor a few) ----
      {0x8204, 0x00000001u, 0x00000001u, 0u, 0u, 0u},
      // ---- PP5022 LCD video path (0x7000Axxx / 0x7000Bxxx) ----
      {0xAD04, 0x00404040u, 0x00404040u, 0u, 0u, 0u},
  }};

  for (const auto& rule : kRules) {
    if (rule.offset == offset) {
      return &rule;
    }
  }
  return nullptr;
}

u32 Hw700Stub::latched(u32 offset) const {
  const auto it = regs_.find(offset);
  return it == regs_.end() ? 0u : it->second;
}

u32 Hw700Stub::read32(u32 offset) {
  if (offset_in_adc_region(offset)) {
    return adc_value_for_offset(offset);
  }

  if (fastlane_) {
    if (offset == 0x24u) {
      ++read_counter_24_;
      return (latched(offset) | 0xC0u | ((read_counter_24_ & 1u) << 4u));
    }
    if (offset == 0x28u) {
      ++read_counter_28_;
      const u32 wobble = ((read_counter_28_ & 7u) == 0u) ? 0u : 0x80u;
      return (latched(offset) & ~0x80u) | wobble;
    }
    if (offset == 0x30u) {
      ++read_counter_30_;
      const bool ready = busy_ticks_30_ == 0u;
      const u32 pulse = ((read_counter_30_ & 3u) == 0u) ? 0x4u : 0u;
      return latched(offset) | 0x6000u | pulse | (ready ? 0x1u : 0u);
    }
    if (offset == 0x3800u) {
      ++read_counter_3800_;
      return latched(offset) | (busy_ticks_3800_ == 0u ? 0x1u : 0u);
    }
  }

  const RegisterRule* rule = find_rule(offset);
  u32 value = latched(offset);
  if (rule != nullptr && value == 0u) {
    value = rule->reset_value;
  }

  if (rule != nullptr) {
    value |= rule->set_only_mask;
    value &= ~rule->clear_only_mask;
  }
  return value;
}

void Hw700Stub::write32(u32 offset, u32 value) {
  const RegisterRule* rule = find_rule(offset);
  if (rule == nullptr) {
    regs_[offset] = value;
    return;
  }

  u32 current = read32(offset);
  const u32 writeable_mask = ~rule->ro_mask;
  u32 next = (current & ~writeable_mask) | (value & writeable_mask);

  // Sticky bits remain set once observed high.
  next |= (current & rule->sticky_mask);
  next |= rule->set_only_mask;
  next &= ~rule->clear_only_mask;

  regs_[offset] = next;

  if (offset == 0x30u && (value & 0x6000u) != 0u) {
    busy_ticks_30_ = fastlane_ ? 4u : 24u;
  }
  if (offset == 0x3800u) {
    busy_ticks_3800_ = fastlane_ ? 4u : 24u;
  }
}

void Hw700Stub::tick(u32 cpu_instructions) {
  if (busy_ticks_30_ > cpu_instructions) {
    busy_ticks_30_ -= cpu_instructions;
  } else {
    busy_ticks_30_ = 0;
  }
  if (busy_ticks_3800_ > cpu_instructions) {
    busy_ticks_3800_ -= cpu_instructions;
  } else {
    busy_ticks_3800_ = 0;
  }
}

Hw700StubState Hw700Stub::snapshot() const {
  Hw700StubState state;
  state.entries.reserve(regs_.size());
  for (const auto& kv : regs_) {
    state.entries.push_back(kv);
  }
  std::sort(state.entries.begin(), state.entries.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
  return state;
}

void Hw700Stub::restore(const Hw700StubState& state) {
  regs_.clear();
  for (const auto& e : state.entries) {
    regs_[e.first] = e.second;
  }
}

} // namespace ipodemu
