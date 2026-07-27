#pragma once

#include "ipodemu/types.h"

#include <filesystem>
#include <string>
#include <vector>

namespace ipodemu {

struct BootAssets {
  std::vector<u8> rom;
  std::vector<u8> firmware;
  std::filesystem::path disk_path;
};

struct LoadResult {
  bool ok = false;
  std::string message;
  BootAssets assets;
};

LoadResult load_boot_assets(const std::filesystem::path& rom_path,
                            const std::filesystem::path& firmware_path,
                            const std::filesystem::path& disk_path);

} // namespace ipodemu
