#include "ipodemu/machine.h"

#include "ipodemu/address_map.h"
#include "ipodemu/exception.h"
#include "ipodemu/hw700_stub.h"
#include "ipodemu/mmio_device.h"
#include "ipodemu/pp502x_reg_stub.h"

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "../../third_party/miniz/miniz.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

namespace ipodemu {
namespace {
/*
 * Scheduler quantum in instructions.
 * Lower values improve IRQ latency and responsiveness when firmware polls state;
 * higher values reduce scheduler overhead. 64 is a compromise for now.
 */
constexpr u32 kSchedulerQuantum = 64;

constexpr u32 kStateMagic = 0x54535049;   // "IPST"
/*
 * v2: IRAM + PP502x words (no extended GPIO, no hw700).
 * v3: + GPIO clickwheel shadows + Hw700 sparse map after PP502x.
 * v4: + firmware fingerprint (FNV-1a 64) after prefer_rom.
 * v5: + timer channel 1 and timer ticks-per-instruction in timer section.
 * v6: + BCM2722 LCD state (replaces legacy 0x70003000 LCD stub state section).
 * v7: + clickwheel packet sequence + queued packet stream in GPIO state.
 * v8: + TLV sectioned format with per-section CRC32, unknown-section skipping,
 *       compressed memory sections, and optional firmware section elision.
 */
constexpr u32 kStateVersion = 8;
constexpr u32 kMinStateVersion = 8;  // prefer_rom removed; pre-TLV saves are incompatible
constexpr u32 kFirstVersionWithFirmwareHash = 4;
constexpr u32 kFirstVersionWithTlvSections = 8;

constexpr u32 kSectionFlagCompressed = 1u << 0;
constexpr u32 kSectionTagCpuCore = 1;
constexpr u32 kSectionTagCpuRam = 2;
constexpr u32 kSectionTagCpuIram = 3;
constexpr u32 kSectionTagCpuFirmware = 4;
constexpr u32 kSectionTagIrq = 5;
constexpr u32 kSectionTagTimer = 6;
constexpr u32 kSectionTagLcd = 7;
constexpr u32 kSectionTagGpio = 8;
constexpr u32 kSectionTagIde = 9;
constexpr u32 kSectionTagPpLo = 10;
constexpr u32 kSectionTagPpDev = 11;
constexpr u32 kSectionTagHw700 = 12;
constexpr u64 kMaxTlvSectionBytes = 512ull * 1024ull * 1024ull;

u64 fnv1a_64(const u8* data, std::size_t size) {
  u64 h = 0xcbf29ce484222325ull;
  for (std::size_t i = 0; i < size; ++i) {
    h ^= static_cast<u64>(data[i]);
    h *= 0x100000001b3ull;
  }
  return h;
}

bool starts_with_bytes(const u8* data, std::size_t size, const char* text) {
  if (data == nullptr || text == nullptr) {
    return false;
  }
  const std::size_t text_len = std::strlen(text);
  if (size < text_len) {
    return false;
  }
  return std::memcmp(data, text, text_len) == 0;
}
constexpr u64 kMaxHw700Entries = 65536ull;
constexpr u64 kPp502xLoWordsMax =
    static_cast<u64>(kPp502xLoSize + 3u) / 4u;
constexpr u64 kPp502xDevWordsMax =
    static_cast<u64>(kPp502xDevSize + 3u) / 4u;
constexpr u64 kMaxIdeFifoWords = 256ull * 256ull;

/* iPodLoader2's PP5022 model detection reads this Apple sysinfo pointer. */
constexpr u32 kLoader2SysinfoPtrAddress = 0x4001FF1Cu;
constexpr u32 kLoader2SysinfoTagAddress = 0x4001FF18u;
constexpr u32 kLoader2SysinfoAddress = 0x4001FD00u;
constexpr u32 kLoader2SysinfoTag = 0x53797349u;  // little-endian "IsyS"
constexpr u32 kLoader2SysinfoLength = 0xF8u;
constexpr u32 kLoader2SdramZero2Offset = 0x84u;
constexpr u32 kLoader2VideoHwRevision = 0x000B0000u;

/*
 * Apple OF's early board selector lazily creates a descriptor at 0x10882048
 * and reads its hardware-revision word at +0x84.  For the PP5022 Video path,
 * the selector splits this word into high/low halves and recognizes 0x000B as
 * the Video family.  On real hardware this is supplied by the ROM handoff;
 * direct OSOS loading must seed it before the OS starts.
 */
constexpr u32 kAppleOf5gBoardDescriptorAddress = 0x10882048u;
constexpr u32 kAppleOfBoardRevisionOffset = 0x84u;
constexpr u32 kAppleOf5gHwRevision = 0x000B0000u;

bool seed_ipodloader2_video_sysinfo(ArmCpu* cpu, std::string* error_message) {
  if (cpu == nullptr) {
    if (error_message != nullptr) {
      *error_message = "loader profile CPU is null";
    }
    return false;
  }
  std::vector<u8> sysinfo(kLoader2SysinfoLength, 0);
  const auto put_u32 = [&](u32 offset, u32 value) {
    sysinfo[offset + 0] = static_cast<u8>(value & 0xFFu);
    sysinfo[offset + 1] = static_cast<u8>((value >> 8u) & 0xFFu);
    sysinfo[offset + 2] = static_cast<u8>((value >> 16u) & 0xFFu);
    sysinfo[offset + 3] = static_cast<u8>((value >> 24u) & 0xFFu);
  };
  put_u32(0, kLoader2SysinfoTag);
  put_u32(4, kLoader2SysinfoLength);
  put_u32(kLoader2SdramZero2Offset, kLoader2VideoHwRevision);
  const char board_name[] = "iPod Video 5G";
  std::memcpy(sysinfo.data() + 8, board_name, sizeof(board_name));

  if (!cpu->write_memory(kLoader2SysinfoAddress, sysinfo.data(), sysinfo.size(),
                         error_message)) {
    return false;
  }
  if (!cpu->write_memory(kLoader2SysinfoPtrAddress, &kLoader2SysinfoAddress,
                         sizeof(kLoader2SysinfoAddress), error_message) ||
      !cpu->write_memory(kLoader2SysinfoTagAddress, &kLoader2SysinfoTag,
                         sizeof(kLoader2SysinfoTag), error_message)) {
    return false;
  }
  return true;
}

bool seed_apple_of_5g_handoff(ArmCpu* cpu, std::string* error_message) {
  if (cpu == nullptr) {
    if (error_message != nullptr) {
      *error_message = "Apple OF profile CPU is null";
    }
    return false;
  }
  return cpu->write_memory(kAppleOf5gBoardDescriptorAddress +
                               kAppleOfBoardRevisionOffset,
                           &kAppleOf5gHwRevision, sizeof(kAppleOf5gHwRevision),
                           error_message);
}

using u16 = std::uint16_t;

template <typename T>
bool write_value(std::ofstream& out, const T& value) {
  out.write(reinterpret_cast<const char*>(&value), sizeof(T));
  return static_cast<bool>(out);
}

template <typename T>
bool read_value(std::ifstream& in, T* value) {
  in.read(reinterpret_cast<char*>(value), sizeof(T));
  return static_cast<bool>(in);
}

template <typename T>
bool write_vector(std::ofstream& out, const std::vector<T>& data) {
  const u64 size = static_cast<u64>(data.size());
  if (!write_value(out, size)) {
    return false;
  }
  if (!data.empty()) {
    out.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(sizeof(T) * data.size()));
  }
  return static_cast<bool>(out);
}

template <typename T>
bool read_vector(std::ifstream& in, std::vector<T>* data, u64 max_elements) {
  u64 size = 0;
  if (!read_value(in, &size)) {
    return false;
  }

  if (size > max_elements) {
    return false;
  }
  if (size > static_cast<u64>(std::numeric_limits<std::size_t>::max() / sizeof(T))) {
    return false;
  }

  data->assign(static_cast<std::size_t>(size), T{});
  if (!data->empty()) {
    in.read(reinterpret_cast<char*>(data->data()),
            static_cast<std::streamsize>(sizeof(T) * data->size()));
  }
  return static_cast<bool>(in);
}

void append_u32(std::vector<u8>* out, u32 value) {
  out->push_back(static_cast<u8>(value & 0xFFu));
  out->push_back(static_cast<u8>((value >> 8u) & 0xFFu));
  out->push_back(static_cast<u8>((value >> 16u) & 0xFFu));
  out->push_back(static_cast<u8>((value >> 24u) & 0xFFu));
}

void append_u64(std::vector<u8>* out, u64 value) {
  for (u32 i = 0; i < 8; ++i) {
    out->push_back(static_cast<u8>((value >> (i * 8u)) & 0xFFu));
  }
}

void append_bytes(std::vector<u8>* out, const u8* data, std::size_t size) {
  out->insert(out->end(), data, data + size);
}

template <typename T>
void append_vector(std::vector<u8>* out, const std::vector<T>& values) {
  append_u64(out, static_cast<u64>(values.size()));
  if (!values.empty()) {
    append_bytes(out, reinterpret_cast<const u8*>(values.data()),
                 values.size() * sizeof(T));
  }
}

bool read_u32_bytes(const std::vector<u8>& in, std::size_t* cursor, u32* out) {
  if (*cursor + 4 > in.size()) {
    return false;
  }
  const std::size_t i = *cursor;
  *out = static_cast<u32>(in[i]) |
         (static_cast<u32>(in[i + 1]) << 8u) |
         (static_cast<u32>(in[i + 2]) << 16u) |
         (static_cast<u32>(in[i + 3]) << 24u);
  *cursor += 4;
  return true;
}

bool read_u64_bytes(const std::vector<u8>& in, std::size_t* cursor, u64* out) {
  if (*cursor + 8 > in.size()) {
    return false;
  }
  u64 value = 0;
  for (u32 i = 0; i < 8; ++i) {
    value |= static_cast<u64>(in[*cursor + i]) << (i * 8u);
  }
  *cursor += 8;
  *out = value;
  return true;
}

template <typename T>
bool read_vector_bytes(const std::vector<u8>& in,
                       std::size_t* cursor,
                       std::vector<T>* out,
                       u64 max_elements) {
  u64 count = 0;
  if (!read_u64_bytes(in, cursor, &count)) {
    return false;
  }
  if (count > max_elements) {
    return false;
  }
  const u64 byte_count = count * sizeof(T);
  if (count > static_cast<u64>(std::numeric_limits<std::size_t>::max() / sizeof(T)) ||
      *cursor + byte_count > in.size()) {
    return false;
  }
  out->assign(static_cast<std::size_t>(count), T{});
  if (count > 0) {
    std::memcpy(out->data(), in.data() + *cursor, static_cast<std::size_t>(byte_count));
  }
  *cursor += static_cast<std::size_t>(byte_count);
  return true;
}

u32 crc32_bytes(const std::vector<u8>& bytes) {
  if (bytes.empty()) {
    return static_cast<u32>(mz_crc32(MZ_CRC32_INIT, nullptr, 0));
  }
  return static_cast<u32>(mz_crc32(MZ_CRC32_INIT, bytes.data(), bytes.size()));
}

bool compress_bytes(const std::vector<u8>& input, std::vector<u8>* output) {
  output->clear();
  append_u64(output, static_cast<u64>(input.size()));

  if (input.empty()) {
    return true;
  }

  mz_ulong compressed_size = mz_compressBound(static_cast<mz_ulong>(input.size()));
  std::vector<u8> compressed(static_cast<std::size_t>(compressed_size), 0);
  const int rc = mz_compress2(compressed.data(), &compressed_size, input.data(),
                              static_cast<mz_ulong>(input.size()),
                              MZ_BEST_SPEED);
  if (rc != MZ_OK) {
    return false;
  }
  compressed.resize(static_cast<std::size_t>(compressed_size));
  append_bytes(output, compressed.data(), compressed.size());
  return true;
}

bool decompress_bytes(const std::vector<u8>& input, std::vector<u8>* output) {
  std::size_t cursor = 0;
  u64 uncompressed_size_u64 = 0;
  if (!read_u64_bytes(input, &cursor, &uncompressed_size_u64)) {
    return false;
  }
  if (uncompressed_size_u64 >
      static_cast<u64>(std::numeric_limits<std::size_t>::max())) {
    return false;
  }

  const std::size_t uncompressed_size =
      static_cast<std::size_t>(uncompressed_size_u64);
  output->assign(uncompressed_size, 0);
  if (uncompressed_size == 0) {
    return cursor == input.size();
  }

  mz_ulong out_size = static_cast<mz_ulong>(uncompressed_size);
  const mz_ulong in_size = static_cast<mz_ulong>(input.size() - cursor);
  const int rc = mz_uncompress(output->data(), &out_size,
                               input.data() + cursor, in_size);
  return rc == MZ_OK && out_size == static_cast<mz_ulong>(uncompressed_size);
}

struct TlvSectionHeader {
  u32 tag = 0;
  u32 flags = 0;
  u64 payload_size = 0;
  u32 crc32 = 0;
};

bool write_tlv_section(std::ofstream& out,
                       u32 tag,
                       u32 flags,
                       const std::vector<u8>& payload,
                       std::string* error_message) {
  const u32 crc = crc32_bytes(payload);
  if (!write_value(out, tag) || !write_value(out, flags) ||
      !write_value(out, static_cast<u64>(payload.size())) ||
      !write_value(out, crc)) {
    if (error_message != nullptr) {
      *error_message = "failed writing TLV section header";
    }
    return false;
  }
  if (!payload.empty()) {
    out.write(reinterpret_cast<const char*>(payload.data()),
              static_cast<std::streamsize>(payload.size()));
  }
  if (!out) {
    if (error_message != nullptr) {
      *error_message = "failed writing TLV section payload";
    }
    return false;
  }
  return true;
}

bool read_tlv_section_header(std::ifstream& in, TlvSectionHeader* header, bool* at_eof) {
  *at_eof = false;
  if (!read_value(in, &header->tag)) {
    if (in.eof()) {
      *at_eof = true;
      return true;
    }
    return false;
  }
  return read_value(in, &header->flags) &&
         read_value(in, &header->payload_size) &&
         read_value(in, &header->crc32);
}

} // namespace

Machine::Machine(BootConfig config)
    : config_(std::move(config)),
      timer_(irq_, config_.timer_ticks_per_instruction),
      ide_(irq_),
      bus_() {
  gpio_.set_irq_controller(&irq_);
  irq_.set_fastlane(config_.ui_fastlane);
  cf_bridge_.set_fastlane(config_.ui_fastlane);
  hw700_.set_fastlane(config_.ui_fastlane);
  soc_high_.set_fastlane(config_.ui_fastlane);

  seed_pp502x_low_defaults(&pp502x_lo_);
  seed_pp502x_dev_defaults(&pp502x_dev_);

  /*
   * Seed SoC GPIO input registers so Rockbox reads "no hold, no buttons".
   * Per pp5020.h: INPUT_VAL for ports A..D is at offsets 0x030..0x03C,
   * E..H at 0x0B0..0x0BC, I..L at 0x130..0x13C.
   *
   * iPod Video button-clickwheel.c: hold_status() returns
   *   (GPIOA_INPUT_VAL & 0x20) ? off : on
   * so bit 5 set = hold switch disengaged (required to proceed).
   */
  soc_gpio_.write32(0x030u, 0x00000020u);  // GPIOA_INPUT_VAL: HOLD off

  auto register_real = [&](u32 base, u32 size, MmioDevice& device) {
    bus_.register_device(base, size, device);
  };
  auto register_raz_wi = [&](u32 base, u32 size) {
    bus_.register_device(base, size, raz_wi_);
  };

  /*
   * Order matters: linear search picks the FIRST matching entry. Register specific
   * sub-ranges (LCD, GPIO) before the enclosing Hw700 catch-all so they shadow it.
   */
  register_real(kBcmStubBase, kBcmStubSize, lcd_);
  register_real(kSocPeriphBandBase, kSocPeriphBandSize, soc_periph_);
  register_real(kPp502xLoBase, kPp502xLoSize, pp502x_lo_);
  register_real(kIrqBase, kIrqSize, irq_);
  register_real(kTimerBase, kTimerSize, timer_);
  register_real(kPp502xDevBase, kPp502xDevSize, pp502x_dev_);
  register_real(kPp502xGapBase, kPp502xGapSize, pp502x_gap_);
  register_real(kPp502xCacheCtlBase, kPp502xCacheCtlSize, pp502x_cache_ctl_);
  register_real(kPp502xSocGpioBase, kPp502xSocGpioSize, soc_gpio_);
  register_real(kPp502xGap2Base, kPp502xGap2Size, pp502x_vector_);
  register_real(kHw700Base, kGpioBase - kHw700Base, hw700_);
  register_real(kGpioBase, kGpioSize, gpio_);
  register_real(kGpioBase + kGpioSize,
                (kHw700Base + kHw700Size) - (kGpioBase + kGpioSize), hw700_);
  register_raz_wi(kPeriph71StubBase, kPeriph71StubSize);
  register_raz_wi(kMmioBridge720Base, kMmioBridge720Size);
  register_raz_wi(kMmioBridgeC0Base, kMmioBridgeC0Size);
  register_real(kMmioBridgeCFBase, kMmioBridgeCFSize, cf_bridge_);
  register_real(kIdeBase, kIdeSize, ide_);
  register_real(kSocHighRegsBase, kSocHighRegsSize, soc_high_);

  // Give the GAP DMA stub a reference to the bus so it can perform real
  // memory-to-memory copies when firmware kicks a DMA channel.
  pp502x_gap_.set_bus(&bus_);

  // Allow the DevController to drive the LowWithMailbox CPU_QUEUE when
  // the CPU wakes the COP via COP_CTL, simulating COP acknowledgement.
  pp502x_dev_.set_lo_stub(&pp502x_lo_);

  // Wire SoC high regs to cache control stub so CACHE_OPERATION
  // flush/invalidate writes drive the CACHE_CTL busy/ready flag.
  soc_high_.set_cache_ctl(&pp502x_cache_ctl_);
}

bool Machine::initialize(std::string* error_message) {
  checkpoint_saw_firmware_pc_ = false;
  checkpoint_saw_runtime_ram_pc_ = false;
  checkpoint_saw_irq_asserted_ = false;
  osos_signature_portalplayer_ = false;
  osos_signature_rockbox_ = false;

  if (!config_.mmio_trace_path.empty()) {
    if (!bus_.enable_trace(config_.mmio_trace_path, config_.mmio_trace_limit,
                           error_message)) {
      return false;
    }
  } else {
    bus_.disable_trace();
  }

  LoadResult load =
      load_boot_assets(config_.rom_path, config_.firmware_path, config_.disk_path);
  if (!load.ok) {
    if (error_message != nullptr) {
      *error_message = load.message;
    }
    return false;
  }

  if (!load.assets.disk_path.empty() &&
      std::filesystem::exists(load.assets.disk_path)) {
    std::string disk_error;
    if (!ide_.attach_disk(load.assets.disk_path, &disk_error)) {
      if (error_message != nullptr) {
        *error_message = disk_error;
      }
      return false;
    }
  }

  if (!cpu_.initialize(load.assets, bus_, pp502x_cache_ctl_,
                       config_.ui_fastlane, config_.boot_entry_dram,
                       [this]() { return irq_.irq_asserted(); }, error_message)) {
    return false;
  }
  if (config_.ipodloader2_video_profile &&
      !seed_ipodloader2_video_sysinfo(&cpu_, error_message)) {
    return false;
  }
  if (config_.apple_of_5g_profile &&
      !seed_apple_of_5g_handoff(&cpu_, error_message)) {
    return false;
  }
  if (!cpu_.sync_mmap_shadow(soc_high_, error_message)) {
    return false;
  }

  firmware_fingerprint_ =
      fnv1a_64(load.assets.firmware.data(), load.assets.firmware.size());

  if (load.assets.firmware.size() >= 0x20u + 11u) {
    const u8* sig = load.assets.firmware.data() + 0x20u;
    const std::size_t sig_bytes = load.assets.firmware.size() - 0x20u;
    osos_signature_portalplayer_ = starts_with_bytes(sig, sig_bytes, "portalplayer");
    osos_signature_rockbox_ = starts_with_bytes(sig, sig_bytes, "Rockbox\1");
  }

  firmware_window_fingerprint_ = 0;
  ArmCpuState boot_cpu_state;
  std::string snapshot_error;
  if (cpu_.snapshot(&boot_cpu_state, &snapshot_error) && !boot_cpu_state.firmware.empty()) {
    firmware_window_fingerprint_ =
        fnv1a_64(boot_cpu_state.firmware.data(), boot_cpu_state.firmware.size());
  }
  initialized_ = true;
  return true;
}

CpuRunResult Machine::run_for_instructions(u32 instruction_budget) {
  CpuRunResult result;

  if (!initialized_) {
    result.ok = false;
    result.message = "machine is not initialized";
    return result;
  }

  u32 remaining = instruction_budget;
  while (remaining > 0) {
    const u32 slice = std::min(remaining, kSchedulerQuantum);
    // The descriptor lives in the guest's scratch/initialization area, but
    // its revision field is ROM-provided hardware state. Reassert it at each
    // scheduler boundary so early OF BSS clears cannot erase the handoff
    // before the lazy board selector consumes it.
    if (config_.apple_of_5g_profile &&
        !seed_apple_of_5g_handoff(&cpu_, &result.message)) {
      result.ok = false;
      return result;
    }
    if (!cpu_.sync_mmap_shadow(soc_high_, &result.message)) {
      result.ok = false;
      if (result.message.empty()) {
        result.message = "failed to sync MMAP shadow";
      }
      return result;
    }

    if (irq_.irq_asserted()) {
      checkpoint_saw_irq_asserted_ = true;
      cpu_.take_irq();
    }

    CpuRunResult slice_result = cpu_.run_instructions(slice);
    if (!slice_result.ok) {
      return slice_result;
    }

    u32 consumed = slice_result.instructions_executed;
    if (slice_result.trapped) {
      cpu_.take_exception(slice_result.trap_type);
      // Trap delivery itself consumes one deterministic scheduler unit.
      ++consumed;
      result.trapped = true;
      result.trap_type = slice_result.trap_type;
      result.message = slice_result.message;
    }

    if (consumed > slice) {
      consumed = slice;
    }

    bus_.tick(consumed);
    if (!cpu_.sync_mmap_shadow(soc_high_, &result.message)) {
      result.ok = false;
      if (result.message.empty()) {
        result.message = "failed to sync MMAP shadow";
      }
      return result;
    }

    if (irq_.irq_asserted()) {
      checkpoint_saw_irq_asserted_ = true;
      cpu_.take_irq();
    }

    const u32 now_pc = cpu_.pc();
    if (now_pc >= kFirmwareBase && now_pc < (kFirmwareBase + kFirmwareWindowSize)) {
      checkpoint_saw_firmware_pc_ = true;
    }
    if ((now_pc >= kRamBase && now_pc < (kRamBase + kRamSize)) ||
        (now_pc >= kIramBase && now_pc < (kIramBase + kIramSize))) {
      checkpoint_saw_runtime_ram_pc_ = true;
    }

    if (consumed == 0) {
      consumed = 1;
    }
    remaining -= std::min(remaining, consumed);
  }

  return result;
}

void Machine::reset() {
  checkpoint_saw_firmware_pc_ = false;
  checkpoint_saw_runtime_ram_pc_ = false;
  checkpoint_saw_irq_asserted_ = false;
  cpu_.reset_to_boot_vector();
}

BootCheckpointProgress Machine::boot_checkpoints() const {
  BootCheckpointProgress p;
  const IdeRuntimeStats ide_stats = ide_.runtime_stats();
  const Bcm2722LcdRuntimeStats lcd_stats = lcd_.runtime_stats();

  p.saw_firmware_pc = checkpoint_saw_firmware_pc_;
  p.saw_runtime_ram_pc = checkpoint_saw_runtime_ram_pc_;
  p.saw_irq_asserted = checkpoint_saw_irq_asserted_;

  p.saw_bcm_mmio = lcd_.mmio_access_count() > 0;
  p.saw_bcm_cmdparam_write = lcd_stats.bcma_cmdparam_writes > 0;
  p.saw_bcm_command_write = lcd_stats.bcma_command_writes > 0;
  p.saw_bcm_command_exec = lcd_stats.command_exec_count > 0;
  p.saw_bcm_control_poll = lcd_stats.mmio_control_reads > 0;
  p.saw_bcm_data_write = lcd_stats.mmio_data_writes > 0;
  p.saw_lcd_frame = lcd_.frame_counter() > 0;

  p.saw_ide_command = ide_stats.command_writes > 0;
  p.saw_ide_identify = ide_stats.identify_commands > 0;
  p.saw_ide_read = (ide_stats.read_commands + ide_stats.read_ext_commands) > 0;
  p.saw_ide_status_poll = ide_stats.status_reads > 16;
  p.saw_ide_mbr = ide_stats.mbr_sector_reads > 0;
  p.saw_partition_metadata =
      (ide_stats.partition_table_reads + ide_stats.partition_start_reads) > 0;
  p.saw_fs_header = ide_stats.fs_header_reads > 0;
  p.saw_deep_volume = ide_stats.deep_volume_reads > 0;
  p.saw_filesystem_mount_path =
      p.saw_ide_identify && p.saw_ide_mbr &&
      p.saw_partition_metadata && p.saw_fs_header;

  p.osos_signature_portalplayer = osos_signature_portalplayer_;
  p.osos_signature_rockbox = osos_signature_rockbox_;
  p.bootloader_main_entered_inferred = p.saw_firmware_pc;
  p.system_init_done_inferred =
      p.saw_irq_asserted || p.saw_bcm_mmio || p.saw_ide_command;
  p.lcd_init_entered_inferred =
      p.saw_bcm_control_poll || p.saw_bcm_command_write || p.saw_bcm_cmdparam_write;
  p.lcd_init_exited_inferred = p.saw_bcm_command_exec || p.saw_lcd_frame;
  p.ata_init_entered_inferred = p.saw_ide_command;
  p.ata_init_exited_inferred =
      p.saw_ide_identify || p.saw_ide_read || p.saw_ide_status_poll;
  p.ata_get_identify = p.saw_ide_identify;
  p.disk_mount_all_inferred = p.saw_filesystem_mount_path;
  p.load_firmware_inferred =
      p.saw_deep_volume && p.saw_runtime_ram_pc && p.saw_filesystem_mount_path;

  p.instructions = cpu_.executed_instructions();
  p.pc = cpu_.pc();
  p.bcm_access_count = lcd_.mmio_access_count();
  p.lcd_frames = lcd_.frame_counter();
  p.ide_command_writes = ide_stats.command_writes;
  p.ide_identify_commands = ide_stats.identify_commands;
  p.ide_read_commands = ide_stats.read_commands + ide_stats.read_ext_commands;
  p.ide_status_reads = ide_stats.status_reads;
  return p;
}

bool Machine::dump_iram(const std::filesystem::path& out_path,
                        std::string* error_message) const {
  std::vector<u8> iram;
  if (!cpu_.dump_iram(&iram, error_message)) {
    return false;
  }

  std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
  if (!out) {
    if (error_message != nullptr) {
      *error_message = "failed to open IRAM dump path: " + out_path.string();
    }
    return false;
  }

  if (!iram.empty()) {
    out.write(reinterpret_cast<const char*>(iram.data()),
              static_cast<std::streamsize>(iram.size()));
  }
  if (!out) {
    if (error_message != nullptr) {
      *error_message = "failed writing IRAM dump bytes";
    }
    return false;
  }
  return true;
}

bool Machine::save_state(const std::filesystem::path& state_path,
                         std::string* error_message) const {
  if (!initialized_) {
    if (error_message != nullptr) {
      *error_message = "machine is not initialized";
    }
    return false;
  }

  ArmCpuState cpu_state;
  if (!cpu_.snapshot(&cpu_state, error_message)) {
    return false;
  }

  const IrqControllerState irq_state = irq_.snapshot();
  const TimerBlockState timer_state = timer_.snapshot();
  const Bcm2722LcdState lcd_state = lcd_.snapshot();
  const GpioWheelState gpio_state = gpio_.snapshot();
  const IdeControllerState ide_state = ide_.snapshot();
  const Pp502xStubState pp_lo_state = pp502x_lo_.snapshot();
  const Pp502xStubState pp_dev_state = pp502x_dev_.snapshot();
  const Hw700StubState hw700_state = hw700_.snapshot();

  std::ofstream out(state_path, std::ios::binary | std::ios::trunc);
  if (!out) {
    if (error_message != nullptr) {
      *error_message = "could not open state file for write: " + state_path.string();
    }
    return false;
  }

  const u32 magic = kStateMagic;
  const u32 version = kStateVersion;
  if (!write_value(out, magic) || !write_value(out, version) ||
      !write_value(out, firmware_fingerprint_)) {
    if (error_message != nullptr) {
      *error_message = "failed writing state header";
    }
    return false;
  }

  // CPU core registers/counters.
  {
    std::vector<u8> payload;
    payload.reserve(16 * 4 + 4 + 4 + 8);
    for (u32 reg : cpu_state.regs) {
      append_u32(&payload, reg);
    }
    append_u32(&payload, cpu_state.cpsr);
    append_u32(&payload, cpu_state.spsr);
    append_u64(&payload, cpu_state.executed_instructions);
    if (!write_tlv_section(out, kSectionTagCpuCore, 0, payload, error_message)) {
      return false;
    }
  }

  // RAM (compressed).
  {
    std::vector<u8> compressed;
    if (!compress_bytes(cpu_state.ram, &compressed) ||
        !write_tlv_section(out, kSectionTagCpuRam, kSectionFlagCompressed,
                           compressed, error_message)) {
      if (error_message != nullptr && error_message->empty()) {
        *error_message = "failed writing compressed RAM section";
      }
      return false;
    }
  }

  // IRAM (compressed).
  {
    std::vector<u8> compressed;
    if (!compress_bytes(cpu_state.iram, &compressed) ||
        !write_tlv_section(out, kSectionTagCpuIram, kSectionFlagCompressed,
                           compressed, error_message)) {
      if (error_message != nullptr && error_message->empty()) {
        *error_message = "failed writing compressed IRAM section";
      }
      return false;
    }
  }

  // Firmware section is omitted when the memory snapshot still matches boot firmware.
  const u64 runtime_fw_fingerprint =
      fnv1a_64(cpu_state.firmware.data(), cpu_state.firmware.size());
  if (runtime_fw_fingerprint != firmware_window_fingerprint_) {
    std::vector<u8> compressed;
    if (!compress_bytes(cpu_state.firmware, &compressed) ||
        !write_tlv_section(out, kSectionTagCpuFirmware, kSectionFlagCompressed,
                           compressed, error_message)) {
      if (error_message != nullptr && error_message->empty()) {
        *error_message = "failed writing compressed firmware section";
      }
      return false;
    }
  }

  {
    std::vector<u8> payload;
    append_u32(&payload, irq_state.pending_lo);
    append_u32(&payload, irq_state.cpu_en_lo);
    append_u32(&payload, irq_state.pending_hi);
    append_u32(&payload, irq_state.cpu_en_hi);
    if (!write_tlv_section(out, kSectionTagIrq, 0, payload, error_message)) {
      return false;
    }
  }

  {
    std::vector<u8> payload;
    append_u32(&payload, timer_state.counter0);
    append_u32(&payload, timer_state.compare0);
    append_u32(&payload, timer_state.control0);
    append_u32(&payload, timer_state.counter1);
    append_u32(&payload, timer_state.compare1);
    append_u32(&payload, timer_state.control1);
    append_u32(&payload, timer_state.usec_counter);
    append_u32(&payload, timer_state.ticks_per_instruction);
    if (!write_tlv_section(out, kSectionTagTimer, 0, payload, error_message)) {
      return false;
    }
  }

  {
    std::vector<u8> payload;
    append_u32(&payload, lcd_state.wr_addr);
    append_u32(&payload, lcd_state.rd_addr);
    append_u32(&payload, lcd_state.control);
    append_u32(&payload, lcd_state.alt_control);
    append_u32(&payload, lcd_state.data_latch);
    append_u32(&payload, lcd_state.command_reg);
    append_u32(&payload, lcd_state.command_busy_reads);
    append_u64(&payload, lcd_state.frame_counter);
    append_vector(&payload, lcd_state.framebuffer_rgba);
    append_vector(&payload, lcd_state.cmdparam_bytes);
    append_u64(&payload, static_cast<u64>(lcd_state.bcma_words.size()));
    for (const auto& kv : lcd_state.bcma_words) {
      append_u32(&payload, kv.first);
      append_u32(&payload, kv.second);
    }
    if (!write_tlv_section(out, kSectionTagLcd, 0, payload, error_message)) {
      return false;
    }
  }

  {
    std::vector<u8> payload;
    append_u32(&payload, gpio_state.buttons);
    append_u32(&payload, gpio_state.wheel_value);
    append_u32(&payload, gpio_state.touched);
    append_u32(&payload, gpio_state.sequence);
    append_u32(&payload, gpio_state.gpio_out);
    append_u32(&payload, gpio_state.c020);
    append_u32(&payload, gpio_state.c02c);
    append_u32(&payload, gpio_state.c030);
    append_u32(&payload, gpio_state.c100);
    append_u32(&payload, gpio_state.c104);
    append_vector(&payload, gpio_state.packet_queue);
    if (!write_tlv_section(out, kSectionTagGpio, 0, payload, error_message)) {
      return false;
    }
  }

  {
    std::vector<u8> payload;
    payload.push_back(ide_state.error);
    payload.push_back(ide_state.features);
    payload.push_back(ide_state.sector_count_lo);
    payload.push_back(ide_state.sector_count_hi);
    payload.push_back(ide_state.lba_low_lo);
    payload.push_back(ide_state.lba_low_hi);
    payload.push_back(ide_state.lba_mid_lo);
    payload.push_back(ide_state.lba_mid_hi);
    payload.push_back(ide_state.lba_high_lo);
    payload.push_back(ide_state.lba_high_hi);
    payload.push_back(ide_state.drive_head);
    payload.push_back(ide_state.device_control);
    payload.push_back(ide_state.status);
    payload.push_back(ide_state.active_command);
    payload.push_back(ide_state.write_in_progress);
    append_u32(&payload, ide_state.write_remaining_sectors);
    append_vector(&payload, ide_state.data_fifo_words);
    append_u64(&payload, ide_state.data_fifo_index);
    if (!write_tlv_section(out, kSectionTagIde, 0, payload, error_message)) {
      return false;
    }
  }

  {
    std::vector<u8> payload;
    append_vector(&payload, pp_lo_state.words);
    if (!write_tlv_section(out, kSectionTagPpLo, 0, payload, error_message)) {
      return false;
    }
  }
  {
    std::vector<u8> payload;
    append_vector(&payload, pp_dev_state.words);
    if (!write_tlv_section(out, kSectionTagPpDev, 0, payload, error_message)) {
      return false;
    }
  }
  {
    std::vector<u8> payload;
    append_u64(&payload, static_cast<u64>(hw700_state.entries.size()));
    for (const auto& e : hw700_state.entries) {
      append_u32(&payload, e.first);
      append_u32(&payload, e.second);
    }
    if (!write_tlv_section(out, kSectionTagHw700, 0, payload, error_message)) {
      return false;
    }
  }

  return true;
}

bool Machine::load_state(const std::filesystem::path& state_path,
                         std::string* error_message) {
  if (!initialized_) {
    if (error_message != nullptr) {
      *error_message = "machine is not initialized";
    }
    return false;
  }

  std::ifstream in(state_path, std::ios::binary);
  if (!in) {
    if (error_message != nullptr) {
      *error_message = "could not open state file for read: " + state_path.string();
    }
    return false;
  }

  u32 magic = 0;
  u32 version = 0;
  if (!read_value(in, &magic) || !read_value(in, &version)) {
    if (error_message != nullptr) {
      *error_message = "failed reading state header";
    }
    return false;
  }

  if (magic != kStateMagic ||
      (version < kMinStateVersion || version > kStateVersion)) {
    if (error_message != nullptr) {
      *error_message = "state file format/version mismatch (supported: " +
                       std::to_string(kMinStateVersion) + ".." +
                       std::to_string(kStateVersion) + ")";
    }
    return false;
  }

  if (version >= kFirstVersionWithFirmwareHash) {
    u64 saved_fingerprint = 0;
    if (!read_value(in, &saved_fingerprint)) {
      if (error_message != nullptr) {
        *error_message = "failed reading firmware fingerprint";
      }
      return false;
    }
    if (saved_fingerprint != firmware_fingerprint_) {
      if (error_message != nullptr) {
        *error_message =
            "firmware fingerprint mismatch: save state was taken against a "
            "different firmware image (this can corrupt RAM state)";
      }
      return false;
    }
  }

  if (version >= kFirstVersionWithTlvSections) {
    ArmCpuState current_cpu_state;
    if (!cpu_.snapshot(&current_cpu_state, error_message)) {
      return false;
    }

    ArmCpuState cpu_state;
    cpu_state.firmware = current_cpu_state.firmware;
    IrqControllerState irq_state;
    TimerBlockState timer_state;
    Bcm2722LcdState lcd_state;
    GpioWheelState gpio_state;
    IdeControllerState ide_state;
    Pp502xStubState pp_lo_state;
    Pp502xStubState pp_dev_state;
    Hw700StubState hw700_state;

    bool have_cpu_core = false;
    bool have_ram = false;
    bool have_iram = false;
    bool have_irq = false;
    bool have_timer = false;
    bool have_lcd = false;
    bool have_gpio = false;
    bool have_ide = false;
    bool have_pp_lo = false;
    bool have_pp_dev = false;
    bool have_hw700 = false;

    while (true) {
      TlvSectionHeader section_header;
      bool at_eof = false;
      if (!read_tlv_section_header(in, &section_header, &at_eof)) {
        if (error_message != nullptr) {
          *error_message = "failed reading TLV section header";
        }
        return false;
      }
      if (at_eof) {
        break;
      }
      if (section_header.payload_size > kMaxTlvSectionBytes) {
        if (error_message != nullptr) {
          *error_message = "save state section too large";
        }
        return false;
      }

      std::vector<u8> payload(
          static_cast<std::size_t>(section_header.payload_size), 0);
      if (!payload.empty()) {
        in.read(reinterpret_cast<char*>(payload.data()),
                static_cast<std::streamsize>(payload.size()));
      }
      if (!in) {
        if (error_message != nullptr) {
          *error_message = "failed reading TLV section payload";
        }
        return false;
      }
      if (crc32_bytes(payload) != section_header.crc32) {
        if (error_message != nullptr) {
          *error_message = "save state section CRC mismatch";
        }
        return false;
      }

      std::vector<u8> decompressed;
      const std::vector<u8>* section = &payload;
      if ((section_header.flags & kSectionFlagCompressed) != 0) {
        if (!decompress_bytes(payload, &decompressed)) {
          if (error_message != nullptr) {
            *error_message = "failed to decompress state section";
          }
          return false;
        }
        section = &decompressed;
      }

      std::size_t cursor = 0;
      switch (section_header.tag) {
      case kSectionTagCpuCore: {
        for (u32& reg : cpu_state.regs) {
          if (!read_u32_bytes(*section, &cursor, &reg)) {
            if (error_message != nullptr) {
              *error_message = "failed parsing CPU core section";
            }
            return false;
          }
        }
        if (!read_u32_bytes(*section, &cursor, &cpu_state.cpsr) ||
            !read_u32_bytes(*section, &cursor, &cpu_state.spsr) ||
            !read_u64_bytes(*section, &cursor, &cpu_state.executed_instructions) ||
            cursor != section->size()) {
          if (error_message != nullptr) {
            *error_message = "failed parsing CPU core section";
          }
          return false;
        }
        have_cpu_core = true;
        break;
      }
      case kSectionTagCpuRam:
        if (section->size() != kRamSize) {
          if (error_message != nullptr) {
            *error_message = "RAM section size mismatch";
          }
          return false;
        }
        cpu_state.ram.assign(section->begin(), section->end());
        have_ram = true;
        break;
      case kSectionTagCpuIram:
        if (section->size() != kIramSize) {
          if (error_message != nullptr) {
            *error_message = "IRAM section size mismatch";
          }
          return false;
        }
        cpu_state.iram.assign(section->begin(), section->end());
        have_iram = true;
        break;
      case kSectionTagCpuFirmware:
        if (section->size() > kFirmwareWindowSize) {
          if (error_message != nullptr) {
            *error_message = "firmware section exceeds firmware window";
          }
          return false;
        }
        cpu_state.firmware.assign(section->begin(), section->end());
        break;
      case kSectionTagIrq:
        if (!read_u32_bytes(*section, &cursor, &irq_state.pending_lo) ||
            !read_u32_bytes(*section, &cursor, &irq_state.cpu_en_lo) ||
            !read_u32_bytes(*section, &cursor, &irq_state.pending_hi) ||
            !read_u32_bytes(*section, &cursor, &irq_state.cpu_en_hi) ||
            cursor != section->size()) {
          if (error_message != nullptr) {
            *error_message = "failed parsing IRQ section";
          }
          return false;
        }
        have_irq = true;
        break;
      case kSectionTagTimer:
        if (!read_u32_bytes(*section, &cursor, &timer_state.counter0) ||
            !read_u32_bytes(*section, &cursor, &timer_state.compare0) ||
            !read_u32_bytes(*section, &cursor, &timer_state.control0) ||
            !read_u32_bytes(*section, &cursor, &timer_state.counter1) ||
            !read_u32_bytes(*section, &cursor, &timer_state.compare1) ||
            !read_u32_bytes(*section, &cursor, &timer_state.control1) ||
            !read_u32_bytes(*section, &cursor, &timer_state.usec_counter) ||
            !read_u32_bytes(*section, &cursor, &timer_state.ticks_per_instruction) ||
            cursor != section->size()) {
          if (error_message != nullptr) {
            *error_message = "failed parsing timer section";
          }
          return false;
        }
        have_timer = true;
        break;
      case kSectionTagLcd: {
        if (!read_u32_bytes(*section, &cursor, &lcd_state.wr_addr) ||
            !read_u32_bytes(*section, &cursor, &lcd_state.rd_addr) ||
            !read_u32_bytes(*section, &cursor, &lcd_state.control) ||
            !read_u32_bytes(*section, &cursor, &lcd_state.alt_control) ||
            !read_u32_bytes(*section, &cursor, &lcd_state.data_latch) ||
            !read_u32_bytes(*section, &cursor, &lcd_state.command_reg) ||
            !read_u32_bytes(*section, &cursor, &lcd_state.command_busy_reads) ||
            !read_u64_bytes(*section, &cursor, &lcd_state.frame_counter) ||
            !read_vector_bytes(*section, &cursor, &lcd_state.framebuffer_rgba,
                               static_cast<u64>(Bcm2722Lcd::kWidth) *
                                   Bcm2722Lcd::kHeight) ||
            !read_vector_bytes(*section, &cursor, &lcd_state.cmdparam_bytes,
                               static_cast<u64>(Bcm2722Lcd::kWidth) *
                                   Bcm2722Lcd::kHeight * 2u)) {
          if (error_message != nullptr) {
            *error_message = "failed parsing LCD section";
          }
          return false;
        }
        u64 bcma_count = 0;
        if (!read_u64_bytes(*section, &cursor, &bcma_count) ||
            bcma_count > 65536ull) {
          if (error_message != nullptr) {
            *error_message = "failed parsing BCM state count";
          }
          return false;
        }
        lcd_state.bcma_words.clear();
        lcd_state.bcma_words.reserve(static_cast<std::size_t>(bcma_count));
        for (u64 i = 0; i < bcma_count; ++i) {
          u32 key = 0;
          u32 value = 0;
          if (!read_u32_bytes(*section, &cursor, &key) ||
              !read_u32_bytes(*section, &cursor, &value)) {
            if (error_message != nullptr) {
              *error_message = "failed parsing BCM state entry";
            }
            return false;
          }
          lcd_state.bcma_words.push_back({key, value});
        }
        if (cursor != section->size()) {
          if (error_message != nullptr) {
            *error_message = "invalid trailing bytes in LCD section";
          }
          return false;
        }
        have_lcd = true;
        break;
      }
      case kSectionTagGpio:
        if (!read_u32_bytes(*section, &cursor, &gpio_state.buttons) ||
            !read_u32_bytes(*section, &cursor, &gpio_state.wheel_value) ||
            !read_u32_bytes(*section, &cursor, &gpio_state.touched) ||
            !read_u32_bytes(*section, &cursor, &gpio_state.sequence) ||
            !read_u32_bytes(*section, &cursor, &gpio_state.gpio_out) ||
            !read_u32_bytes(*section, &cursor, &gpio_state.c020) ||
            !read_u32_bytes(*section, &cursor, &gpio_state.c02c) ||
            !read_u32_bytes(*section, &cursor, &gpio_state.c030) ||
            !read_u32_bytes(*section, &cursor, &gpio_state.c100) ||
            !read_u32_bytes(*section, &cursor, &gpio_state.c104) ||
            !read_vector_bytes(*section, &cursor, &gpio_state.packet_queue, 65536ull) ||
            cursor != section->size()) {
          if (error_message != nullptr) {
            *error_message = "failed parsing GPIO section";
          }
          return false;
        }
        have_gpio = true;
        break;
      case kSectionTagIde:
        if (section->size() < 15) {
          if (error_message != nullptr) {
            *error_message = "IDE section too small";
          }
          return false;
        }
        ide_state.error = (*section)[cursor++];
        ide_state.features = (*section)[cursor++];
        ide_state.sector_count_lo = (*section)[cursor++];
        ide_state.sector_count_hi = (*section)[cursor++];
        ide_state.lba_low_lo = (*section)[cursor++];
        ide_state.lba_low_hi = (*section)[cursor++];
        ide_state.lba_mid_lo = (*section)[cursor++];
        ide_state.lba_mid_hi = (*section)[cursor++];
        ide_state.lba_high_lo = (*section)[cursor++];
        ide_state.lba_high_hi = (*section)[cursor++];
        ide_state.drive_head = (*section)[cursor++];
        ide_state.device_control = (*section)[cursor++];
        ide_state.status = (*section)[cursor++];
        ide_state.active_command = (*section)[cursor++];
        ide_state.write_in_progress = (*section)[cursor++];
        if (!read_u32_bytes(*section, &cursor, &ide_state.write_remaining_sectors) ||
            !read_vector_bytes(*section, &cursor, &ide_state.data_fifo_words,
                               kMaxIdeFifoWords) ||
            !read_u64_bytes(*section, &cursor, &ide_state.data_fifo_index) ||
            cursor != section->size()) {
          if (error_message != nullptr) {
            *error_message = "failed parsing IDE section";
          }
          return false;
        }
        have_ide = true;
        break;
      case kSectionTagPpLo:
        if (!read_vector_bytes(*section, &cursor, &pp_lo_state.words, kPp502xLoWordsMax) ||
            cursor != section->size()) {
          if (error_message != nullptr) {
            *error_message = "failed parsing PP low section";
          }
          return false;
        }
        have_pp_lo = true;
        break;
      case kSectionTagPpDev:
        if (!read_vector_bytes(*section, &cursor, &pp_dev_state.words, kPp502xDevWordsMax) ||
            cursor != section->size()) {
          if (error_message != nullptr) {
            *error_message = "failed parsing PP dev section";
          }
          return false;
        }
        have_pp_dev = true;
        break;
      case kSectionTagHw700: {
        u64 entry_count = 0;
        if (!read_u64_bytes(*section, &cursor, &entry_count) ||
            entry_count > kMaxHw700Entries) {
          if (error_message != nullptr) {
            *error_message = "failed parsing Hw700 section count";
          }
          return false;
        }
        hw700_state.entries.clear();
        hw700_state.entries.reserve(static_cast<std::size_t>(entry_count));
        for (u64 i = 0; i < entry_count; ++i) {
          u32 offset = 0;
          u32 value = 0;
          if (!read_u32_bytes(*section, &cursor, &offset) ||
              !read_u32_bytes(*section, &cursor, &value)) {
            if (error_message != nullptr) {
              *error_message = "failed parsing Hw700 entry";
            }
            return false;
          }
          hw700_state.entries.push_back({offset, value});
        }
        if (cursor != section->size()) {
          if (error_message != nullptr) {
            *error_message = "invalid trailing bytes in Hw700 section";
          }
          return false;
        }
        have_hw700 = true;
        break;
      }
      default:
        // Unknown section: skip by design for forward compatibility.
        break;
      }
    }

    if (!have_cpu_core || !have_ram || !have_iram || !have_irq || !have_timer ||
        !have_lcd || !have_gpio || !have_ide || !have_pp_lo || !have_pp_dev ||
        !have_hw700) {
      if (error_message != nullptr) {
        *error_message = "state missing one or more required sections";
      }
      return false;
    }
    if (pp_lo_state.words.size() != static_cast<std::size_t>(kPp502xLoWordsMax) ||
        pp_dev_state.words.size() != static_cast<std::size_t>(kPp502xDevWordsMax)) {
      if (error_message != nullptr) {
        *error_message = "PP502x stub state size mismatch";
      }
      return false;
    }
    if (cpu_state.firmware.size() != current_cpu_state.firmware.size()) {
      // If firmware section is omitted or stale-size, keep currently loaded firmware window.
      cpu_state.firmware = current_cpu_state.firmware;
    }

    if (!cpu_.restore(cpu_state, error_message)) {
      return false;
    }

    irq_.restore(irq_state);
    timer_.restore(timer_state);
    lcd_.restore(lcd_state);
    gpio_.restore(gpio_state);
    ide_.restore(ide_state);
    pp502x_lo_.restore(pp_lo_state);
    pp502x_dev_.restore(pp_dev_state);
    hw700_.restore(hw700_state);
    return true;
  }

  if (error_message != nullptr) {
    *error_message = "state version parser invariant violated";
  }
  return false;
}

} // namespace ipodemu
