#pragma once

#include "ipodemu/types.h"

#include <filesystem>

namespace ipodemu {

struct BootConfig {
  std::filesystem::path rom_path;
  std::filesystem::path firmware_path;
  std::filesystem::path disk_path;
  std::filesystem::path fs_root;

  u32 timer_ticks_per_instruction = 1;
  bool ui_fastlane = false;
  bool boot_entry_dram = true;
  bool ipodloader2_video_profile = false;
  bool apple_of_5g_profile = false;
  std::filesystem::path mmio_trace_path;
  u64 mmio_trace_limit = 500000;

  static BootConfig defaults();
};

struct BootPathOverrides {
  bool rom = false;
  bool firmware = false;
  bool disk = false;
  bool fs_root = false;
};

void apply_assets_root_directory(const std::filesystem::path& root, BootConfig* config,
                                 const BootPathOverrides& overrides);

} // namespace ipodemu
