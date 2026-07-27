#pragma once

#include "ipodemu/cache_ctl_stub.h"
#include "ipodemu/mmio_device.h"
#include "ipodemu/types.h"

#include <array>
#include <unordered_map>

namespace ipodemu {

/*
 * PP502x high-region register model for the 0xF0000000..0xF00FFFFF window.
 *
 * Decoded sub-regions (offsets relative to kSocHighRegsBase = 0xF0000000):
 *
 * Cache data/status/flush/invalidate banks:
 *   0x0000..0x1FFF : Cache data (read/write — silently accepted)
 *   0x2000..0x3FFF : Cache data mirror
 *   0x4000..0x5FFF : Cache status base CPU — reads return VALID|MAX_ADDR
 *   0x6000..0x7FFF : Cache status base COP — reads return VALID|MAX_ADDR
 *   0x8000..0xBFFF : Cache flush base — writes accepted silently
 *   0xC000..0xDFFF : Cache invalidate base — writes accepted silently
 *
 * MMAP register bank:
 *   0xF000..0xF03C : 8 logical/physical window pairs (existing)
 *
 * Cache control registers (PP5020):
 *   0xF040         : CACHE_MASK
 *   0xF044         : CACHE_OPERATION (flush=0x2, invalidate=0x4)
 *   0xF048         : CACHE_FLUSH_MASK
 *
 * Diagnostics:
 *   0xFF00..0xFF08 : diagnostic status words (existing)
 */
class SocHighRegsStub : public MmioDevice {
public:
  struct RemapShadow {
    bool valid = false;
    u32 source_base = 0;
    u32 logical = 0;
    u32 physical = 0;
    u64 generation = 0;
  };

  void set_fastlane(bool enabled) { fastlane_ = enabled; }
  void set_cache_ctl(CacheCtlStub* cache_ctl) { cache_ctl_ = cache_ctl; }

  u32 read32(u32 offset) override;
  void write32(u32 offset, u32 value) override;
  void tick(u32 cpu_instructions) override;
  RemapShadow remap_shadow() const;

private:
  struct MmapWindow {
    u32 logical = 0;
    u32 physical = 0;
    bool logical_written = false;
    bool physical_written = false;
    bool has_committed_pair = false;
    u32 committed_logical = 0;
    u32 committed_physical = 0;
  };

  /* MMAP register bank */
  static constexpr u32 kMmapBase = 0xF000u;
  static constexpr u32 kMmapLast = 0xF03Cu;

  /* Cache control registers (PP5020) */
  static constexpr u32 kCacheMaskOff = 0xF040u;
  static constexpr u32 kCacheOperationOff = 0xF044u;
  static constexpr u32 kCacheFlushMaskOff = 0xF048u;

  /* Cache data/status/flush/invalidate banks */
  static constexpr u32 kCacheDataBase = 0x0000u;
  static constexpr u32 kCacheDataEnd = 0x3FFFu;
  static constexpr u32 kCacheStatusCpuBase = 0x4000u;
  static constexpr u32 kCacheStatusCpuEnd = 0x5FFFu;
  static constexpr u32 kCacheStatusCopBase = 0x6000u;
  static constexpr u32 kCacheStatusCopEnd = 0x7FFFu;
  static constexpr u32 kCacheFlushBase = 0x8000u;
  static constexpr u32 kCacheFlushEnd = 0xBFFFu;
  static constexpr u32 kCacheInvalidateBase = 0xC000u;
  static constexpr u32 kCacheInvalidateEnd = 0xDFFFu;

  /* Cache operation bits */
  static constexpr u32 kCacheOpFlush = 0x0002u;
  static constexpr u32 kCacheOpInvalidate = 0x0004u;

  /* Cache line status word bits (from system-pp502x.c) */
  static constexpr u32 kCacheAddressMask = ((1u << 21) - 1u);
  static constexpr u32 kCacheLineValid = (1u << 23);

  /* Diagnostics */
  static constexpr u32 kDiagStatus = 0xFF00u;
  static constexpr u32 kDiagCommitCountLo = 0xFF04u;
  static constexpr u32 kDiagLastSeqLo = 0xFF08u;

  /* MMAP permission masks */
  static constexpr u32 kMmapReadMask = 0x0100u;
  static constexpr u32 kMmapWriteMask = 0x0200u;
  static constexpr u32 kMmapDataMask = 0x0400u;
  static constexpr u32 kMmapCodeMask = 0x0800u;

  bool sequence_matches_boot_pattern() const;
  bool is_mmap_logical_offset(u32 offset) const;
  bool is_mmap_physical_offset(u32 offset) const;
  int mmap_index_for_offset(u32 offset) const;
  u32 remap_source_base_for_window(const MmapWindow& window) const;
  void apply_mmap_write(u32 offset, u32 value);
  u32 diag_status_word() const;
  bool is_cache_status_offset(u32 offset) const;
  bool is_cache_bank_offset(u32 offset) const;

  std::unordered_map<u32, u32> regs_;
  std::array<MmapWindow, 8> windows_{};
  u64 boot_sequence_matches_ = 0;
  u64 mmap_commit_count_ = 0;
  u32 last_seq_match_ = 0;
  bool fastlane_ = false;

  /* Cache operation state */
  CacheCtlStub* cache_ctl_ = nullptr;
  u32 cache_mask_ = 0;
  u32 cache_flush_mask_ = 0;
  u32 cache_busy_ticks_ = 0;
  static constexpr u32 kCacheBusyDelay = 4u;
  static constexpr u32 kCacheBusyDelayFastlane = 1u;
};

} // namespace ipodemu
