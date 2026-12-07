#include "ipodemu/arm_cpu.h"

#include "ipodemu/address_map.h"
#include "ipodemu/bus.h"
#include "ipodemu/cache_ctl_stub.h"
#include "ipodemu/soc_high_regs_stub.h"

#include <unicorn/arm.h>
#include <unicorn/unicorn.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <sstream>
#include <string>
#include <utility>

namespace ipodemu {
namespace {
constexpr u64 kPageSize = 0x1000;
constexpr u64 kLowWindowShadowBytes = kFirmwareWindowSize;
constexpr bool kEnableMmapWriteMirroringHook = true;
constexpr u32 kMmapLogicalAliasBase = 0x04000000u;
constexpr u32 kMmapLogicalAliasSize = kFirmwareWindowSize;
constexpr u32 kMmapSdramAliasA = 0x12000000u;
constexpr u32 kMmapSdramAliasB = 0x14000000u;
constexpr u32 kMmapSdramAliasSize = kFirmwareWindowSize;
constexpr u32 kModeSupervisor = 0x13;
constexpr u32 kModeIrq = 0x12;
constexpr u32 kModeFiq = 0x11;
constexpr u32 kModeAbort = 0x17;
constexpr u32 kModeUndefined = 0x1B;
constexpr u32 kCpsrI = 0x80;
constexpr u32 kCpsrF = 0x40;
constexpr u32 kDefaultResetCpsr = kModeSupervisor | kCpsrI | kCpsrF;

using uc_open_fn = uc_err (*)(uc_arch, uc_mode, uc_engine**);
using uc_close_fn = uc_err (*)(uc_engine*);
  using uc_mem_map_fn = uc_err (*)(uc_engine*, uint64_t, size_t, uint32_t);
  using uc_mem_map_ptr_fn = uc_err (*)(uc_engine*, uint64_t, size_t, uint32_t, void*);
  using uc_mem_unmap_fn = uc_err (*)(uc_engine*, uint64_t, size_t);
using uc_mem_read_fn = uc_err (*)(uc_engine*, uint64_t, void*, size_t);
using uc_mem_write_fn = uc_err (*)(uc_engine*, uint64_t, const void*, size_t);
using uc_mmio_map_fn = uc_err (*)(uc_engine*, uint64_t, uint64_t,
                                  uc_cb_mmio_read_t, void*, uc_cb_mmio_write_t,
                                  void*);
using uc_hook_add_fn = uc_err (*)(uc_engine*, uc_hook*, int, void*, void*,
                                  uint64_t, uint64_t, ...);
using uc_emu_start_fn =
    uc_err (*)(uc_engine*, uint64_t, uint64_t, uint64_t, size_t);
using uc_emu_stop_fn = uc_err (*)(uc_engine*);
using uc_reg_read_fn = uc_err (*)(uc_engine*, int, void*);
using uc_reg_write_fn = uc_err (*)(uc_engine*, int, const void*);
using uc_strerror_fn = const char* (*)(uc_err);

u32 mode_for_exception(ExceptionType type) {
  switch (type) {
  case ExceptionType::undefined_instruction:
    return kModeUndefined;
  case ExceptionType::prefetch_abort:
  case ExceptionType::data_abort:
    return kModeAbort;
  case ExceptionType::software_interrupt:
  case ExceptionType::reset:
    return kModeSupervisor;
  case ExceptionType::irq:
    return kModeIrq;
  case ExceptionType::fiq:
    return kModeFiq;
  }
  return kModeSupervisor;
}

u32 lr_offset_for_exception(ExceptionType type) {
  switch (type) {
  case ExceptionType::data_abort:
    return 8;
  case ExceptionType::irq:
  case ExceptionType::fiq:
  case ExceptionType::prefetch_abort:
  case ExceptionType::undefined_instruction:
  case ExceptionType::software_interrupt:
  case ExceptionType::reset:
    return 4;
  }
  return 4;
}

std::string describe_physical_address(u64 address) {
  const u32 addr = static_cast<u32>(address);

  auto in_range = [](u32 a, u32 base, u32 size) {
    return a >= base && a < base + size;
  };

  std::string label;
  if (in_range(addr, kRomBase, kRomWindowSize)) {
    label = "ROM / exception vectors window";
  } else if (in_range(addr, kRamBase, kRamSize) ||
             in_range(addr, kSdramAlias04Base, kSdramAlias04Size) ||
             in_range(addr, kSdramAlias08Base, kSdramAlias08Size) ||
             in_range(addr, kSdramAlias0CBase, kSdramAlias0CSize) ||
             in_range(addr, kSdramBankAliasBase, kSdramBankAliasSize) ||
             in_range(addr, kSdramAlias18Base, kSdramAlias18Size) ||
             in_range(addr, kSdramAlias1CBase, kSdramAlias1CSize) ||
             in_range(addr, kSdramPhysBase, kSdramPhysSize)) {
    label = "PP5022 SDRAM / Alias";
  } else if (in_range(addr, kIramBase, kIramSize)) {
    label = "PP5022 IRAM / on-chip SRAM window (emulated)";
  } else if (in_range(addr, kBcmStubBase, kBcmStubSize)) {
    label = "MMIO: BCM2722 LCD bridge (emulated)";
  } else if (in_range(addr, kSocPeriphBandBase, kSocPeriphBandSize)) {
    label = "MMIO: SoC peripheral band stub (RAZ/WI)";
  } else if (in_range(addr, kPp502xLoBase, kPp502xLoSize)) {
    label = "MMIO: PP502x early SoC registers (emulated stub)";
  } else if (in_range(addr, kIrqBase, kIrqSize)) {
    label = "MMIO: IRQ controller (emulated)";
  } else if (in_range(addr, kTimerBase, kTimerSize)) {
    label = "MMIO: timer block (emulated)";
  } else if (in_range(addr, kPp502xDevBase, kPp502xDevSize)) {
    label = "MMIO: PP502x device/COP block (emulated stub)";
  } else if (in_range(addr, kPp502xGapBase, kPp502xGapSize)) {
    label = "MMIO: PP502x gap A (clock/DMA bring-up stub)";
  } else if (in_range(addr, kPp502xCacheCtlBase, kPp502xCacheCtlSize)) {
    label = "MMIO: CACHE_CTL @ 0x6000C000 (stub)";
  } else if (in_range(addr, kPp502xSocGpioBase, kPp502xSocGpioSize)) {
    label = "MMIO: PP SoC GPIO @ 0x6000D000 (RAZ/WI stub)";
  } else if (in_range(addr, kPp502xGap2Base, kPp502xGap2Size)) {
    label = "MMIO: PP502x gap B / vectors-remap region (stub)";
  } else if (in_range(addr, kHw700Base, kHw700Size)) {
    if (in_range(addr, kGpioBase, kGpioSize)) {
      label = "MMIO: GPIO / click wheel stub (emulated)";
    } else {
      label = "MMIO: 0x70000000 misc (USB/ADC/MMC catch-all stub)";
    }
  } else if (in_range(addr, kPeriph71StubBase, kPeriph71StubSize)) {
    label = "MMIO: 0x71000000 band (RAZ/WI stub)";
  } else if (in_range(addr, kMmioBridge720Base, kMmioBridge720Size)) {
    label = "MMIO: 0x72000000 bridge (RAZ/WI stub)";
  } else if (in_range(addr, kMmioBridgeC0Base, kMmioBridgeC0Size)) {
    label = "MMIO: 0xC0000000 bridge toward IDE (RAZ/WI stub)";
  } else if (in_range(addr, kMmioBridgeCFBase, kMmioBridgeCFSize)) {
    label = "MMIO: 0xCF000000 bridge/peripheral band (stub)";
  } else if (in_range(addr, kIdeBase, kIdeSize)) {
    label = "MMIO: IDE / ATA stub (emulated)";
  } else if (in_range(addr, kSocHighRegsBase, kSocHighRegsSize)) {
    label = "MMIO: PP502x high / cache-control band (stub)";
  } else if (addr >= 0x60000000u && addr < 0x61000000u) {
    label =
        "PP502x peripheral band (not mapped in this build) - likely SoC MMIO";
  } else if (addr >= 0x30000000u && addr < 0x31000000u) {
    label = "Video/LCD bus region (BCM2722 bridge window)";
  } else if (addr >= (kSocPeriphBandBase + kSocPeriphBandSize) &&
             addr < 0x60000000u) {
    label =
        "SoC peripheral / bridge gap (not mapped) - extend kSocPeriphBand if hit";
  } else if (addr >= 0x73000000u && addr < 0xC0000000u) {
    label = "0x73........-0xBFFFFFFF peripheral space (not mapped in this build)";
  } else if (addr >= 0x0C000000u && addr < 0x40000000u) {
    label = "unmapped - check PP502x/Rockbox map (possible missing RAM alias)";
  } else {
    label = "unmapped in this emulator build";
  }

  char hex[24];
  std::snprintf(hex, sizeof(hex), "0x%08X", addr);
  return std::string(hex) + " :: " + label;
}

std::string format_bytes_hex(const u8* data, std::size_t size) {
  if (data == nullptr || size == 0) {
    return "<none>";
  }
  std::ostringstream out;
  for (std::size_t i = 0; i < size; ++i) {
    if (i != 0) {
      out << ' ';
    }
    char hex[4];
    std::snprintf(hex, sizeof(hex), "%02X", static_cast<unsigned>(data[i]));
    out << hex;
  }
  return out.str();
}

} // namespace

struct ArmCpu::UnicornApi {
  HMODULE module = nullptr;

  uc_open_fn uc_open = nullptr;
  uc_close_fn uc_close = nullptr;
  uc_mem_map_fn uc_mem_map = nullptr;
  uc_mem_map_ptr_fn uc_mem_map_ptr = nullptr;
  uc_mem_unmap_fn uc_mem_unmap = nullptr;
  uc_mem_read_fn uc_mem_read = nullptr;
  uc_mem_write_fn uc_mem_write = nullptr;
  uc_mmio_map_fn uc_mmio_map = nullptr;
  uc_hook_add_fn uc_hook_add = nullptr;
  uc_emu_start_fn uc_emu_start = nullptr;
  uc_emu_stop_fn uc_emu_stop = nullptr;
  uc_reg_read_fn uc_reg_read = nullptr;
  uc_reg_write_fn uc_reg_write = nullptr;
  uc_strerror_fn uc_strerror = nullptr;

  template <typename FnType>
  bool load_symbol(const char* name, FnType* out, std::string* error_message) {
    FARPROC raw = GetProcAddress(module, name);
    if (raw == nullptr) {
      if (error_message != nullptr) {
        *error_message = std::string("missing unicorn symbol: ") + name;
      }
      return false;
    }

    *out = reinterpret_cast<FnType>(raw);
    return true;
  }

  bool load(std::string* error_message) {
    module = LoadLibraryA("unicorn.dll");
    if (module == nullptr) {
      if (error_message != nullptr) {
        *error_message =
            "failed to load unicorn.dll. Build output must contain unicorn.dll.";
      }
      return false;
    }

    return load_symbol("uc_open", &uc_open, error_message) &&
           load_symbol("uc_close", &uc_close, error_message) &&
           load_symbol("uc_mem_map", &uc_mem_map, error_message) &&
           load_symbol("uc_mem_map_ptr", &uc_mem_map_ptr, error_message) &&
           load_symbol("uc_mem_unmap", &uc_mem_unmap, error_message) &&
           load_symbol("uc_mem_read", &uc_mem_read, error_message) &&
           load_symbol("uc_mem_write", &uc_mem_write, error_message) &&
           load_symbol("uc_mmio_map", &uc_mmio_map, error_message) &&
           load_symbol("uc_hook_add", &uc_hook_add, error_message) &&
           load_symbol("uc_emu_start", &uc_emu_start, error_message) &&
           load_symbol("uc_emu_stop", &uc_emu_stop, error_message) &&
           load_symbol("uc_reg_read", &uc_reg_read, error_message) &&
           load_symbol("uc_reg_write", &uc_reg_write, error_message) &&
           load_symbol("uc_strerror", &uc_strerror, error_message);
  }

  const char* error_text(uc_err err) const {
    if (uc_strerror == nullptr) {
      return "unknown unicorn error";
    }
    return uc_strerror(err);
  }

  ~UnicornApi() = default;
};

ArmCpu::ArmCpu() = default;

ArmCpu::~ArmCpu() {
  if (uc_ != nullptr && api_ != nullptr) {
    api_->uc_close(uc_);
    uc_ = nullptr;
  }
}

u64 ArmCpu::page_align_up(u64 size) {
  if (size == 0) {
    return kPageSize;
  }
  return (size + (kPageSize - 1)) & ~(kPageSize - 1);
}

bool ArmCpu::map_ram(std::string* error_message) {
  /*
   * PP5022 exposes SDRAM through several physical/cache aliases.  Unicorn's
   * normal uc_mem_map creates distinct stores, which makes Rockbox's MMAP
   * trampoline observe stale code and data.  Map every alias onto one host
   * backing buffer instead.
   */
  sdram_backing_.assign(static_cast<std::size_t>(kRamSize), 0u);
  const auto map_shared_sdram = [&](u32 base, u32 size, const char* name) -> bool {
    const uc_err err = api_->uc_mem_map_ptr(uc_, base, size,
                                            UC_PROT_READ | UC_PROT_WRITE | UC_PROT_EXEC,
                                            sdram_backing_.data());
    if (err != UC_ERR_OK && error_message != nullptr) {
      *error_message = std::string("failed to map shared SDRAM ") + name + ": " +
                       api_->error_text(err);
    }
    return err == UC_ERR_OK;
  };

  if (!map_shared_sdram(kRamBase, kRamSize, "at 0x10000000")) {
    return false;
  }

  // Banked SDRAM, physical cache-maintenance, and logical MMAP aliases.
  const u32 sdram_aliases[] = {
      kSdramAlias04Base, kSdramAlias08Base, kSdramAlias0CBase,
      kSdramBankAliasBase, kSdramAlias18Base, kSdramAlias1CBase,
      kSdramPhysBase
  };
  for (u32 alias_base : sdram_aliases) {
    if (!map_shared_sdram(alias_base, kRamSize, "SDRAM alias")) {
      return false;
    }
  }

  return true;
}

bool ArmCpu::map_iram(std::string* error_message) {
  constexpr u64 kIramLowGuardSize = 0x20000; // 128 KiB below 0x40000000
  // Some early Apple firmware paths touch memory below 0x40000000 while
  // setting up low-level stacks/scratch. Provide a writable guard band there.
  const uc_err low_guard_map_err =
      api_->uc_mem_map(uc_, kIramBase - kIramLowGuardSize, kIramLowGuardSize,
                       UC_PROT_READ | UC_PROT_WRITE);
  if (low_guard_map_err != UC_ERR_OK) {
    if (error_message != nullptr) {
      *error_message = std::string("failed to map IRAM low guard: ") +
                       api_->error_text(low_guard_map_err);
    }
    return false;
  }

  // IRAM must be executable: Rockbox copies its decompressor stub here and jumps to it.
  const uc_err map_err =
      api_->uc_mem_map(uc_, kIramBase, kIramSize,
                       UC_PROT_READ | UC_PROT_WRITE | UC_PROT_EXEC);
  if (map_err != UC_ERR_OK) {
    if (error_message != nullptr) {
      *error_message = std::string("failed to map IRAM window: ") +
                       api_->error_text(map_err);
    }
    return false;
  }

  return true;
}

bool ArmCpu::map_rom_and_firmware(const BootAssets& assets,
                                  std::string* error_message) {
  firmware_mapped_size_ = 0;

  // Map the full low window as RWX. Rockbox decompresses itself to 0x00000000
  // (cached SDRAM alias) after the bootloader copies it from 0x10000000, so
  // this entire region must be writable and executable.
  const uc_err map_err =
      api_->uc_mem_map(uc_, kRomBase, page_align_up(kFirmwareWindowSize),
                       UC_PROT_READ | UC_PROT_WRITE | UC_PROT_EXEC);
  if (map_err != UC_ERR_OK) {
    if (error_message != nullptr) {
      *error_message = std::string("failed to map low window: ") +
                       api_->error_text(map_err);
    }
    return false;
  }

  if (!assets.rom.empty()) {
    const u64 rom_size = std::min<u64>(assets.rom.size(), kRomWindowSize);
    if (assets.rom.size() > kRomWindowSize) {
      std::fprintf(stderr,
                   "[ipodemu] warning: ROM image (%llu bytes) exceeds ROM window "
                   "(%llu bytes) and will be truncated\n",
                   static_cast<unsigned long long>(assets.rom.size()),
                   static_cast<unsigned long long>(kRomWindowSize));
    }
    const uc_err rom_write_err =
        api_->uc_mem_write(uc_, kRomBase, assets.rom.data(), rom_size);
    if (rom_write_err != UC_ERR_OK) {
      if (error_message != nullptr) {
        *error_message = std::string("failed to write ROM bytes: ") +
                         api_->error_text(rom_write_err);
      }
      return false;
    }
  } else {
    std::array<u32, 8> vectors = {};
    for (u32 i = 0; i < vectors.size(); ++i) {
      vectors[i] = 0xEA000000u; // b +0 (self-loop placeholder)
    }
    const uc_err write_err =
        api_->uc_mem_write(uc_, kRomBase, vectors.data(), sizeof(vectors));
    if (write_err != UC_ERR_OK) {
      if (error_message != nullptr) {
        *error_message = std::string("failed to write low window vectors: ") +
                         api_->error_text(write_err);
      }
      return false;
    }
  }

  const u64 fw_size = std::min<u64>(assets.firmware.size(), kFirmwareWindowSize);
  if (assets.firmware.size() > kFirmwareWindowSize) {
    std::fprintf(stderr,
                 "[ipodemu] warning: firmware image (%llu bytes) exceeds window "
                 "(%llu bytes) and will be truncated\n",
                 static_cast<unsigned long long>(assets.firmware.size()),
                 static_cast<unsigned long long>(kFirmwareWindowSize));
  }
  // Always map the full firmware window so Rockbox startup code can access the
  // entire 32 MB DRAM region (0x10000000–0x11FFFFFF) without a data abort.
  // kFirmwareWindowSize is 32 MB; the image itself is smaller but the rest is
  // zeroed writable RAM that Rockbox uses as its heap / BSS.
  const u64 fw_map_size = page_align_up(kFirmwareWindowSize);
  firmware_mapped_size_ = page_align_up(fw_size);  // snapshot only saves actual firmware

  const bool fw_is_backed_by_ram =
      (kFirmwareBase == kRamBase) && (fw_map_size <= kRamSize);
  if (!fw_is_backed_by_ram) {
    const uc_err fw_map_err =
        api_->uc_mem_map(uc_, kFirmwareBase, fw_map_size,
                         UC_PROT_READ | UC_PROT_WRITE | UC_PROT_EXEC);
    if (fw_map_err != UC_ERR_OK) {
      if (error_message != nullptr) {
        *error_message = std::string("failed to map firmware region: ") +
                         api_->error_text(fw_map_err);
      }
      return false;
    }
  }

  const uc_err fw_write_err =
      api_->uc_mem_write(uc_, kFirmwareBase, assets.firmware.data(), fw_size);
  if (fw_write_err != UC_ERR_OK) {
    if (error_message != nullptr) {
      *error_message = std::string("failed to write firmware bytes: ") +
                       api_->error_text(fw_write_err);
    }
    return false;
  }


  return true;
}

bool ArmCpu::capture_low_window_boot_image(std::string* error_message) {
  low_window_boot_image_.assign(static_cast<std::size_t>(kLowWindowShadowBytes), 0u);
  const uc_err read_err = api_->uc_mem_read(uc_, kRomBase, low_window_boot_image_.data(),
                                            static_cast<size_t>(kLowWindowShadowBytes));
  if (read_err != UC_ERR_OK) {
    if (error_message != nullptr) {
      *error_message = std::string("failed to snapshot low window image: ") +
                       api_->error_text(read_err);
    }
    return false;
  }
  low_window_shadow_active_ = false;
  low_window_shadow_source_base_ = 0;
  last_mmap_shadow_generation_ = 0;
  return true;
}

bool ArmCpu::apply_low_window_shadow(u32 source_base, std::string* error_message) {
  (void)source_base;
  if (low_window_shadow_active_) {
    return true;
  }

  /*
   * MMAP does not copy SDRAM into address zero.  It changes the translation so
   * the low window and every SDRAM cache alias reference the same physical
   * bytes.  Replacing the boot window with another host-backed Unicorn map is
   * therefore essential: copying only captures one instant and breaks code
   * which modifies data while it executes the remap trampoline.
   */
  const u64 window_size = page_align_up(kFirmwareWindowSize);
  const uc_err unmap_err = api_->uc_mem_unmap(uc_, kRomBase, window_size);
  if (unmap_err != UC_ERR_OK) {
    if (error_message != nullptr) {
      *error_message = std::string("failed to unmap boot low window for MMAP: ") +
                       api_->error_text(unmap_err);
    }
    return false;
  }
  const uc_err map_err = api_->uc_mem_map_ptr(
      uc_, kRomBase, window_size, UC_PROT_READ | UC_PROT_WRITE | UC_PROT_EXEC,
      sdram_backing_.data());
  if (map_err != UC_ERR_OK) {
    if (error_message != nullptr) {
      *error_message = std::string("failed to map shared SDRAM at low MMAP window: ") +
                       api_->error_text(map_err);
    }
    return false;
  }

  low_window_shadow_active_ = true;
  low_window_shadow_source_base_ = kRamBase;
  return true;
}

void ArmCpu::mirror_write_to_active_aliases(u32 address, unsigned size, u64 value) {
  // All SDRAM aliases are host-backed views of sdram_backing_; Unicorn writes
  // are consequently coherent without an emulated copy/mirror operation.
  (void)address;
  (void)size;
  (void)value;
}

bool ArmCpu::restore_low_window_boot_image(std::string* error_message) {
  if (low_window_boot_image_.empty()) {
    return true;
  }
  if (low_window_shadow_active_) {
    const u64 window_size = page_align_up(kFirmwareWindowSize);
    const uc_err unmap_err = api_->uc_mem_unmap(uc_, kRomBase, window_size);
    if (unmap_err != UC_ERR_OK) {
      if (error_message != nullptr) {
        *error_message = std::string("failed to unmap shared low MMAP window: ") +
                         api_->error_text(unmap_err);
      }
      return false;
    }
    const uc_err map_err = api_->uc_mem_map(uc_, kRomBase, window_size,
                                            UC_PROT_READ | UC_PROT_WRITE | UC_PROT_EXEC);
    if (map_err != UC_ERR_OK) {
      if (error_message != nullptr) {
        *error_message = std::string("failed to restore independent low boot window: ") +
                         api_->error_text(map_err);
      }
      return false;
    }
  }
  const uc_err write_err =
      api_->uc_mem_write(uc_, kRomBase, low_window_boot_image_.data(),
                         static_cast<size_t>(low_window_boot_image_.size()));
  if (write_err != UC_ERR_OK) {
    if (error_message != nullptr) {
      *error_message = std::string("failed to restore low-window boot image: ") +
                       api_->error_text(write_err);
    }
    return false;
  }
  low_window_shadow_active_ = false;
  low_window_shadow_source_base_ = 0;
  return true;
}

bool ArmCpu::write_memory(u32 address, const void* data, std::size_t size,
                          std::string* error_message) {
  if (data == nullptr && size != 0) {
    if (error_message != nullptr) {
      *error_message = "memory write source is null";
    }
    return false;
  }
  if (uc_ == nullptr || api_ == nullptr) {
    if (error_message != nullptr) {
      *error_message = "CPU is not initialized";
    }
    return false;
  }
  const uc_err err = api_->uc_mem_write(uc_, address, data, size);
  if (err != UC_ERR_OK) {
    if (error_message != nullptr) {
      *error_message = std::string("failed writing guest memory: ") +
                       api_->error_text(err);
    }
    return false;
  }
  return true;
}

bool ArmCpu::sync_mmap_shadow(const SocHighRegsStub& soc_high, std::string* error_message) {
  const SocHighRegsStub::RemapShadow shadow = soc_high.remap_shadow();
  if (shadow.generation == last_mmap_shadow_generation_) {
    return true;
  }
  last_mmap_shadow_generation_ = shadow.generation;

  if (!shadow.valid) {
    if (low_window_shadow_active_) {
      return restore_low_window_boot_image(error_message);
    }
    return true;
  }

  if (low_window_shadow_active_ && low_window_shadow_source_base_ == shadow.source_base) {
    return true;
  }
  return apply_low_window_shadow(shadow.source_base, error_message);
}

uint64_t ArmCpu::mmio_read_cb(uc_engine* uc, uint64_t offset, unsigned size,
                              void* user_data) {
  const auto* binding = static_cast<MmioBinding*>(user_data);
  if (binding == nullptr || binding->bus == nullptr) {
    return 0;
  }
  if (binding->cpu != nullptr && binding->cpu->api_ != nullptr) {
    u32 pc = 0;
    if (binding->cpu->api_->uc_reg_read(uc, UC_ARM_REG_PC, &pc) == UC_ERR_OK) {
      binding->bus->set_trace_cpu_pc(pc);
    }
  }
  return binding->bus->read(binding->base + static_cast<u32>(offset), size);
}

void ArmCpu::mmio_write_cb(uc_engine* uc, uint64_t offset, unsigned size,
                           uint64_t value, void* user_data) {
  auto* binding = static_cast<MmioBinding*>(user_data);
  if (binding == nullptr || binding->bus == nullptr) {
    return;
  }
  if (binding->cpu != nullptr && binding->cpu->api_ != nullptr) {
    u32 pc = 0;
    if (binding->cpu->api_->uc_reg_read(uc, UC_ARM_REG_PC, &pc) == UC_ERR_OK) {
      binding->bus->set_trace_cpu_pc(pc);
    }
  }
  binding->bus->write(binding->base + static_cast<u32>(offset), size, value);
}

bool ArmCpu::invalid_mem_cb(uc_engine* uc, int type, uint64_t address, int size,
                            int64_t value, void* user_data) {
  (void)size;
  (void)value;

  auto* self = static_cast<ArmCpu*>(user_data);

  const bool is_fetch = (type == UC_MEM_FETCH_UNMAPPED || type == UC_MEM_FETCH_PROT);
  const bool fetch_in_boot_sram_gap =
      is_fetch && address >= 0x40000000ull && address < 0x41000000ull;
  if (fetch_in_boot_sram_gap && self->api_ != nullptr) {
    const u64 page = address & ~(kPageSize - 1ull);
    const uc_err map_err = self->api_->uc_mem_map(
        uc, page, static_cast<size_t>(kPageSize),
        UC_PROT_READ | UC_PROT_WRITE | UC_PROT_EXEC);
    if (map_err == UC_ERR_OK) {
      /*
       * Many early boot trampolines branch into 0x400xxxxx expecting code that
       * mirrors DRAM contents. Populate the freshly mapped page from firmware
       * window bytes when possible instead of leaving it zero-filled.
       */
      const u64 alias_off = page - 0x40000000ull;
      if (alias_off < kFirmwareWindowSize) {
        std::array<u8, static_cast<std::size_t>(kPageSize)> shadow = {};
        const u64 src = static_cast<u64>(kFirmwareBase) + alias_off;
        if (self->api_->uc_mem_read(uc, src, shadow.data(), shadow.size()) == UC_ERR_OK) {
          (void)self->api_->uc_mem_write(uc, page, shadow.data(), shadow.size());
        }
      }
      return true;
    }
  }

  const bool fastlane_data_hole =
      (address >= 0x73000000ull && address < 0xC0000000ull) ||
      (address >= 0x0C000000ull && address < 0x40000000ull) ||
      (address >= (kIramBase + kIramSize) && address < 0x60000000ull) ||
      (address >= 0xC0000000ull);
  if (self->ui_fastlane_ && !is_fetch && self->api_ != nullptr &&
      fastlane_data_hole) {
    const u64 page = address & ~(kPageSize - 1ull);
    const uc_err map_err = self->api_->uc_mem_map(
        uc, page, static_cast<size_t>(kPageSize), UC_PROT_READ | UC_PROT_WRITE);
    if (map_err == UC_ERR_OK) {
      return true;
    }
  }

  self->pending_trap_ = true;

  if (is_fetch) {
    self->pending_trap_type_ = ExceptionType::prefetch_abort;
    self->pending_trap_message_ = "prefetch abort at ";
  } else {
    self->pending_trap_type_ = ExceptionType::data_abort;
    self->pending_trap_message_ = "data abort accessing ";
  }

  self->pending_trap_message_ += describe_physical_address(address);
  if (self->api_ != nullptr) {
    u32 pc = 0;
    if (self->api_->uc_reg_read(uc, UC_ARM_REG_PC, &pc) == UC_ERR_OK) {
      std::ostringstream pc_text;
      pc_text << " at pc=0x" << std::hex << std::uppercase << pc;
      self->pending_trap_message_ += pc_text.str();
    }
    if (!is_fetch) {
      u32 r0 = 0;
      u32 r1 = 0;
      if (self->api_->uc_reg_read(uc, UC_ARM_REG_R0, &r0) == UC_ERR_OK &&
          self->api_->uc_reg_read(uc, UC_ARM_REG_R1, &r1) == UC_ERR_OK) {
        std::ostringstream registers;
        registers << " (r0=0x" << std::hex << std::uppercase << r0
                  << ", r1=0x" << r1 << ')';
        self->pending_trap_message_ += registers.str();
      }
    }
  }

  return false;
}

void ArmCpu::mem_write_hook_cb(uc_engine* uc, int type, uint64_t address, int size,
                               int64_t value, void* user_data) {
  (void)uc;
  (void)type;
  auto* self = static_cast<ArmCpu*>(user_data);
  if (self == nullptr || size <= 0) {
    return;
  }
  self->mirror_write_to_active_aliases(static_cast<u32>(address),
                                       static_cast<unsigned>(size),
                                       static_cast<u64>(value));
}

bool ArmCpu::is_cp15_instruction(u32 insn) {
  // MCR/MRC to any coprocessor: bits[27:24]=1110, bit[4]=1
  if ((insn & 0x0F000010u) == 0x0E000010u) {
    return true;
  }
  // CDP to any coprocessor: bits[27:24]=1110, bit[4]=0
  if ((insn & 0x0F000010u) == 0x0E000000u) {
    return true;
  }
  // LDC/STC coprocessor data transfer: bits[27:25]=110
  if ((insn & 0x0E000000u) == 0x0C000000u) {
    return true;
  }
  return false;
}

/*
 * CP15 flat-map shim: instead of blindly skipping all coprocessor instructions,
 * we parse the MCR/MRC encoding and maintain shadow registers.  The firmware
 * thinks the MMU/caches are configured, but all memory accesses stay flat.
 *
 * ARM MCR/MRC encoding:  cond 1110 opc1 CRn Rd cpnum opc2 1 CRm
 *   bit 20 = 0 for MCR (write to CP), 1 for MRC (read from CP)
 *   cpnum  = bits[11:8], Rd = bits[15:12]
 *   CRn    = bits[19:16], CRm = bits[3:0]
 *   opc1   = bits[23:21], opc2 = bits[7:5]
 */
bool ArmCpu::handle_cp15_instruction(uc_engine* uc, u32 pc, u32 insn) {
  const u32 cpnum = (insn >> 8) & 0xFu;
  if (cpnum != 15u) {
    // Not CP15 — skip it as a no-op (other coprocessors not implemented).
    const u32 next_pc = pc + 4u;
    api_->uc_reg_write(uc, UC_ARM_REG_PC, &next_pc);
    return true;
  }

  const bool is_mrc = ((insn >> 20) & 1u) != 0;  // 1=MRC (read), 0=MCR (write)
  const u32 crn  = (insn >> 16) & 0xFu;
  const u32 rd   = (insn >> 12) & 0xFu;
  const u32 crm  = insn & 0xFu;
  const u32 opc1 = (insn >> 21) & 0x7u;
  const u32 opc2 = (insn >> 5) & 0x7u;
  (void)opc1;  // parsed for completeness; not used in dispatch currently

  if (is_mrc) {
    // MRC: read CP15 register → ARM register Rd
    u32 value = 0;
    if (crn == 0 && crm == 0 && opc2 == 0) {
      value = cp15_.id;             // Main ID Register
    } else if (crn == 0 && crm == 0 && opc2 == 1) {
      value = cp15_.cache_type;     // Cache Type Register
    } else if (crn == 1 && crm == 0 && opc2 == 0) {
      value = cp15_.control;        // Control Register
    } else if (crn == 2 && opc2 == 0) {
      value = cp15_.ttbr0;          // TTBR0
    } else if (crn == 2 && opc2 == 1) {
      value = cp15_.ttbr1;          // TTBR1
    } else if (crn == 2 && opc2 == 2) {
      value = cp15_.ttbcr;          // TTBCR
    } else if (crn == 3) {
      value = cp15_.dacr;           // Domain Access Control
    } else if (crn == 5 && opc2 == 0) {
      value = cp15_.dfsr;           // Data Fault Status
    } else if (crn == 5 && opc2 == 1) {
      value = cp15_.ifsr;           // Instruction Fault Status
    } else if (crn == 6 && opc2 == 0) {
      value = cp15_.dfar;           // Data Fault Address
    } else if (crn == 6 && opc2 == 2) {
      value = cp15_.ifar;           // Instruction Fault Address
    } else if (crn == 13 && opc2 == 0) {
      value = cp15_.fcseidr;        // FCSE PID
    } else if (crn == 13 && opc2 == 1) {
      value = cp15_.contextidr;     // Context ID
    } else if (crn == 13 && opc2 == 2) {
      value = cp15_.tpidrurw;
    } else if (crn == 13 && opc2 == 3) {
      value = cp15_.tpidruro;
    } else if (crn == 13 && opc2 == 4) {
      value = cp15_.tpidrprw;
    }
    // Write value to destination register (unless Rd==15 / PC)
    if (rd < 15u) {
      const int uc_reg = UC_ARM_REG_R0 + static_cast<int>(rd);
      api_->uc_reg_write(uc, uc_reg, &value);
    }
  } else {
    // MCR: write ARM register Rd → CP15 register
    u32 value = 0;
    if (rd < 15u) {
      const int uc_reg = UC_ARM_REG_R0 + static_cast<int>(rd);
      api_->uc_reg_read(uc, uc_reg, &value);
    }
    if (crn == 1 && crm == 0 && opc2 == 0) {
      cp15_.control = value;        // Control (MMU enable etc.) — store only
    } else if (crn == 2 && opc2 == 0) {
      cp15_.ttbr0 = value;
    } else if (crn == 2 && opc2 == 1) {
      cp15_.ttbr1 = value;
    } else if (crn == 2 && opc2 == 2) {
      cp15_.ttbcr = value;
    } else if (crn == 3) {
      cp15_.dacr = value;
    } else if (crn == 5 && opc2 == 0) {
      cp15_.dfsr = value;
    } else if (crn == 5 && opc2 == 1) {
      cp15_.ifsr = value;
    } else if (crn == 6 && opc2 == 0) {
      cp15_.dfar = value;
    } else if (crn == 6 && opc2 == 2) {
      cp15_.ifar = value;
    } else if (crn == 13 && opc2 == 0) {
      cp15_.fcseidr = value;
    } else if (crn == 13 && opc2 == 1) {
      cp15_.contextidr = value;
    } else if (crn == 13 && opc2 == 2) {
      cp15_.tpidrurw = value;
    } else if (crn == 13 && opc2 == 3) {
      cp15_.tpidruro = value;
    } else if (crn == 13 && opc2 == 4) {
      cp15_.tpidrprw = value;
    }
    // C7 (cache ops), C8 (TLB ops), C9 (lockdown), C15 (test) — pure no-ops
  }

  const u32 next_pc = pc + 4u;
  api_->uc_reg_write(uc, UC_ARM_REG_PC, &next_pc);
  return true;
}

bool ArmCpu::invalid_insn_cb(uc_engine* uc, void* user_data) {
  auto* self = static_cast<ArmCpu*>(user_data);
  if (self == nullptr || self->api_ == nullptr) {
    return false;
  }

  // Handle CP15 coprocessor instructions with shadow register model.
  {
    u32 pc = 0;
    u32 insn = 0;
    if (self->api_->uc_reg_read(uc, UC_ARM_REG_PC, &pc) == UC_ERR_OK &&
        self->api_->uc_mem_read(uc, pc, &insn, sizeof(insn)) == UC_ERR_OK &&
        is_cp15_instruction(insn)) {
      ++self->fastlane_invalid_insn_skips_;
      return self->handle_cp15_instruction(uc, pc, insn);
    }
  }

  if (self->ui_fastlane_) {
    constexpr u32 kMaxFastlaneInsnSkips = 65536u;
    if (self->fastlane_invalid_insn_skips_ < kMaxFastlaneInsnSkips) {
      u32 pc = 0;
      if (self->api_->uc_reg_read(uc, UC_ARM_REG_PC, &pc) == UC_ERR_OK) {
        const u32 next_pc = pc + 4u;
        self->api_->uc_reg_write(uc, UC_ARM_REG_PC, &next_pc);
        ++self->fastlane_invalid_insn_skips_;
        return true;
      }
    }
  }

  self->pending_trap_ = true;
  self->pending_trap_type_ = ExceptionType::undefined_instruction;
  self->pending_trap_message_ = "undefined instruction";
  return false;
}

bool ArmCpu::maybe_accelerate_fastlane_boot_loop(uc_engine* uc, u32 pc) {
  if (!ui_fastlane_ || api_ == nullptr) {
    return false;
  }

  auto pc_matches_offset = [pc](u32 off) {
    return pc == off || pc == (kFirmwareBase + off) ||
           pc == (kMmapLogicalAliasBase + off) ||
           pc == (kMmapSdramAliasA + off) || pc == (kMmapSdramAliasB + off);
  };
  auto pc_matches_range = [pc](u32 begin_off, u32 end_off) {
    auto in_window = [&](u32 base) {
      return pc >= (base + begin_off) && pc <= (base + end_off);
    };
    return (pc >= begin_off && pc <= end_off) || in_window(kFirmwareBase) ||
           in_window(kMmapLogicalAliasBase) || in_window(kMmapSdramAliasA) ||
           in_window(kMmapSdramAliasB);
  };

  constexpr u32 kOptionalInitCallOff = 0x000002CCu;
  constexpr u32 kBadVirtualCallOff = 0x0019D6CCu;
  constexpr u32 kBadVtableCallOff = 0x0015306Cu;
  constexpr u32 kBadCallThunkOff = 0x001661D0u;
  constexpr u32 kBadCallThunkR2Off = 0x000AA3F0u;
  constexpr u32 kBytePumpLoopOff = 0x001AC7F8u;
  constexpr u32 kWaitListLoopStartOff = 0x0010448Cu;
  constexpr u32 kWaitListLoopLoadNextOff = 0x0010449Cu;
  constexpr u32 kWaitListLoopBranchOff = 0x001044A8u;
  constexpr u32 kSemihostSvcWord = 0xEF123456u;
  constexpr u32 kWaitListSpinThreshold = 4096u;
  constexpr u32 kBytePumpHitThreshold = 256u;
  constexpr u32 kHotLoopSamePcThreshold = 4096u;
  auto is_valid_indirect_target = [](u32 target) {
    return (target >= 0x1000u && target < kFirmwareWindowSize) ||
           (target >= kFirmwareBase &&
            target < (kFirmwareBase + kFirmwareWindowSize)) ||
           (target >= kMmapLogicalAliasBase &&
            target < (kMmapLogicalAliasBase + kFirmwareWindowSize)) ||
           (target >= kMmapSdramAliasA &&
            target < (kMmapSdramAliasA + kFirmwareWindowSize)) ||
           (target >= kMmapSdramAliasB &&
            target < (kMmapSdramAliasB + kFirmwareWindowSize)) ||
           (target >= kIramBase && target < (kIramBase + kIramSize));
  };

  if (pc_matches_offset(kBytePumpLoopOff)) {
    ++fastlane_bytepump_hits_;
    if (fastlane_bytepump_hits_ > kBytePumpHitThreshold) {
      u32 r0 = 0u;
      u32 r3 = 0u; // force loop bound low so next cmp exits quickly
      api_->uc_reg_write(uc, UC_ARM_REG_R0, &r0);
      api_->uc_reg_write(uc, UC_ARM_REG_R3, &r3);
      fastlane_bytepump_hits_ = 0;
    }
  }

  if (pc == fastlane_last_pc_) {
    ++fastlane_same_pc_hits_;
  } else {
    fastlane_last_pc_ = pc;
    fastlane_same_pc_hits_ = 0;
  }

  if (pc_matches_offset(kBytePumpLoopOff) &&
      fastlane_same_pc_hits_ > kHotLoopSamePcThreshold) {
    u32 r0 = 0u;
    const u32 next_pc = pc + 0x0Cu; // jump to bx lr at +0x0C
    api_->uc_reg_write(uc, UC_ARM_REG_R0, &r0);
    api_->uc_reg_write(uc, UC_ARM_REG_PC, &next_pc);
    fastlane_same_pc_hits_ = 0;
    return true;
  }

  if (pc_matches_range(kWaitListLoopStartOff, kWaitListLoopBranchOff)) {
    ++fastlane_waitlist_spin_hits_;
    if (fastlane_waitlist_spin_hits_ > kWaitListSpinThreshold &&
        pc_matches_offset(kWaitListLoopLoadNextOff)) {
      u32 r2 = 0u;
      const u32 zero = 0u;
      if (api_->uc_reg_read(uc, UC_ARM_REG_R2, &r2) == UC_ERR_OK) {
        (void)api_->uc_mem_write(uc, r2 + 4u, &zero, sizeof(zero));
      }
      fastlane_waitlist_spin_hits_ = 0;
    }
  } else {
    fastlane_waitlist_spin_hits_ = 0;
  }

  {
    u32 insn = 0;
    if (api_->uc_mem_read(uc, pc, &insn, sizeof(insn)) == UC_ERR_OK &&
        insn == kSemihostSvcWord) {
      u32 ret = 0u;
      u32 next_pc = pc + 4u;
      api_->uc_reg_write(uc, UC_ARM_REG_R0, &ret);
      api_->uc_reg_write(uc, UC_ARM_REG_PC, &next_pc);
      return true;
    }
  }

  if (pc_matches_offset(kOptionalInitCallOff)) {
    u32 next_pc = pc + 4u;
    api_->uc_reg_write(uc, UC_ARM_REG_PC, &next_pc);
    return true;
  }

  if (pc_matches_offset(kBadVirtualCallOff)) {
    u32 r0 = 0u;
    u32 next_pc = pc + 0x10u; // skip ldr/add/ldr/bx virtual-dispatch sequence
    api_->uc_reg_write(uc, UC_ARM_REG_R0, &r0);
    api_->uc_reg_write(uc, UC_ARM_REG_PC, &next_pc);
    return true;
  }

  if (pc_matches_offset(kBadVtableCallOff)) {
    u32 target = 0u;
    if (api_->uc_reg_read(uc, UC_ARM_REG_R1, &target) == UC_ERR_OK) {
      if (!is_valid_indirect_target(target)) {
        u32 r0 = 0u;
        u32 next_pc = pc + 4u; // skip bx r1; force error/fallback path
        api_->uc_reg_write(uc, UC_ARM_REG_R0, &r0);
        api_->uc_reg_write(uc, UC_ARM_REG_PC, &next_pc);
        return true;
      }
    }
  }

  if (pc_matches_offset(kBadCallThunkOff)) {
    u32 target = 0u;
    if (api_->uc_reg_read(uc, UC_ARM_REG_R1, &target) == UC_ERR_OK) {
      if (!is_valid_indirect_target(target)) {
        u32 r0 = 0u;
        u32 next_pc = pc + 4u; // skip bx r1 and force fallback path
        api_->uc_reg_write(uc, UC_ARM_REG_R0, &r0);
        api_->uc_reg_write(uc, UC_ARM_REG_PC, &next_pc);
        return true;
      }
    }
  }

  if (pc_matches_offset(kBadCallThunkR2Off)) {
    u32 target = 0u;
    if (api_->uc_reg_read(uc, UC_ARM_REG_R2, &target) == UC_ERR_OK) {
      if (!is_valid_indirect_target(target)) {
        u32 r0 = 0u;
        u32 next_pc = pc + 4u; // skip bx r2 and force fallback path
        api_->uc_reg_write(uc, UC_ARM_REG_R0, &r0);
        api_->uc_reg_write(uc, UC_ARM_REG_PC, &next_pc);
        return true;
      }
    }
  }

  /*
   * Generic spin-loop breaker: if no hardcoded offset matched but the same PC
   * has repeated for a very long time, the firmware is stuck in a busy-wait
   * loop we haven't specifically handled.  Force-advance the timer counter
   * by a large amount so timeout-based exit conditions can trigger.
   *
   * This catches idle/polling loops in unknown or different firmware builds
   * without needing build-specific PC offsets.
   */
  constexpr u32 kGenericLoopThreshold = 16384u;
  if (fastlane_same_pc_hits_ > kGenericLoopThreshold) {
    // Read the timer counter from the timer MMIO register and advance it.
    // The firmware polls 0x60005010 (timer usec counter) for timeouts.
    u32 timer_val = 0;
    if (api_->uc_mem_read(uc, 0x60005010u, &timer_val, sizeof(timer_val)) == UC_ERR_OK) {
      timer_val += 100000u;  // advance by ~100ms
      (void)api_->uc_mem_write(uc, 0x60005010u, &timer_val, sizeof(timer_val));
    }
    fastlane_same_pc_hits_ = 0;
  }

  return false;
}

void ArmCpu::code_hook_cb(uc_engine* uc, uint64_t address, uint32_t size,
                          void* user_data) {
  (void)size;
  auto* self = static_cast<ArmCpu*>(user_data);
  if (self == nullptr || self->api_ == nullptr) {
    return;
  }

  /*
   * Retail OSOS uses this marker as a boot-service probe.  Unicorn reports
   * SVC as a CPU exception before invalid_insn_cb can handle it, so consume
   * the explicitly recognized service here in every run mode.  It is not a
   * fast-lane shortcut: the firmware expects a successful zero return and
   * continues with the following instruction.
   */
  constexpr u32 kBootServiceSvcWord = 0xEF123456u;
  u32 current_insn = 0;
  if (self->api_->uc_mem_read(uc, address, &current_insn, sizeof(current_insn)) ==
          UC_ERR_OK &&
      current_insn == kBootServiceSvcWord) {
    u32 result = 0u;
    const u32 next_pc = static_cast<u32>(address) + 4u;
    self->api_->uc_reg_write(uc, UC_ARM_REG_R0, &result);
    self->api_->uc_reg_write(uc, UC_ARM_REG_PC, &next_pc);
    return;
  }
  if (!self->handoff_probe_emitted_ &&
      address >= static_cast<uint64_t>(kIramBase) &&
      address < static_cast<uint64_t>(kIramBase + kIramSize)) {
    u32 insn = 0;
    if (self->api_->uc_mem_read(uc, address, &insn, sizeof(insn)) == UC_ERR_OK &&
        insn == 0xE594F000u) { // ldr pc, [r4]
      u32 r4 = 0;
      u32 target = 0;
      const bool have_r4 =
          self->api_->uc_reg_read(uc, UC_ARM_REG_R4, &r4) == UC_ERR_OK;
      const bool have_target =
          have_r4 &&
          self->api_->uc_mem_read(uc, r4, &target, sizeof(target)) == UC_ERR_OK;

      auto dump32 = [&](u32 base) -> std::string {
        std::array<u8, 32> bytes = {};
        if (self->api_->uc_mem_read(uc, base, bytes.data(), bytes.size()) != UC_ERR_OK) {
          return "<unmapped>";
        }
        return format_bytes_hex(bytes.data(), bytes.size());
      };

      std::printf("trace: handoff-probe pc=0x%08X insn=0x%08X r4=0x%08X [r4]=0x%08X\n",
                  static_cast<u32>(address), insn, have_r4 ? r4 : 0u,
                  have_target ? target : 0u);
      if (have_target) {
        const std::string target_dump = dump32(target);
        std::printf("trace: handoff-probe target=0x%08X bytes[0..31]=%s\n", target,
                    target_dump.c_str());
      } else {
        std::printf("trace: handoff-probe target unreadable (r4 points to unmapped memory)\n");
      }
      const std::string alt_dump = dump32(0x11000000u);
      std::printf("trace: handoff-probe 0x11000000 bytes[0..31]=%s\n",
                  alt_dump.c_str());
      self->handoff_probe_emitted_ = true;
    }
  }
  if (!self->auto_skipped_ipod_header_ &&
      (address == static_cast<uint64_t>(kFirmwareBase) ||
       address == static_cast<uint64_t>(kRamCachedBase))) {
    u32 magic0 = 0;
    u32 magic1 = 0;
    const bool have_magic0 =
        self->api_->uc_mem_read(uc, address, &magic0, sizeof(magic0)) == UC_ERR_OK;
    const bool have_magic1 =
        self->api_->uc_mem_read(uc, address + 4u, &magic1, sizeof(magic1)) ==
        UC_ERR_OK;
    /*
     * Bootloader handoff rescue: some boot paths bounce to 0x10000000 even after
     * loading an alternate image buffer at 0x11000000. If 0x10000000 still looks
     * like the bootloader reset stub and 0x11000000 now holds non-zero payload,
     * redirect once to the alternate buffer.
     */
    if (have_magic0 && magic0 == 0xE321F0D3u) {
      u32 alt0 = 0;
      u32 alt1 = 0;
      const bool have_alt0 =
          self->api_->uc_mem_read(uc, 0x11000000u, &alt0, sizeof(alt0)) ==
          UC_ERR_OK;
      const bool have_alt1 =
          self->api_->uc_mem_read(uc, 0x11000004u, &alt1, sizeof(alt1)) ==
          UC_ERR_OK;
      if (have_alt0 && alt0 != 0u && alt0 != magic0) {
        u32 alt_pc = 0x11000000u;
        if (have_alt1 && alt0 == 0x17175200u && alt1 == 0x64767069u) {
          alt_pc += 8u;
        }
        self->api_->uc_reg_write(uc, UC_ARM_REG_PC, &alt_pc);
        self->auto_skipped_ipod_header_ = true;
        return;
      }
    }
    /* .ipod header (00 52 17 17 + target tag like "ipvd"): execute payload. */
    if (have_magic0 && have_magic1 && magic0 == 0x17175200u &&
        magic1 == 0x64767069u) {
      const u32 payload_pc = static_cast<u32>(address) + 8u;
      self->api_->uc_reg_write(uc, UC_ARM_REG_PC, &payload_pc);
      self->auto_skipped_ipod_header_ = true;
      return;
    }
  }
  if (self->stop_on_pending_irq_ && self->irq_pending_ != nullptr &&
      self->irq_pending_()) {
    // Only stop when IRQs are actually enabled in the CPU (I bit = 0),
    // so we catch the brief window before Rockbox's CPU-sleep instruction.
    u32 cpsr = 0;
    self->api_->uc_reg_read(uc, UC_ARM_REG_CPSR, &cpsr);
    if ((cpsr & kCpsrI) == 0) {
      self->api_->uc_emu_stop(uc);
      return;
    }
  }
  (void)self->maybe_accelerate_fastlane_boot_loop(uc, static_cast<u32>(address));
  ++self->executed_instructions_;
  ++self->run_instruction_count_;
}

bool ArmCpu::map_mmio(Bus& bus, std::string* error_message) {
  const auto& regions = bus.regions();

  mmio_bindings_.clear();
  mmio_bindings_.reserve(regions.size());

  for (const auto& region : regions) {
    mmio_bindings_.push_back(MmioBinding{&bus, region.base, this});
    auto* binding = &mmio_bindings_.back();

    const uc_err map_err =
        api_->uc_mmio_map(uc_, region.base, region.size, mmio_read_cb, binding,
                          mmio_write_cb, binding);
    if (map_err != UC_ERR_OK) {
      if (error_message != nullptr) {
        *error_message = std::string("failed to map MMIO region at ") +
                         std::to_string(region.base) + ": " +
                         api_->error_text(map_err);
      }
      return false;
    }
  }

  return true;
}

bool ArmCpu::initialize(const BootAssets& assets, Bus& bus, CacheCtlStub& cache_ctl,
                        bool ui_fastlane, bool boot_entry_dram,
                        std::function<bool()> irq_pending,
                        std::string* error_message) {
  // Release any previous Unicorn instance before re-initializing.
  if (uc_ != nullptr && api_ != nullptr) {
    api_->uc_close(uc_);
  }
  uc_ = nullptr;
  delete api_;
  api_ = nullptr;

  cache_ctl_ = &cache_ctl;
  ui_fastlane_ = ui_fastlane;
  boot_entry_dram_ = boot_entry_dram;
  irq_pending_ = std::move(irq_pending);
  api_ = new UnicornApi();
  if (!api_->load(error_message)) {
    return false;
  }

  uc_mode preferred = static_cast<uc_mode>(UC_MODE_ARM | UC_MODE_THUMB);
#ifdef UC_MODE_ARM926
  preferred = static_cast<uc_mode>(preferred | UC_MODE_ARM926);
#elif defined(UC_MODE_ARM946)
  preferred = static_cast<uc_mode>(preferred | UC_MODE_ARM946);
#endif
  uc_err open_err = api_->uc_open(UC_ARCH_ARM, preferred, &uc_);
  if (open_err != UC_ERR_OK) {
    const uc_mode fallback = static_cast<uc_mode>(UC_MODE_ARM | UC_MODE_THUMB);
    open_err = api_->uc_open(UC_ARCH_ARM, fallback, &uc_);
  }
  if (open_err != UC_ERR_OK) {
    if (error_message != nullptr) {
      *error_message = std::string("uc_open failed: ") + api_->error_text(open_err);
    }
    return false;
  }

  if (!map_ram(error_message) || !map_iram(error_message) ||
      !map_rom_and_firmware(assets, error_message) || !map_mmio(bus, error_message)) {
    return false;
  }
  if (!capture_low_window_boot_image(error_message)) {
    return false;
  }

  uc_hook mem_hook = 0;
  const uc_err mem_hook_err = api_->uc_hook_add(
      uc_, &mem_hook,
      UC_HOOK_MEM_READ_UNMAPPED | UC_HOOK_MEM_WRITE_UNMAPPED |
          UC_HOOK_MEM_FETCH_UNMAPPED | UC_HOOK_MEM_READ_PROT |
          UC_HOOK_MEM_WRITE_PROT | UC_HOOK_MEM_FETCH_PROT,
      reinterpret_cast<void*>(invalid_mem_cb), this, 1, 0);
  if (mem_hook_err != UC_ERR_OK) {
    if (error_message != nullptr) {
      *error_message = std::string("failed to install mem hook: ") +
                       api_->error_text(mem_hook_err);
    }
    return false;
  }

  if (kEnableMmapWriteMirroringHook) {
    auto add_write_hook = [&](u32 base, u32 span, const char* name) -> bool {
      uc_hook write_hook = 0;
      const u64 begin = base;
      const u64 end = static_cast<u64>(base) + static_cast<u64>(span) - 1u;
      const uc_err write_hook_err =
          api_->uc_hook_add(uc_, &write_hook, UC_HOOK_MEM_WRITE,
                            reinterpret_cast<void*>(mem_write_hook_cb), this,
                            begin, end);
      if (write_hook_err != UC_ERR_OK) {
        if (error_message != nullptr) {
          *error_message = std::string("failed to install mem-write hook for ") +
                           name + ": " + api_->error_text(write_hook_err);
        }
        return false;
      }
      return true;
    };

    if (!add_write_hook(kRomBase, kFirmwareWindowSize, "low window") ||
        !add_write_hook(kFirmwareBase, kFirmwareWindowSize, "firmware window") ||
        !add_write_hook(kMmapLogicalAliasBase, kMmapLogicalAliasSize,
                        "logical alias") ||
        !add_write_hook(kMmapSdramAliasA, kMmapSdramAliasSize, "SDRAM alias A") ||
        !add_write_hook(kMmapSdramAliasB, kMmapSdramAliasSize,
                        "SDRAM alias B")) {
      return false;
    }
  }

  uc_hook insn_hook = 0;
  const uc_err insn_hook_err =
      api_->uc_hook_add(uc_, &insn_hook, UC_HOOK_INSN_INVALID,
                        reinterpret_cast<void*>(invalid_insn_cb), this, 1, 0);
  if (insn_hook_err != UC_ERR_OK) {
    if (error_message != nullptr) {
      *error_message = std::string("failed to install invalid insn hook: ") +
                       api_->error_text(insn_hook_err);
    }
    return false;
  }

  uc_hook code_hook = 0;
  const uc_err code_hook_err = api_->uc_hook_add(
      uc_, &code_hook, UC_HOOK_CODE, reinterpret_cast<void*>(code_hook_cb), this, 1,
      0);
  if (code_hook_err != UC_ERR_OK) {
    if (error_message != nullptr) {
      *error_message = std::string("failed to install code hook: ") +
                       api_->error_text(code_hook_err);
    }
    return false;
  }

  reset_to_boot_vector();

  return true;
}

void ArmCpu::reset_to_boot_vector() {
  pending_trap_ = false;
  pending_trap_message_.clear();
  auto_skipped_ipod_header_ = false;
  handoff_probe_emitted_ = false;
  fastlane_waitlist_spin_hits_ = 0;
  fastlane_bytepump_hits_ = 0;
  fastlane_invalid_insn_skips_ = 0;
  fastlane_last_pc_ = 0;
  fastlane_same_pc_hits_ = 0;

  const u32 sp_top = kRamBase + kRamSize - 4;
  auto init_mode_stack = [&](u32 mode, u32 sp) {
    u32 mode_cpsr = (kDefaultResetCpsr & ~0x1Fu) | mode;
    api_->uc_reg_write(uc_, UC_ARM_REG_CPSR, &mode_cpsr);
    api_->uc_reg_write(uc_, UC_ARM_REG_SP, &sp);
  };

  init_mode_stack(kModeUndefined, sp_top - 0x100u);
  init_mode_stack(kModeAbort,     sp_top - 0x200u);
  init_mode_stack(kModeIrq,       sp_top - 0x300u);
  init_mode_stack(kModeFiq,       sp_top - 0x400u);
  init_mode_stack(kModeSupervisor, sp_top - 0x500u);

  u32 cpsr = kDefaultResetCpsr;
  const u32 pc = boot_entry_dram_ ? kFirmwareBase : kRomBase;

  api_->uc_reg_write(uc_, UC_ARM_REG_CPSR, &cpsr);
  api_->uc_reg_write(uc_, UC_ARM_REG_SP, &sp_top);
  api_->uc_reg_write(uc_, UC_ARM_REG_PC, &pc);
}

u32 ArmCpu::exception_vector_address(ExceptionType type) {
  switch (type) {
  case ExceptionType::reset:
    return 0x00;
  case ExceptionType::undefined_instruction:
    return 0x04;
  case ExceptionType::software_interrupt:
    return 0x08;
  case ExceptionType::prefetch_abort:
    return 0x0C;
  case ExceptionType::data_abort:
    return 0x10;
  case ExceptionType::irq:
    return 0x18;
  case ExceptionType::fiq:
    return 0x1C;
  }
  return 0x04;
}

u32 ArmCpu::current_vector_base() const {
  if (cache_ctl_ == nullptr) {
    return 0;
  }
  return cache_ctl_->vector_base();
}

void ArmCpu::take_exception(ExceptionType type) {
  u32 saved_cpsr = 0;
  u32 pc_value = 0;
  api_->uc_reg_read(uc_, UC_ARM_REG_CPSR, &saved_cpsr);
  api_->uc_reg_read(uc_, UC_ARM_REG_PC, &pc_value);

  // ARM-state vectors execute in ARM, not Thumb. CPSR.T must be cleared.
  // SPSR/LR are mode-banked, so the new mode must be installed *before*
  // they are written or the wrong bank gets clobbered.
  u32 new_cpsr = (saved_cpsr & ~0x1Fu) | mode_for_exception(type);
  new_cpsr |= kCpsrI;
  if (type == ExceptionType::fiq) {
    new_cpsr |= kCpsrF;
  }
  new_cpsr &= ~(1u << 5); // T bit cleared on exception entry.
  api_->uc_reg_write(uc_, UC_ARM_REG_CPSR, &new_cpsr);

  api_->uc_reg_write(uc_, UC_ARM_REG_SPSR, &saved_cpsr);

  const u32 lr = pc_value + lr_offset_for_exception(type);
  api_->uc_reg_write(uc_, UC_ARM_REG_LR, &lr);

  const u32 vector_addr = current_vector_base() + exception_vector_address(type);
  api_->uc_reg_write(uc_, UC_ARM_REG_PC, &vector_addr);
}

bool ArmCpu::take_irq() {
  u32 cpsr = 0;
  api_->uc_reg_read(uc_, UC_ARM_REG_CPSR, &cpsr);
  if ((cpsr & kCpsrI) != 0) {
    return false;
  }

  take_exception(ExceptionType::irq);
  return true;
}

CpuRunResult ArmCpu::run_instructions(u32 instruction_count) {
  CpuRunResult result;
  if (instruction_count == 0) {
    return result;
  }

  u32 begin_pc = 0;
  api_->uc_reg_read(uc_, UC_ARM_REG_PC, &begin_pc);

  pending_trap_ = false;
  pending_trap_message_.clear();
  fastlane_last_pc_ = 0;
  fastlane_same_pc_hits_ = 0;
  fastlane_invalid_insn_skips_ = 0;
  run_instruction_count_ = 0;
  // Activate per-instruction IRQ watch when an interrupt is pending so the
  // hook can stop execution as soon as Rockbox opens the I-bit window.
  stop_on_pending_irq_ = (irq_pending_ != nullptr && irq_pending_());

  /*
   * Keep a non-zero/unreachable "until" sentinel.
   *
   * Passing until=0 works for most PCs because instruction-count mode stops first,
   * but if PC itself is 0x00000000 Unicorn can short-circuit immediately with
   * zero executed instructions (begin == until). That makes ROM boots at address 0
   * appear stuck forever even though code is present.
   */
  const uc_err err =
      api_->uc_emu_start(uc_, begin_pc, UINT64_MAX, 0, instruction_count);
  stop_on_pending_irq_ = false;
  result.instructions_executed = run_instruction_count_;

  if (err == UC_ERR_OK) {
    return result;
  }

  if (pending_trap_ || err == UC_ERR_EXCEPTION) {
    result.trapped = true;
    result.trap_type =
        pending_trap_ ? pending_trap_type_ : ExceptionType::software_interrupt;
    result.message = pending_trap_ ? pending_trap_message_ : "CPU exception";
    return result;
  }

  result.ok = false;
  result.message = std::string("uc_emu_start failed: ") + api_->error_text(err);
  return result;
}

bool ArmCpu::dump_iram(std::vector<u8>* out, std::string* error_message) const {
  if (out == nullptr) {
    if (error_message != nullptr) {
      *error_message = "IRAM output buffer is null";
    }
    return false;
  }
  if (uc_ == nullptr || api_ == nullptr) {
    if (error_message != nullptr) {
      *error_message = "CPU is not initialized";
    }
    return false;
  }
  out->assign(kIramSize, 0u);
  if (out->empty()) {
    return true;
  }
  const uc_err iram_err =
      api_->uc_mem_read(uc_, kIramBase, out->data(), out->size());
  if (iram_err != UC_ERR_OK) {
    if (error_message != nullptr) {
      *error_message = std::string("failed reading IRAM: ") +
                       api_->error_text(iram_err);
    }
    return false;
  }
  return true;
}

bool ArmCpu::snapshot(ArmCpuState* out, std::string* error_message) const {
  if (out == nullptr) {
    if (error_message != nullptr) {
      *error_message = "snapshot output is null";
    }
    return false;
  }
  if (uc_ == nullptr || api_ == nullptr) {
    if (error_message != nullptr) {
      *error_message = "CPU is not initialized";
    }
    return false;
  }

  ArmCpuState state;
  for (int i = 0; i < 16; ++i) {
    u32 value = 0;
    const uc_err reg_err =
        api_->uc_reg_read(uc_, UC_ARM_REG_R0 + i, &value);
    if (reg_err != UC_ERR_OK) {
      if (error_message != nullptr) {
        *error_message = std::string("failed reading CPU register: ") +
                         api_->error_text(reg_err);
      }
      return false;
    }
    state.regs[static_cast<std::size_t>(i)] = value;
  }

  {
    const uc_err cpsr_err = api_->uc_reg_read(uc_, UC_ARM_REG_CPSR, &state.cpsr);
    const uc_err spsr_err = api_->uc_reg_read(uc_, UC_ARM_REG_SPSR, &state.spsr);
    if (cpsr_err != UC_ERR_OK || spsr_err != UC_ERR_OK) {
      if (error_message != nullptr) {
        *error_message = "failed reading CPSR/SPSR";
      }
      return false;
    }
  }

  state.executed_instructions = executed_instructions_;
  state.cp15 = cp15_;

  state.ram.resize(kRamSize);
  if (!state.ram.empty()) {
    const uc_err ram_err =
        api_->uc_mem_read(uc_, kRamBase, state.ram.data(), state.ram.size());
    if (ram_err != UC_ERR_OK) {
      if (error_message != nullptr) {
        *error_message = std::string("failed reading RAM: ") +
                         api_->error_text(ram_err);
      }
      return false;
    }
  }

  state.iram.resize(kIramSize);
  if (!state.iram.empty()) {
    const uc_err iram_err =
        api_->uc_mem_read(uc_, kIramBase, state.iram.data(), state.iram.size());
    if (iram_err != UC_ERR_OK) {
      if (error_message != nullptr) {
        *error_message = std::string("failed reading IRAM: ") +
                         api_->error_text(iram_err);
      }
      return false;
    }
  }

  state.firmware.resize(static_cast<std::size_t>(firmware_mapped_size_));
  if (!state.firmware.empty()) {
    const uc_err fw_err = api_->uc_mem_read(uc_, kFirmwareBase, state.firmware.data(),
                                            state.firmware.size());
    if (fw_err != UC_ERR_OK) {
      if (error_message != nullptr) {
        *error_message = std::string("failed reading firmware window: ") +
                         api_->error_text(fw_err);
      }
      return false;
    }
  }

  *out = std::move(state);
  return true;
}

bool ArmCpu::restore(const ArmCpuState& state, std::string* error_message) {
  if (uc_ == nullptr || api_ == nullptr) {
    if (error_message != nullptr) {
      *error_message = "CPU is not initialized";
    }
    return false;
  }

  if (state.ram.size() != kRamSize) {
    if (error_message != nullptr) {
      *error_message = "state RAM size mismatch";
    }
    return false;
  }
  if (state.iram.size() != kIramSize) {
    if (error_message != nullptr) {
      *error_message = "state IRAM size mismatch";
    }
    return false;
  }
  if (state.firmware.size() != static_cast<std::size_t>(firmware_mapped_size_)) {
    if (error_message != nullptr) {
      *error_message = "state firmware size mismatch";
    }
    return false;
  }

  const uc_err ram_err =
      api_->uc_mem_write(uc_, kRamBase, state.ram.data(), state.ram.size());
  if (ram_err != UC_ERR_OK) {
    if (error_message != nullptr) {
      *error_message = std::string("failed restoring RAM: ") +
                       api_->error_text(ram_err);
    }
    return false;
  }

  const uc_err iram_err =
      api_->uc_mem_write(uc_, kIramBase, state.iram.data(), state.iram.size());
  if (iram_err != UC_ERR_OK) {
    if (error_message != nullptr) {
      *error_message = std::string("failed restoring IRAM: ") +
                       api_->error_text(iram_err);
    }
    return false;
  }

  if (!state.firmware.empty()) {
    const uc_err fw_err = api_->uc_mem_write(uc_, kFirmwareBase, state.firmware.data(),
                                             state.firmware.size());
    if (fw_err != UC_ERR_OK) {
      if (error_message != nullptr) {
        *error_message = std::string("failed restoring firmware window: ") +
                         api_->error_text(fw_err);
      }
      return false;
    }
  }

  for (int i = 0; i < 16; ++i) {
    const u32 value = state.regs[static_cast<std::size_t>(i)];
    const uc_err reg_err = api_->uc_reg_write(uc_, UC_ARM_REG_R0 + i, &value);
    if (reg_err != UC_ERR_OK) {
      if (error_message != nullptr) {
        *error_message = std::string("failed restoring CPU register: ") +
                         api_->error_text(reg_err);
      }
      return false;
    }
  }

  {
    const uc_err cpsr_err = api_->uc_reg_write(uc_, UC_ARM_REG_CPSR, &state.cpsr);
    const uc_err spsr_err = api_->uc_reg_write(uc_, UC_ARM_REG_SPSR, &state.spsr);
    if (cpsr_err != UC_ERR_OK || spsr_err != UC_ERR_OK) {
      if (error_message != nullptr) {
        *error_message = "failed restoring CPSR/SPSR";
      }
      return false;
    }
  }

  pending_trap_ = false;
  pending_trap_message_.clear();
  executed_instructions_ = state.executed_instructions;
  cp15_ = state.cp15;
  fastlane_waitlist_spin_hits_ = 0;
  fastlane_bytepump_hits_ = 0;
  fastlane_invalid_insn_skips_ = 0;
  fastlane_last_pc_ = 0;
  fastlane_same_pc_hits_ = 0;
  low_window_shadow_active_ = false;
  low_window_shadow_source_base_ = 0;
  last_mmap_shadow_generation_ = 0;
  in_alias_mirror_ = false;
  capture_low_window_boot_image(nullptr);
  return true;
}

u32 ArmCpu::pc() const {
  if (uc_ == nullptr || api_ == nullptr) {
    return 0;
  }

  u32 pc_value = 0;
  api_->uc_reg_read(uc_, UC_ARM_REG_PC, &pc_value);
  return pc_value;
}

std::string ArmCpu::format_cpu_registers_for_trace() const {
  std::ostringstream o;
  if (uc_ == nullptr || api_ == nullptr) {
    o << "trace: (CPU not initialized)\n";
    return o.str();
  }

  auto dump = [&](const char* name, int reg) {
    u32 v = 0;
    if (api_->uc_reg_read(uc_, reg, &v) == UC_ERR_OK) {
      o << "  " << name << " = 0x" << std::hex << v << std::dec << "\n";
    }
  };

  dump("r0 ", UC_ARM_REG_R0);
  dump("r1 ", UC_ARM_REG_R1);
  dump("r2 ", UC_ARM_REG_R2);
  dump("r3 ", UC_ARM_REG_R3);
  dump("r4 ", UC_ARM_REG_R4);
  dump("r5 ", UC_ARM_REG_R5);
  dump("r6 ", UC_ARM_REG_R6);
  dump("r7 ", UC_ARM_REG_R7);
  dump("r8 ", UC_ARM_REG_R8);
  dump("r9 ", UC_ARM_REG_R9);
  dump("r10", UC_ARM_REG_R10);
  dump("r11", UC_ARM_REG_R11);
  dump("r12", UC_ARM_REG_R12);
  dump("sp ", UC_ARM_REG_SP);
  dump("lr ", UC_ARM_REG_LR);
  dump("pc ", UC_ARM_REG_PC);

  u32 cpsr = 0;
  if (api_->uc_reg_read(uc_, UC_ARM_REG_CPSR, &cpsr) == UC_ERR_OK) {
    o << "  cpsr = 0x" << std::hex << cpsr << std::dec << "\n";
    const bool thumb = (cpsr & (1u << 5)) != 0;
    o << "  mode: " << (thumb ? "Thumb (T=1)" : "ARM (T=0)") << "\n";
  }
  return o.str();
}

} // namespace ipodemu
