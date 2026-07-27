#include "ipodemu/cf_bridge_stub.h"

namespace ipodemu {
namespace {
/* Original generic FSM offsets (kept for backward compat with existing probes) */
constexpr u32 kOffStatus = 0x4024u;
constexpr u32 kOffCtrl = 0x4000u;
constexpr u32 kOffId = 0x4004u;
constexpr u32 kOffCommand = 0x4058u;
constexpr u32 kOffMailbox = 0x5030u;
constexpr u32 kStatusReady = 0x1u;
constexpr u32 kStatusAck = 0x2u;
constexpr u32 kStatusLive = 0x20u;
constexpr u32 kStatusInitDone = 0x80u;
constexpr u32 kStatusBusy = 0x100u;
constexpr u32 kCtrlKick = 0x1u;

/* PP5002 register offsets (from pp5002.h) */
constexpr u32 kOffTiming1 = 0x4000u;
constexpr u32 kOffTiming2 = 0x4008u;
constexpr u32 kOffCacheCfCtl = 0x4024u;  /* PP5002 CACHE_CTL */
constexpr u32 kOffPpVer1 = 0x4030u;
constexpr u32 kOffPpVer2 = 0x4034u;
constexpr u32 kOffPpVer3 = 0x4038u;
constexpr u32 kOffPpVer4 = 0x403Cu;
constexpr u32 kOffProcStat = 0x4050u;
constexpr u32 kOffCpuCtlPp5002 = 0x4054u;
constexpr u32 kOffCopCtlPp5002 = 0x4058u;

/* PP5002 cache control bits */
constexpr u32 kCachePp5002Run = 0x1u;
constexpr u32 kCachePp5002Init = 0x2u;

/* PP5002 processor control bytes */
constexpr u32 kProcSleep5002 = 0xCAu;
constexpr u32 kProcWake5002 = 0xCEu;
constexpr u32 kProcStatCpuSleeping = 0x8000u;
constexpr u32 kProcStatCopSleeping = 0x4000u;

/* PP version identifiers - plausible values for PP5022 hardware */
constexpr u32 kPpVer1Val = 0x00000037u;
constexpr u32 kPpVer2Val = 0x00000014u;
constexpr u32 kPpVer3Val = 0x00000006u;
constexpr u32 kPpVer4Val = 0x00000060u;

/* Cache init delay in instruction ticks */
constexpr u32 kCacheInitDelay = 16u;
constexpr u32 kCacheInitDelayFastlane = 2u;
} // namespace

u32 CfBridgeStub::read32(u32 offset) {
  /*
   * PP5002 CACHE_CTL at 0x4024 — this is the primary hot-loop register.
   * Apple OF writes INIT|RUN, then polls until RUN is set and INIT is clear.
   */
  if (offset == kOffCacheCfCtl) {
    u32 result = cache_ctl_;
    if (cache_init_ticks_ == 0u && transition_ticks_ == 0u) {
      /* Init complete: report RUN set, INIT cleared */
      result = (result | kCachePp5002Run) & ~kCachePp5002Init;
    } else {
      /* Still initializing / transitioning */
      result |= kCachePp5002Init;
      result &= ~kCachePp5002Run;
    }
    return result;
  }

  /* PP version registers — stable non-zero identifiers */
  if (offset == kOffPpVer1) return kPpVer1Val;
  if (offset == kOffPpVer2) return kPpVer2Val;
  if (offset == kOffPpVer3) return kPpVer3Val;
  if (offset == kOffPpVer4) return kPpVer4Val;

  /* PROC_STAT at 0x4050 — firmware polls for COP sleeping status */
  if (offset == kOffProcStat) {
    u32 stat = 0;
    if (cpu_sleeping_) stat |= kProcStatCpuSleeping;
    if (cop_sleeping_) stat |= kProcStatCopSleeping;
    return stat;
  }

  /* CPU_CTL at 0x4054 (PP5002 style, single byte in real HW) */
  if (offset == kOffCpuCtlPp5002) {
    return cpu_sleeping_ ? kProcSleep5002 : kProcWake5002;
  }

  /* COP_CTL at 0x4058 (PP5002 style) — also kOffCommand in the generic model */
  if (offset == kOffCopCtlPp5002) {
    /* Provide both: PP5002 proc control + generic command heartbeat */
    u32 result = cop_sleeping_ ? kProcSleep5002 : kProcWake5002;
    /* OR in the mailbox sequence for generic command polling compatibility */
    result |= (mailbox_seq_ & 0xFFu) << 8;
    return result;
  }

  /* TIMING registers — return latched values */
  if (offset == kOffTiming1 || offset == kOffTiming2) {
    const auto it = regs_.find(offset);
    return (it != regs_.end()) ? it->second : 0;
  }

  /* Generic status path (also at 0x4024 but handled above) */
  if (offset == kOffStatus && offset != kOffCacheCfCtl) {
    /* Dead code — both are 0x4024. Kept for clarity. */
    return 0;
  }

  if (offset == kOffCtrl) {
    return regs_[kOffCtrl] | kCtrlKick;
  }
  if (offset == kOffId) {
    /* Stable non-zero signature for firmware probe paths. */
    return 0x43504642u; // "CPFB"
  }
  if (offset == kOffMailbox) {
    return regs_[kOffMailbox] | ((mailbox_seq_ & 0xFFFFu) << 8u);
  }

  const auto it = regs_.find(offset);
  if (it != regs_.end()) {
    return it->second;
  }
  return 0;
}

void CfBridgeStub::write32(u32 offset, u32 value) {
  regs_[offset] = value;

  /* PP5002 CACHE_CTL */
  if (offset == kOffCacheCfCtl) {
    cache_ctl_ = value;
    if ((value & kCachePp5002Init) != 0u) {
      /* Firmware is requesting cache init — schedule a delay */
      cache_init_ticks_ = fastlane_ ? kCacheInitDelayFastlane : kCacheInitDelay;
    }
    return;
  }

  /* PP5002 CPU_CTL */
  if (offset == kOffCpuCtlPp5002) {
    if ((value & 0xFFu) == kProcSleep5002) {
      cpu_sleeping_ = true;
    } else if ((value & 0xFFu) == kProcWake5002) {
      cpu_sleeping_ = false;
    }
    /* PP502x style: 0x80000000 = sleep, 0 = wake */
    if (value == 0x80000000u) {
      cpu_sleeping_ = true;
    } else if (value == 0u) {
      cpu_sleeping_ = false;
    }
    return;
  }

  /* PP5002 COP_CTL */
  if (offset == kOffCopCtlPp5002) {
    if ((value & 0xFFu) == kProcSleep5002) {
      cop_sleeping_ = true;
    } else if ((value & 0xFFu) == kProcWake5002) {
      cop_sleeping_ = false;
    }
    /* PP502x style */
    if (value == 0x80000000u) {
      cop_sleeping_ = true;
    } else if (value == 0u) {
      cop_sleeping_ = false;
    }
    ++command_write_count_;
    ++mailbox_seq_;
    maybe_schedule_transition(value);
    return;
  }

  if (offset == kOffCtrl || offset == kOffMailbox) {
    if (offset == kOffMailbox) {
      ++command_write_count_;
      ++mailbox_seq_;
    }
    maybe_schedule_transition(value);
  }
}

void CfBridgeStub::tick(u32 cpu_instructions) {
  /* Generic transition timer */
  if (transition_ticks_ > cpu_instructions) {
    transition_ticks_ -= cpu_instructions;
  } else {
    transition_ticks_ = 0;
  }

  /* PP5002 cache init countdown */
  if (cache_init_ticks_ > cpu_instructions) {
    cache_init_ticks_ -= cpu_instructions;
  } else {
    cache_init_ticks_ = 0;
  }
}

void CfBridgeStub::maybe_schedule_transition(u32 value) {
  if ((value & (kCtrlKick | kStatusAck)) != 0u) {
    transition_ticks_ = fastlane_ ? 2u : 24u;
    regs_[kOffStatus] &= ~(kStatusReady | kStatusInitDone);
    regs_[kOffStatus] |= kStatusBusy;
  }
}

} // namespace ipodemu
