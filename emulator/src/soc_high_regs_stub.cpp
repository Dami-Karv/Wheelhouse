#include "ipodemu/soc_high_regs_stub.h"

namespace ipodemu {
namespace {
constexpr u32 kOffCfg0 = 0xF000u;
constexpr u32 kOffCfg1 = 0xF004u;
constexpr u32 kOffCfg2 = 0xF008u;
constexpr u32 kOffCfg3 = 0xF00Cu;
constexpr u32 kOffCfg4 = 0xF010u;
constexpr u32 kOffCfg5 = 0xF014u;

constexpr u32 kExpectedCfg0 = 0x3BF0u;
constexpr u32 kExpectedCfg1 = 0x3A88u;
constexpr u32 kExpectedCfg2 = 0x3A00u;
constexpr u32 kExpectedCfg3 = 0x10000F84u;
constexpr u32 kExpectedCfg4 = 0x20003800u;
constexpr u32 kExpectedCfg5 = 0x3F88u;
} // namespace

bool SocHighRegsStub::sequence_matches_boot_pattern() const {
  const auto it0 = regs_.find(kOffCfg0);
  const auto it1 = regs_.find(kOffCfg1);
  const auto it2 = regs_.find(kOffCfg2);
  const auto it3 = regs_.find(kOffCfg3);
  const auto it4 = regs_.find(kOffCfg4);
  const auto it5 = regs_.find(kOffCfg5);
  if (it0 == regs_.end() || it1 == regs_.end() || it2 == regs_.end() ||
      it3 == regs_.end() || it4 == regs_.end() || it5 == regs_.end()) {
    return false;
  }
  const bool modern_tuple =
      it0->second == kExpectedCfg0 && it1->second == kExpectedCfg1 &&
      it2->second == kExpectedCfg2 && it3->second == kExpectedCfg3 &&
      it4->second == kExpectedCfg4 && it5->second == kExpectedCfg5;
  if (modern_tuple) {
    return true;
  }

  // Older OF paths write only the 0xF010/0xF014 pair repeatedly.
  const u32 legacy_cfg4 = it4->second;
  const u32 legacy_cfg5 = it5->second;
  const bool legacy_pair = ((legacy_cfg4 & 0xFFFFu) == 0x3B00u) &&
                           ((legacy_cfg5 & 0x0FFFu) == 0x0F84u) &&
                           ((legacy_cfg5 & 0xFF000000u) != 0u);
  return legacy_pair;
}

bool SocHighRegsStub::is_mmap_logical_offset(u32 offset) const {
  if (offset < kMmapBase || offset > kMmapLast) {
    return false;
  }
  return ((offset - kMmapBase) & 0x7u) == 0u;
}

bool SocHighRegsStub::is_mmap_physical_offset(u32 offset) const {
  if (offset < kMmapBase || offset > kMmapLast) {
    return false;
  }
  return ((offset - kMmapBase) & 0x7u) == 4u;
}

int SocHighRegsStub::mmap_index_for_offset(u32 offset) const {
  if (offset < kMmapBase || offset > kMmapLast) {
    return -1;
  }
  return static_cast<int>((offset - kMmapBase) / 8u);
}

void SocHighRegsStub::apply_mmap_write(u32 offset, u32 value) {
  const int index = mmap_index_for_offset(offset);
  if (index < 0 || index >= static_cast<int>(windows_.size())) {
    return;
  }
  auto& w = windows_[static_cast<std::size_t>(index)];
  if (is_mmap_logical_offset(offset)) {
    w.logical = value;
    w.logical_written = true;
  } else if (is_mmap_physical_offset(offset)) {
    w.physical = value;
    w.physical_written = true;
  }

  if (w.logical_written && w.physical_written) {
    const bool changed =
        !w.has_committed_pair || w.committed_logical != w.logical ||
        w.committed_physical != w.physical;
    if (changed) {
      ++mmap_commit_count_;
      w.has_committed_pair = true;
      w.committed_logical = w.logical;
      w.committed_physical = w.physical;
    }
  }

  if (sequence_matches_boot_pattern()) {
    ++boot_sequence_matches_;
    last_seq_match_ = static_cast<u32>(boot_sequence_matches_ & 0xFFFFFFFFu);
  }
}

u32 SocHighRegsStub::remap_source_base_for_window(const MmapWindow& window) const {
  const u32 logical = window.committed_logical;
  const u32 physical = window.committed_physical;
  const u32 logical_perms = logical &
                            (kMmapReadMask | kMmapWriteMask | kMmapDataMask |
                             kMmapCodeMask);
  const u32 physical_perms = physical &
                             (kMmapReadMask | kMmapWriteMask | kMmapDataMask |
                              kMmapCodeMask);
  const bool logical_full_perms =
      logical_perms == (kMmapReadMask | kMmapWriteMask | kMmapDataMask |
                        kMmapCodeMask);
  const bool physical_full_perms =
      physical_perms == (kMmapReadMask | kMmapWriteMask | kMmapDataMask |
                         kMmapCodeMask);

  const u32 logical_base = logical & 0xFF000000u;
  const u32 physical_base = physical & 0xFF000000u;

  // Prefer the classic {logical low, physical high+perms} tuple, but accept
  // reversed tuples from alternate boot stages as a fallback.
  if (physical_full_perms && physical_base != 0u) {
    return physical_base;
  }
  if (logical_full_perms && logical_base != 0u) {
    return logical_base;
  }

  // Trace-derived fallback: if one side has a non-zero high base and the other
  // carries at least permission metadata, accept it as remap source.
  if (physical_base != 0u && logical_perms != 0u) {
    return physical_base;
  }
  if (logical_base != 0u && physical_perms != 0u) {
    return logical_base;
  }
  return 0u;
}

SocHighRegsStub::RemapShadow SocHighRegsStub::remap_shadow() const {
  RemapShadow out;
  out.generation = mmap_commit_count_;

  for (const auto& w : windows_) {
    if (!w.has_committed_pair) {
      continue;
    }
    const u32 source_base = remap_source_base_for_window(w);
    if (source_base != 0u) {
      out.valid = true;
      out.source_base = source_base;
      out.logical = w.committed_logical;
      out.physical = w.committed_physical;
      return out;
    }
  }
  return out;
}

u32 SocHighRegsStub::diag_status_word() const {
  // bit0: any MMAP window has been committed.
  // bit1: known six-write tuple observed.
  // bit2: at least one MMAP window has full permission flags.
  u32 status = 0u;
  if (mmap_commit_count_ > 0) {
    status |= 0x1u;
  }
  if (boot_sequence_matches_ > 0) {
    status |= 0x2u;
  }
  for (const auto& w : windows_) {
    if (!w.physical_written) {
      continue;
    }
    const u32 perms = w.physical &
                      (kMmapReadMask | kMmapWriteMask | kMmapDataMask |
                       kMmapCodeMask);
    if (perms == (kMmapReadMask | kMmapWriteMask | kMmapDataMask |
                  kMmapCodeMask)) {
      status |= 0x4u;
      break;
    }
  }
  return status;
}

bool SocHighRegsStub::is_cache_status_offset(u32 offset) const {
  return (offset >= kCacheStatusCpuBase && offset <= kCacheStatusCpuEnd) ||
         (offset >= kCacheStatusCopBase && offset <= kCacheStatusCopEnd);
}

bool SocHighRegsStub::is_cache_bank_offset(u32 offset) const {
  return (offset >= kCacheDataBase && offset <= kCacheDataEnd) ||
         is_cache_status_offset(offset) ||
         (offset >= kCacheFlushBase && offset <= kCacheFlushEnd) ||
         (offset >= kCacheInvalidateBase && offset <= kCacheInvalidateEnd);
}

u32 SocHighRegsStub::read32(u32 offset) {
  /* Cache status banks: return VALID | MAX_ADDRESS for all cache lines.
   * This matches what Rockbox cache_invalidate_special() writes, so
   * firmware verification loops see the expected status pattern. */
  if (is_cache_status_offset(offset)) {
    return kCacheLineValid | kCacheAddressMask;
  }

  /* Cache data/flush/invalidate banks: return 0 on read */
  if (is_cache_bank_offset(offset)) {
    return 0;
  }

  /* Cache control registers */
  if (offset == kCacheMaskOff) {
    return cache_mask_;
  }
  if (offset == kCacheOperationOff) {
    /* Return 0 when operation is complete (bits auto-clear) */
    return (cache_busy_ticks_ > 0u) ? (kCacheOpFlush | kCacheOpInvalidate) : 0u;
  }
  if (offset == kCacheFlushMaskOff) {
    return cache_flush_mask_;
  }

  if (offset == kDiagStatus) {
    return diag_status_word();
  }
  if (offset == kDiagCommitCountLo) {
    return static_cast<u32>(mmap_commit_count_ & 0xFFFFFFFFull);
  }
  if (offset == kDiagLastSeqLo) {
    return last_seq_match_;
  }
  if (is_mmap_physical_offset(offset)) {
    // Keep MMAP physical permissions poll-friendly after tuple writes so
    // firmware loops that verify access flags can advance.
    const auto it = regs_.find(offset);
    const u32 base = (it != regs_.end()) ? it->second : 0u;
    if (fastlane_ || boot_sequence_matches_ > 0) {
      return base | kMmapReadMask | kMmapWriteMask | kMmapDataMask |
             kMmapCodeMask | 0x1u;
    }
    return base;
  }
  const auto it = regs_.find(offset);
  if (it != regs_.end()) {
    return it->second;
  }
  return 0;
}

void SocHighRegsStub::write32(u32 offset, u32 value) {
  /* Cache data/flush/invalidate banks: accept writes silently */
  if (is_cache_bank_offset(offset) && !is_cache_status_offset(offset)) {
    /* Cache status writes also accepted — firmware writes status words
     * to invalidate lines (cache_invalidate_special pattern). */
    return;
  }
  if (is_cache_status_offset(offset)) {
    /* Accept cache status writes silently — firmware writes VALID|ADDR patterns */
    return;
  }

  /* Cache control registers */
  if (offset == kCacheMaskOff) {
    cache_mask_ = value;
    return;
  }
  if (offset == kCacheOperationOff) {
    if ((value & (kCacheOpFlush | kCacheOpInvalidate)) != 0u) {
      cache_busy_ticks_ = fastlane_ ? kCacheBusyDelayFastlane : kCacheBusyDelay;
      if (cache_ctl_ != nullptr) {
        cache_ctl_->set_busy(true);
      }
    }
    return;
  }
  if (offset == kCacheFlushMaskOff) {
    cache_flush_mask_ = value;
    return;
  }

  regs_[offset] = value;
  if (offset >= kMmapBase && offset <= kMmapLast) {
    apply_mmap_write(offset, value);
  }
}

void SocHighRegsStub::tick(u32 cpu_instructions) {
  if (cache_busy_ticks_ > 0u) {
    if (cache_busy_ticks_ > cpu_instructions) {
      cache_busy_ticks_ -= cpu_instructions;
    } else {
      cache_busy_ticks_ = 0u;
      if (cache_ctl_ != nullptr) {
        cache_ctl_->set_busy(false);
      }
    }
  }
}

} // namespace ipodemu
