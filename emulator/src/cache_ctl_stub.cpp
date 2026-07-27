#include "ipodemu/cache_ctl_stub.h"

namespace ipodemu {
namespace {
/* pp5020.h */
constexpr u32 kCacheCtlReady = 0x4000u;
constexpr u32 kCacheCtlBusy = 0x8000u;
constexpr u32 kCacheCtlVectRemap = 0x0010u;
constexpr u32 kHighVectorBase = 0xFFFF0000u;
constexpr u32 kLowVectorBase = 0x00000000u;
} // namespace

u32 CacheCtlStub::read32(u32 offset) {
  if (offset != 0) {
    return 0;
  }
  /*
   * Firmware polls: while ((CACHE_CTL & CACHE_CTL_BUSY) != 0);
   * After flush completes: checks CACHE_CTL & CACHE_CTL_ENABLE.
   *
   * Return BUSY when a cache operation is in progress, READY otherwise.
   * Never return both simultaneously.
   */
  if (cache_busy_) {
    return (ctl_ | kCacheCtlBusy) & ~kCacheCtlReady;
  }
  return ctl_ | kCacheCtlReady;
}

void CacheCtlStub::write32(u32 offset, u32 value) {
  if (offset == 0) {
    ctl_ = value;
  }
}

void CacheCtlStub::set_vector_remap_enabled(bool enabled) {
  if (enabled) {
    ctl_ |= kCacheCtlVectRemap;
  } else {
    ctl_ &= ~kCacheCtlVectRemap;
  }
}

void CacheCtlStub::set_vector_base_override(u32 base) {
  vector_base_override_valid_ = true;
  vector_base_override_ = base;
}

void CacheCtlStub::clear_vector_base_override() {
  vector_base_override_valid_ = false;
  vector_base_override_ = 0;
}

bool CacheCtlStub::vector_remap_enabled() const {
  return (ctl_ & kCacheCtlVectRemap) != 0;
}

u32 CacheCtlStub::vector_base() const {
  if (vector_base_override_valid_) {
    return vector_base_override_;
  }
  return vector_remap_enabled() ? kHighVectorBase : kLowVectorBase;
}

void CacheCtlStub::set_busy(bool busy) {
  cache_busy_ = busy;
}

bool CacheCtlStub::is_busy() const {
  return cache_busy_;
}

} // namespace ipodemu
