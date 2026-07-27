#include "ipodemu/boot_assets.h"

#include <filesystem>
#include <fstream>

namespace ipodemu {
namespace {

bool read_binary_file(const std::filesystem::path& path, std::vector<u8>* out,
                      std::string* error_message) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    if (error_message != nullptr) {
      *error_message = "could not open file: " + path.string();
    }
    return false;
  }

  file.seekg(0, std::ios::end);
  const std::streamoff size = file.tellg();
  if (size < 0) {
    if (error_message != nullptr) {
      *error_message = "could not determine file size: " + path.string();
    }
    return false;
  }

  file.seekg(0, std::ios::beg);
  out->assign(static_cast<std::size_t>(size), 0);

  if (!out->empty()) {
    file.read(reinterpret_cast<char*>(out->data()), size);
    if (!file) {
      if (error_message != nullptr) {
        *error_message = "short read: " + path.string();
      }
      return false;
    }
  }

  return true;
}

} // namespace

LoadResult load_boot_assets(const std::filesystem::path& rom_path,
                            const std::filesystem::path& firmware_path,
                            const std::filesystem::path& disk_path) {
  LoadResult result;

  if (!rom_path.empty()) {
    std::string rom_error;
    if (!read_binary_file(rom_path, &result.assets.rom, &rom_error)) {
      result.message = rom_error;
      return result;
    }
  }

  if (!firmware_path.empty()) {
    std::string firmware_error;
    if (!read_binary_file(firmware_path, &result.assets.firmware, &firmware_error)) {
      result.message = firmware_error;
      return result;
    }
  }

  if (!disk_path.empty()) {
    result.assets.disk_path = disk_path;
  }

  if (result.assets.firmware.empty()) {
    result.message =
        "firmware is required. Provide a user-owned firmware.bin via --firmware.";
    return result;
  }

  result.ok = true;
  return result;
}

} // namespace ipodemu
