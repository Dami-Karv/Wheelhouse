#pragma once

#include "ipodemu/mmio_device.h"
#include "ipodemu/types.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace ipodemu {

class Bus {
public:
  Bus() = default;
  ~Bus() { disable_trace(); }

  /*
   * Register a device for [base, base + size). Entries are searched linearly in
   * registration order, so register more-specific sub-ranges (e.g. LCD inside the
   * Hw700 catch-all) BEFORE the enclosing region.
   */
  void register_device(u32 base, u32 size, MmioDevice& device);

  u64 read(u32 addr, unsigned size);
  void write(u32 addr, unsigned size, u64 value);
  void set_trace_cpu_pc(u32 pc);

  void tick(u32 cpu_instructions);
  const std::vector<MmioRegion>& regions() const { return regions_; }
  bool enable_trace(const std::filesystem::path& trace_path,
                    u64 max_entries,
                    std::string* error_message);
  void disable_trace();

private:
  const MmioRegion* find_entry(u32 addr) const;
  void trace_read(u32 addr, unsigned size, u64 value, const MmioRegion* region);
  void trace_write(u32 addr, unsigned size, u64 value, const MmioRegion* region);
  void trace_line(const char* op, u32 addr, unsigned size, u64 value,
                  const MmioRegion* region);

  std::vector<MmioRegion> regions_;
  std::ofstream trace_stream_;
  bool trace_enabled_ = false;
  u64 trace_max_entries_ = 0;
  u64 trace_entry_count_ = 0;
  u32 trace_cpu_pc_ = 0;
  bool trace_cpu_pc_valid_ = false;
};

} // namespace ipodemu
