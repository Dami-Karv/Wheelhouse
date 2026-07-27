#pragma once

#include "ipodemu/mmio_device.h"
#include "ipodemu/types.h"

namespace ipodemu {

/*
 * PP5020 CACHE_CTL at 0x6000C000 (pp5020.h). Not cycle-accurate: returns READY immediately,
 * and latches the VECT_REMAP bit so ArmCpu can honour the high vector base (0xFFFF0000)
 * when firmware enables it.
 *
 * Supports busy/ready lifecycle driven by SocHighRegsStub cache operations:
 *   - set_busy(true) when CACHE_OPERATION flush/invalidate is initiated
 *   - set_busy(false) when the operation completes after tick countdown
 *   - read32(0) returns BUSY while busy, READY when not busy
 */
class CacheCtlStub : public MmioDevice {
public:
  u32 read32(u32 offset) override;
  void write32(u32 offset, u32 value) override;

  void set_vector_remap_enabled(bool enabled);
  void set_vector_base_override(u32 base);
  void clear_vector_base_override();

  bool vector_remap_enabled() const;
  u32 vector_base() const;

  /* Cache busy/ready lifecycle for commit_dcache() / cache_invalidate_special() */
  void set_busy(bool busy);
  bool is_busy() const;

private:
  u32 ctl_ = 0;
  bool vector_base_override_valid_ = false;
  u32 vector_base_override_ = 0;
  bool cache_busy_ = false;
};

} // namespace ipodemu
