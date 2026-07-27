#include "ipodemu/boot_config.h"

namespace ipodemu {

BootConfig BootConfig::defaults() {
  BootConfig config;
  config.rom_path.clear();
  config.firmware_path = "assets/firmware/firmware.bin";
  config.disk_path = "assets/storage/disk.img";
  config.fs_root = "assets/emulated_fs";
  config.timer_ticks_per_instruction = 1;
  config.ui_fastlane = false;
  config.boot_entry_dram = true;
  return config;
}

void apply_assets_root_directory(const std::filesystem::path& root, BootConfig* config,
                                 const BootPathOverrides& overrides) {
  if (config == nullptr || root.empty()) {
    return;
  }
  if (!overrides.rom) {
    const std::filesystem::path candidate = root / "rom.bin";
    if (std::filesystem::exists(candidate)) {
      config->rom_path = candidate;
    }
  }
  if (!overrides.firmware) {
    config->firmware_path = root / "firmware.bin";
  }
  if (!overrides.disk) {
    config->disk_path = root / "disk.img";
  }
  if (!overrides.fs_root) {
    config->fs_root = root / "emulated_fs";
  }
}

} // namespace ipodemu
