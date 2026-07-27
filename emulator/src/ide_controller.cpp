#include "ipodemu/ide_controller.h"

#include "ipodemu/irq_controller.h"

#include <array>
#include <cstddef>
#include <limits>
#include <string_view>

namespace ipodemu {
namespace {
constexpr u32 kIdeIrqLine = 23;
constexpr u8 kStatusBusy = 0x80;
constexpr u8 kStatusDataRequest = 0x08;
constexpr u8 kStatusReady = 0x40;
constexpr u8 kStatusError = 0x01;

constexpr u8 kCmdReadSectors = 0x20;
constexpr u8 kCmdReadSectorsExt = 0x24;
constexpr u8 kCmdWriteSectors = 0x30;
constexpr u8 kCmdWriteSectorsExt = 0x34;
constexpr u8 kCmdReadVerifySectors = 0x40;
constexpr u8 kCmdStandbyImmediate = 0xE0;
constexpr u8 kCmdIdleImmediate = 0xE1;
constexpr u8 kCmdFlushCache = 0xE7;
constexpr u8 kCmdSetFeatures = 0xEF;
constexpr u8 kCmdReadMultiple = 0xC4;
constexpr u8 kCmdReadMultipleExt = 0x29;
constexpr u8 kCmdWriteMultiple = 0xC5;
constexpr u8 kCmdWriteMultipleExt = 0x39;
constexpr u8 kCmdSetMultipleMode = 0xC6;
constexpr u8 kCmdIdentifyDevice = 0xEC;

constexpr u8 kDeviceControlHob = 0x80;
constexpr u8 kDeviceControlNien = 0x02;
constexpr u8 kDeviceControlSrst = 0x04;
constexpr u32 kMaxBufferedWriteSectors = 4096;
constexpr u32 kSecTiming0Off = 0x400u;
constexpr u32 kSecTiming1Off = 0x404u;
constexpr u32 kSecTiming2Off = 0x408u;
constexpr u32 kSecTiming3Off = 0x40Cu;
constexpr u32 kSecStatusOff = 0x410u;

/*
 * PP5022 ATA bridge native register layout (Rockbox pp5020.h):
 *   0x028 = IDE0_CFG bridge configuration (not an ATA task-file register)
 *   0x1E0 = DATA (16-bit word)
 *   0x1E4 = ERROR / FEATURES
 *   0x1E8 = NSECTOR (sector count)
 *   0x1EC = SECTOR  (LBA_LOW)
 *   0x1F0 = LCYL    (LBA_MID)
 *   0x1F4 = HCYL    (LBA_HIGH)
 *   0x1F8 = SELECT  (device/head)
 *   0x1FC = STATUS / COMMAND
 * Rockbox bootloader uses these offsets exclusively; the earlier 4-byte-stride
 * layout (0x00-0x1C) is also retained for compatibility with any other paths.
 */
constexpr u32 kPP5022BridgeCfg = 0x028u;
constexpr u32 kPP5022AltCtrl2 = 0x3F8u;  // ATA 0x3F6 alias (alt-status / device-control)
constexpr u32 kPP5022Data    = 0x1E0u;
constexpr u32 kPP5022Error   = 0x1E4u;
constexpr u32 kPP5022NSec    = 0x1E8u;
constexpr u32 kPP5022LbaLow  = 0x1ECu;
constexpr u32 kPP5022LbaMid  = 0x1F0u;
constexpr u32 kPP5022LbaHigh = 0x1F4u;
constexpr u32 kPP5022Select  = 0x1F8u;
constexpr u32 kPP5022Status  = 0x1FCu;
constexpr u32 kSecStatusReady = 0x1u;
constexpr u32 kSecStatusBusy = 0x2u;

u32 load_le32(const std::array<u8, 512>& bytes, std::size_t off) {
  return static_cast<u32>(bytes[off]) |
         (static_cast<u32>(bytes[off + 1]) << 8u) |
         (static_cast<u32>(bytes[off + 2]) << 16u) |
         (static_cast<u32>(bytes[off + 3]) << 24u);
}

u32 load_be32(const std::array<u8, 512>& bytes, std::size_t off) {
  return (static_cast<u32>(bytes[off]) << 24u) |
         (static_cast<u32>(bytes[off + 1]) << 16u) |
         (static_cast<u32>(bytes[off + 2]) << 8u) |
         static_cast<u32>(bytes[off + 3]);
}

u16 load_be16(const std::array<u8, 512>& bytes, std::size_t off) {
  return static_cast<u16>((static_cast<u16>(bytes[off]) << 8u) |
                          static_cast<u16>(bytes[off + 1]));
}

void set_identify_ascii(std::vector<u16>* words,
                        std::size_t base_word,
                        std::size_t word_count,
                        std::string_view text) {
  if (words == nullptr) {
    return;
  }

  for (std::size_t i = 0; i < word_count; ++i) {
    char c0 = ' ';
    char c1 = ' ';
    const std::size_t off = i * 2;
    if (off < text.size()) {
      c0 = text[off];
    }
    if (off + 1 < text.size()) {
      c1 = text[off + 1];
    }
    (*words)[base_word + i] = static_cast<u16>(static_cast<u8>(c0)) |
                              (static_cast<u16>(static_cast<u8>(c1)) << 8u);
  }
}
} // namespace

IdeController::IdeController(IrqController& irq) : irq_(irq) {}

bool IdeController::attach_disk(const std::filesystem::path& disk_path,
                                std::string* error_message) {
  if (disk_path.empty() || !std::filesystem::exists(disk_path)) {
    if (error_message != nullptr) {
      *error_message = "disk image missing: " + disk_path.string();
    }
    return false;
  }

  std::error_code ec;
  const auto bytes = std::filesystem::file_size(disk_path, ec);
  if (ec) {
    if (error_message != nullptr) {
      *error_message = "could not stat disk image: " + disk_path.string();
    }
    return false;
  }

  disk_path_ = disk_path;
  disk_size_bytes_ = bytes;
  disk_stream_.close();
  disk_stream_.clear();
  disk_stream_.open(disk_path_, std::ios::binary | std::ios::in | std::ios::out);
  if (!disk_stream_) {
    disk_stream_.clear();
    disk_stream_.open(disk_path_, std::ios::binary | std::ios::in);
  }
  if (!disk_stream_) {
    if (error_message != nullptr) {
      *error_message = "could not open disk image: " + disk_path.string();
    }
    disk_path_.clear();
    disk_size_bytes_ = 0;
    return false;
  }

  scan_partition_starts_from_mbr();
  return true;
}

bool IdeController::hob_enabled() const {
  return (device_control_ & kDeviceControlHob) != 0;
}

u64 IdeController::current_lba(bool lba48) const {
  if (lba48) {
    const u64 high24 = (static_cast<u64>(lba_high_[1]) << 16u) |
                       (static_cast<u64>(lba_mid_[1]) << 8u) |
                       static_cast<u64>(lba_low_[1]);
    const u64 low24 = (static_cast<u64>(lba_high_[0]) << 16u) |
                      (static_cast<u64>(lba_mid_[0]) << 8u) |
                      static_cast<u64>(lba_low_[0]);
    return (high24 << 24u) | low24;
  }

  return (static_cast<u64>(drive_head_ & 0x0Fu) << 24u) |
         (static_cast<u64>(lba_high_[0]) << 16u) |
         (static_cast<u64>(lba_mid_[0]) << 8u) |
         static_cast<u64>(lba_low_[0]);
}

u32 IdeController::current_sector_count(bool lba48) const {
  if (lba48) {
    const u32 count = (static_cast<u32>(sector_count_[1]) << 8u) |
                      static_cast<u32>(sector_count_[0]);
    return count == 0 ? 65536u : count;
  }

  const u32 count = sector_count_[0];
  return count == 0 ? 256u : count;
}

bool IdeController::load_lba_sector(u32 lba, std::array<u8, 512>& out_sector) {
  if (!disk_stream_.is_open()) {
    return false;
  }

  const u64 offset = static_cast<u64>(lba) * 512ULL;
  if (offset + out_sector.size() > disk_size_bytes_) {
    return false;
  }

  disk_stream_.clear();
  disk_stream_.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
  if (!disk_stream_) {
    return false;
  }

  disk_stream_.read(reinterpret_cast<char*>(out_sector.data()),
                    static_cast<std::streamsize>(out_sector.size()));
  return disk_stream_.gcount() == static_cast<std::streamsize>(out_sector.size());
}

bool IdeController::store_lba_sector(u32 lba, const std::array<u8, 512>& sector) {
  if (!disk_stream_.is_open()) {
    return false;
  }

  const u64 offset = static_cast<u64>(lba) * 512ULL;
  if (offset + sector.size() > disk_size_bytes_) {
    return false;
  }

  disk_stream_.clear();
  disk_stream_.seekp(static_cast<std::streamoff>(offset), std::ios::beg);
  if (!disk_stream_) {
    return false;
  }

  disk_stream_.write(reinterpret_cast<const char*>(sector.data()),
                     static_cast<std::streamsize>(sector.size()));
  if (!disk_stream_) {
    return false;
  }
  disk_stream_.flush();
  return static_cast<bool>(disk_stream_);
}

void IdeController::reopen_disk_stream_if_needed() {
  if (disk_path_.empty()) {
    disk_stream_.close();
    return;
  }
  if (disk_stream_.is_open()) {
    return;
  }

  disk_stream_.clear();
  disk_stream_.open(disk_path_, std::ios::binary | std::ios::in | std::ios::out);
  if (!disk_stream_) {
    disk_stream_.clear();
    disk_stream_.open(disk_path_, std::ios::binary | std::ios::in);
  }
}

void IdeController::complete_command_success() {
  error_ = 0;
  status_ = kStatusReady;
  raise_irq_if_enabled();
}

void IdeController::raise_irq_if_enabled() {
  if ((device_control_ & kDeviceControlNien) == 0u) {
    irq_.raise(kIdeIrqLine);
  }
}

void IdeController::apply_device_control(u8 value) {
  const bool prev_srst = (device_control_ & kDeviceControlSrst) != 0u;
  const bool next_srst = (value & kDeviceControlSrst) != 0u;
  device_control_ = value;

  if (next_srst) {
    ata_reset_asserted_ = true;
    ata_busy_ticks_ = 16u;
    status_ = kStatusBusy;
    error_ = 0;
    active_command_ = 0;
    write_in_progress_ = false;
    write_remaining_sectors_ = 0;
    data_fifo_words_.clear();
    data_fifo_index_ = 0;
    irq_.clear(kIdeIrqLine);
    return;
  }

  if (prev_srst && !next_srst) {
    ata_reset_asserted_ = false;
    ata_busy_ticks_ = 16u;
    status_ = kStatusBusy;
    error_ = 0;
    active_command_ = 0;
    features_ = 0;
    sector_count_[0] = 1;
    sector_count_[1] = 0;
    lba_low_[0] = 0;
    lba_low_[1] = 0;
    lba_mid_[0] = 0;
    lba_mid_[1] = 0;
    lba_high_[0] = 0;
    lba_high_[1] = 0;
    drive_head_ = 0xE0;
    write_in_progress_ = false;
    write_remaining_sectors_ = 0;
    data_fifo_words_.clear();
    data_fifo_index_ = 0;
    return;
  }

  if ((device_control_ & kDeviceControlNien) != 0u) {
    irq_.clear(kIdeIrqLine);
  }
}

void IdeController::scan_partition_starts_from_mbr() {
  partition_starts_.clear();
  if (disk_size_bytes_ < 512) {
    return;
  }

  std::array<u8, 512> sector0 = {};
  if (!load_lba_sector(0, sector0)) {
    return;
  }

  // Apple Partition Map: Driver Descriptor Record holds 'ER' (0x4552) at byte 0
  // and block 1+ holds partition map entries beginning with 'PM' (0x504D).
  // Rockbox ipodvideo firmware + Apple OF both expect this layout.
  if (load_be16(sector0, 0) == 0x4552u) {
    std::array<u8, 512> map_entry = {};
    u32 map_entries = 0;
    if (load_lba_sector(1, map_entry) && load_be16(map_entry, 0) == 0x504Du) {
      map_entries = load_be32(map_entry, 4);
    }
    constexpr u32 kMaxApmEntries = 64;
    if (map_entries > kMaxApmEntries) {
      map_entries = kMaxApmEntries;
    }
    for (u32 i = 0; i < map_entries; ++i) {
      const u32 map_lba = 1u + i;
      std::array<u8, 512> entry = {};
      if (!load_lba_sector(map_lba, entry)) {
        break;
      }
      if (load_be16(entry, 0) != 0x504Du) {
        continue;
      }
      const u32 start_lba = load_be32(entry, 8);
      const u32 sector_count = load_be32(entry, 12);
      if (start_lba == 0 || sector_count == 0) {
        continue;
      }
      bool already_present = false;
      for (u32 existing : partition_starts_) {
        if (existing == start_lba) {
          already_present = true;
          break;
        }
      }
      if (!already_present) {
        partition_starts_.push_back(start_lba);
      }
    }
    if (!partition_starts_.empty()) {
      return;
    }
  }

  // Fallback: DOS MBR at sector 0 (used by some synthetic Rockbox disk images).
  if (sector0[510] != 0x55 || sector0[511] != 0xAA) {
    return;
  }

  for (std::size_t i = 0; i < 4; ++i) {
    const std::size_t entry_off = 446 + (i * 16);
    const u32 start_lba = load_le32(sector0, entry_off + 8);
    const u32 sector_count = load_le32(sector0, entry_off + 12);
    if (start_lba == 0 || sector_count == 0) {
      continue;
    }
    bool already_present = false;
    for (u32 existing : partition_starts_) {
      if (existing == start_lba) {
        already_present = true;
        break;
      }
    }
    if (!already_present) {
      partition_starts_.push_back(start_lba);
    }
  }
}

void IdeController::record_read_lba(u32 lba) {
  if (lba == 0) {
    ++mbr_sector_reads_;
  }
  if (lba >= 1 && lba <= 63) {
    ++partition_table_reads_;
  }

  bool matched_partition = false;
  for (u32 part_start : partition_starts_) {
    if (lba == part_start) {
      ++partition_start_reads_;
      matched_partition = true;
    }
    if (lba == part_start + 2u) {
      ++fs_header_reads_;
      matched_partition = true;
    }
    if (lba >= part_start + 0x200u) {
      ++deep_volume_reads_;
      matched_partition = true;
    }
  }

  // Fall back when no usable partition table exists in the supplied disk image.
  if (!matched_partition && partition_starts_.empty() && lba >= 2048u) {
    ++deep_volume_reads_;
  }
}

void IdeController::begin_read_sector_command(bool lba48) {
  reopen_disk_stream_if_needed();
  status_ = kStatusBusy;
  error_ = 0;

  data_fifo_words_.clear();
  data_fifo_index_ = 0;

  const u64 base_lba = current_lba(lba48);
  const u32 sectors_to_read = current_sector_count(lba48);
  sectors_read_ += sectors_to_read;
  if (sectors_to_read > 0) {
    const u64 last_lba = base_lba + sectors_to_read - 1;
    if (last_lba > max_read_lba_) {
      max_read_lba_ = last_lba;
    }
  }
  data_fifo_words_.reserve(static_cast<std::size_t>(sectors_to_read) * 256u);

  for (u32 sector_index = 0; sector_index < sectors_to_read; ++sector_index) {
    const u64 sector_lba = base_lba + sector_index;
    if (sector_lba > static_cast<u64>(std::numeric_limits<u32>::max())) {
      data_fifo_words_.clear();
      data_fifo_index_ = 0;
      status_ = kStatusReady | kStatusError;
      error_ = 0x04;
      return;
    }

    std::array<u8, 512> sector = {};
    if (!load_lba_sector(static_cast<u32>(sector_lba), sector)) {
      data_fifo_words_.clear();
      data_fifo_index_ = 0;
      status_ = kStatusReady | kStatusError;
      error_ = 0x04;
      return;
    }

    record_read_lba(static_cast<u32>(sector_lba));

    for (std::size_t i = 0; i < sector.size(); i += 2) {
      const u16 word = static_cast<u16>(sector[i]) |
                       (static_cast<u16>(sector[i + 1]) << 8U);
      data_fifo_words_.push_back(word);
    }
  }

  sector_count_[0] = 0;
  sector_count_[1] = 0;
  status_ = kStatusReady | kStatusDataRequest;
  raise_irq_if_enabled();
}

void IdeController::begin_write_sector_command(bool lba48) {
  reopen_disk_stream_if_needed();
  status_ = kStatusBusy;
  error_ = 0;

  const u32 sectors = current_sector_count(lba48);
  if (sectors > kMaxBufferedWriteSectors) {
    status_ = kStatusReady | kStatusError;
    error_ = 0x04;
    return;
  }

  data_fifo_words_.clear();
  data_fifo_index_ = 0;
  active_command_ = lba48 ? kCmdWriteSectorsExt : kCmdWriteSectors;
  write_in_progress_ = true;
  write_remaining_sectors_ = sectors;
  status_ = kStatusReady | kStatusDataRequest;
}

bool IdeController::flush_write_fifo_to_disk() {
  if (!write_in_progress_) {
    return true;
  }

  const u64 required_words = static_cast<u64>(write_remaining_sectors_) * 256u;
  if (data_fifo_words_.size() < required_words) {
    return false;
  }

  const bool lba48 = active_command_ == kCmdWriteSectorsExt;
  const u64 base_lba = current_lba(lba48);
  for (u32 sector_index = 0; sector_index < write_remaining_sectors_; ++sector_index) {
    const u64 sector_lba = base_lba + sector_index;
    if (sector_lba > static_cast<u64>(std::numeric_limits<u32>::max())) {
      status_ = kStatusReady | kStatusError;
      error_ = 0x04;
      write_in_progress_ = false;
      data_fifo_words_.clear();
      return true;
    }

    std::array<u8, 512> sector = {};
    const std::size_t base_word = static_cast<std::size_t>(sector_index) * 256u;
    for (std::size_t i = 0; i < 256; ++i) {
      const u16 word = data_fifo_words_[base_word + i];
      sector[i * 2] = static_cast<u8>(word & 0xFFu);
      sector[i * 2 + 1] = static_cast<u8>((word >> 8u) & 0xFFu);
    }

    if (!store_lba_sector(static_cast<u32>(sector_lba), sector)) {
      status_ = kStatusReady | kStatusError;
      error_ = 0x04;
      write_in_progress_ = false;
      data_fifo_words_.clear();
      return true;
    }
  }

  write_in_progress_ = false;
  write_remaining_sectors_ = 0;
  data_fifo_words_.clear();
  data_fifo_index_ = 0;
  sector_count_[0] = 0;
  sector_count_[1] = 0;
  complete_command_success();
  return true;
}

void IdeController::begin_identify_command() {
  error_ = 0;
  write_in_progress_ = false;
  write_remaining_sectors_ = 0;
  data_fifo_words_.assign(256, 0);
  data_fifo_index_ = 0;

  // Roughly iPod Video-era 1.8" CE-ATA profile.
  data_fifo_words_[0] = 0x0040;
  data_fifo_words_[1] = 16383;      // logical cylinders
  data_fifo_words_[3] = 16;         // logical heads
  data_fifo_words_[6] = 63;         // sectors/track
  data_fifo_words_[47] = 0x8010;    // max multi-sector transfer: 16
  data_fifo_words_[49] = 0x0300;    // DMA + LBA supported
  data_fifo_words_[53] = 0x0007;    // words 54-58, 64-70, 88 valid
  data_fifo_words_[63] = 0x0007;    // MWDMA modes 0-2 supported
  data_fifo_words_[80] = (1u << 6); // ATA/ATAPI-6
  data_fifo_words_[82] = (1u << 14) | (1u << 5); // NOP + write cache
  data_fifo_words_[83] = (1u << 10);             // LBA48 supported
  data_fifo_words_[85] = data_fifo_words_[82];
  data_fifo_words_[86] = data_fifo_words_[83];
  data_fifo_words_[88] = 0x007F; // UDMA support bits (0-6), conservative enable
  data_fifo_words_[93] = 0x4000; // hardware reset result valid

  u32 sectors = 8192;
  if (!disk_path_.empty() && disk_size_bytes_ >= 512) {
    sectors = static_cast<u32>(disk_size_bytes_ / 512);
    if (sectors == 0) {
      sectors = 8192;
    }
  }
  data_fifo_words_[60] = static_cast<u16>(sectors & 0xFFFF);
  data_fifo_words_[61] = static_cast<u16>((sectors >> 16) & 0xFFFF);

  const u64 sectors64 = disk_size_bytes_ / 512ull;
  data_fifo_words_[100] = static_cast<u16>(sectors64 & 0xFFFFull);
  data_fifo_words_[101] = static_cast<u16>((sectors64 >> 16ull) & 0xFFFFull);
  data_fifo_words_[102] = static_cast<u16>((sectors64 >> 32ull) & 0xFFFFull);
  data_fifo_words_[103] = static_cast<u16>((sectors64 >> 48ull) & 0xFFFFull);

  set_identify_ascii(&data_fifo_words_, 10, 10, "IPODEMU000000000001");
  set_identify_ascii(&data_fifo_words_, 23, 4, "1A0A");
  set_identify_ascii(&data_fifo_words_, 27, 20, "TOSHIBA MK3008GAL");

  sector_count_[0] = 0;
  sector_count_[1] = 0;
  status_ = kStatusReady | kStatusDataRequest;
  raise_irq_if_enabled();
}

u32 IdeController::read32(u32 addr) {
  const std::size_t bank = hob_enabled() ? 1u : 0u;
  switch (addr) {
  case 0x00:
    ++data_reads_;
    if (data_fifo_index_ < data_fifo_words_.size()) {
      const u16 word = data_fifo_words_[data_fifo_index_++];
      if (data_fifo_index_ >= data_fifo_words_.size() && !write_in_progress_) {
        status_ = kStatusReady;
      }
      return word;
    }
    return 0;
  case 0x04:
    return error_;
  case 0x08:
    return sector_count_[bank];
  case 0x0C:
    return lba_low_[bank];
  case 0x10:
    return lba_mid_[bank];
  case 0x14:
    return lba_high_[bank];
  case 0x18:
    return drive_head_;
  case 0x1C:
    ++status_reads_;
    irq_.clear(kIdeIrqLine);
    return status_;
  case 0x20:
    return device_control_;
  case kSecTiming0Off:
    return secondary_timing_regs_[0];
  case kSecTiming1Off:
    return secondary_timing_regs_[1];
  case kSecTiming2Off:
    return secondary_timing_regs_[2];
  case kSecTiming3Off:
    return secondary_timing_regs_[3];
  case kSecStatusOff:
    if (secondary_busy_ticks_ == 0u) {
      secondary_status_runtime_ |= kSecStatusReady;
      secondary_status_runtime_ &= ~kSecStatusBusy;
    } else {
      secondary_status_runtime_ &= ~kSecStatusReady;
      secondary_status_runtime_ |= kSecStatusBusy;
    }
    return secondary_timing_regs_[4] | secondary_status_runtime_;

  // PP5022 native ATA register layout (Rockbox ata-pp5020.c)
  case kPP5022BridgeCfg:
    return bridge_config_;
  case kPP5022AltCtrl2:
    // Alt-status: same as status but doesn't clear interrupt
    return status_;
  case kPP5022Data:
    ++data_reads_;
    if (data_fifo_index_ < data_fifo_words_.size()) {
      const u16 word = data_fifo_words_[data_fifo_index_++];
      if (data_fifo_index_ >= data_fifo_words_.size() && !write_in_progress_) {
        status_ = kStatusReady;
      }
      return word;
    }
    return 0;
  case kPP5022Error:
    return error_;
  case kPP5022NSec:
    return sector_count_[bank];
  case kPP5022LbaLow:
    return lba_low_[bank];
  case kPP5022LbaMid:
    return lba_mid_[bank];
  case kPP5022LbaHigh:
    return lba_high_[bank];
  case kPP5022Select:
    return drive_head_;
  case kPP5022Status:
    ++status_reads_;
    irq_.clear(kIdeIrqLine);
    return status_;

  default:
    return 0;
  }
}

void IdeController::write32(u32 addr, u32 value) {
  const std::size_t bank = hob_enabled() ? 1u : 0u;
  switch (addr) {
  case 0x00:
    if (write_in_progress_) {
      data_fifo_words_.push_back(static_cast<u16>(value & 0xFFFFu));
      const u64 expected_words = static_cast<u64>(write_remaining_sectors_) * 256u;
      if (data_fifo_words_.size() >= expected_words) {
        flush_write_fifo_to_disk();
      }
    }
    break;
  case 0x04:
    features_ = static_cast<u8>(value & 0xFFU);
    break;
  case 0x08:
    sector_count_[bank] = static_cast<u8>(value & 0xFFU);
    break;
  case 0x0C:
    lba_low_[bank] = static_cast<u8>(value & 0xFFU);
    break;
  case 0x10:
    lba_mid_[bank] = static_cast<u8>(value & 0xFFU);
    break;
  case 0x14:
    lba_high_[bank] = static_cast<u8>(value & 0xFFU);
    break;
  case 0x18:
    drive_head_ = static_cast<u8>(value & 0xFFU);
    break;
  case 0x20:
    apply_device_control(static_cast<u8>(value & 0xFFU));
    break;
  case kSecTiming0Off:
    secondary_timing_regs_[0] = value;
    secondary_busy_ticks_ = 16u;
    secondary_status_runtime_ &= ~kSecStatusReady;
    secondary_status_runtime_ |= kSecStatusBusy;
    break;
  case kSecTiming1Off:
    secondary_timing_regs_[1] = value;
    secondary_busy_ticks_ = 16u;
    secondary_status_runtime_ &= ~kSecStatusReady;
    secondary_status_runtime_ |= kSecStatusBusy;
    break;
  case kSecTiming2Off:
    secondary_timing_regs_[2] = value;
    secondary_busy_ticks_ = 16u;
    secondary_status_runtime_ &= ~kSecStatusReady;
    secondary_status_runtime_ |= kSecStatusBusy;
    break;
  case kSecTiming3Off:
    secondary_timing_regs_[3] = value;
    secondary_busy_ticks_ = 16u;
    secondary_status_runtime_ &= ~kSecStatusReady;
    secondary_status_runtime_ |= kSecStatusBusy;
    break;
  case kSecStatusOff:
    secondary_timing_regs_[4] = value;
    // Firmware usually writes zero here as an acknowledge.
    if ((value & kSecStatusBusy) == 0u) {
      secondary_busy_ticks_ = 0u;
      secondary_status_runtime_ |= kSecStatusReady;
      secondary_status_runtime_ &= ~kSecStatusBusy;
    }
    break;
  case 0x1C: {
    const u8 command = static_cast<u8>(value & 0xFFU);
    if (ata_reset_asserted_ || ata_busy_ticks_ > 0u) {
      status_ = kStatusBusy;
      break;
    }
    ++command_writes_;
    active_command_ = command;
    if (command == 0x00) {
      status_ = kStatusReady;
      write_in_progress_ = false;
      write_remaining_sectors_ = 0;
      data_fifo_words_.clear();
      data_fifo_index_ = 0;
      break;
    }
    if (command == kCmdReadSectors || command == kCmdReadMultiple) {
      ++read_commands_;
      begin_read_sector_command(false);
      break;
    }
    if (command == kCmdReadSectorsExt || command == kCmdReadMultipleExt) {
      ++read_ext_commands_;
      begin_read_sector_command(true);
      break;
    }
    if (command == kCmdWriteSectors || command == kCmdWriteMultiple) {
      ++write_commands_;
      begin_write_sector_command(false);
      break;
    }
    if (command == kCmdWriteSectorsExt || command == kCmdWriteMultipleExt) {
      ++write_ext_commands_;
      begin_write_sector_command(true);
      break;
    }
    if (command == kCmdIdentifyDevice) {
      ++identify_commands_;
      begin_identify_command();
      break;
    }
    if (command == kCmdReadVerifySectors || command == kCmdStandbyImmediate ||
        command == kCmdIdleImmediate || command == kCmdFlushCache ||
        command == kCmdSetFeatures || command == kCmdSetMultipleMode) {
      complete_command_success();
      break;
    }

    status_ = kStatusReady | kStatusError;
    error_ = 0x04;
    break;
  }

  // PP5022 native ATA register layout
  case kPP5022BridgeCfg:
    bridge_config_ = value;
    break;
  case kPP5022AltCtrl2:
    apply_device_control(static_cast<u8>(value & 0xFFU));
    break;
  case kPP5022Data:
    if (write_in_progress_) {
      data_fifo_words_.push_back(static_cast<u16>(value & 0xFFFFu));
      const u64 expected_words = static_cast<u64>(write_remaining_sectors_) * 256u;
      if (data_fifo_words_.size() >= expected_words) {
        flush_write_fifo_to_disk();
      }
    }
    break;
  case kPP5022Error:
    features_ = static_cast<u8>(value & 0xFFU);
    break;
  case kPP5022NSec:
    sector_count_[bank] = static_cast<u8>(value & 0xFFU);
    break;
  case kPP5022LbaLow:
    lba_low_[bank] = static_cast<u8>(value & 0xFFU);
    break;
  case kPP5022LbaMid:
    lba_mid_[bank] = static_cast<u8>(value & 0xFFU);
    break;
  case kPP5022LbaHigh:
    lba_high_[bank] = static_cast<u8>(value & 0xFFU);
    break;
  case kPP5022Select:
    drive_head_ = static_cast<u8>(value & 0xFFU);
    break;
  case kPP5022Status: {
    // Write to kPP5022Status = ATA command register
    const u8 command = static_cast<u8>(value & 0xFFU);
    if (ata_reset_asserted_ || ata_busy_ticks_ > 0u) {
      status_ = kStatusBusy;
      break;
    }
    ++command_writes_;
    active_command_ = command;
    if (command == 0x00) {
      status_ = kStatusReady;
      write_in_progress_ = false;
      write_remaining_sectors_ = 0;
      data_fifo_words_.clear();
      data_fifo_index_ = 0;
      break;
    }
    if (command == kCmdReadSectors || command == kCmdReadMultiple) {
      ++read_commands_;
      begin_read_sector_command(false);
      break;
    }
    if (command == kCmdReadSectorsExt || command == kCmdReadMultipleExt) {
      ++read_ext_commands_;
      begin_read_sector_command(true);
      break;
    }
    if (command == kCmdWriteSectors || command == kCmdWriteMultiple) {
      ++write_commands_;
      begin_write_sector_command(false);
      break;
    }
    if (command == kCmdWriteSectorsExt || command == kCmdWriteMultipleExt) {
      ++write_ext_commands_;
      begin_write_sector_command(true);
      break;
    }
    if (command == kCmdIdentifyDevice) {
      ++identify_commands_;
      begin_identify_command();
      break;
    }
    if (command == kCmdReadVerifySectors || command == kCmdStandbyImmediate ||
        command == kCmdIdleImmediate || command == kCmdFlushCache ||
        command == kCmdSetFeatures || command == kCmdSetMultipleMode) {
      complete_command_success();
      break;
    }
    status_ = kStatusReady | kStatusError;
    error_ = 0x04;
    break;
  }

  default:
    break;
  }
}

void IdeController::tick(u32 cpu_instructions) {
  if (ata_busy_ticks_ > cpu_instructions) {
    ata_busy_ticks_ -= cpu_instructions;
  } else {
    ata_busy_ticks_ = 0u;
  }
  if (!ata_reset_asserted_ && ata_busy_ticks_ == 0u && status_ == kStatusBusy) {
    status_ = kStatusReady;
  }

  if (secondary_busy_ticks_ > cpu_instructions) {
    secondary_busy_ticks_ -= cpu_instructions;
  } else {
    secondary_busy_ticks_ = 0u;
  }
}

IdeControllerState IdeController::snapshot() const {
  IdeControllerState state;
  state.error = error_;
  state.features = features_;
  state.sector_count_lo = sector_count_[0];
  state.sector_count_hi = sector_count_[1];
  state.lba_low_lo = lba_low_[0];
  state.lba_low_hi = lba_low_[1];
  state.lba_mid_lo = lba_mid_[0];
  state.lba_mid_hi = lba_mid_[1];
  state.lba_high_lo = lba_high_[0];
  state.lba_high_hi = lba_high_[1];
  state.sec_timing0 = secondary_timing_regs_[0];
  state.sec_timing1 = secondary_timing_regs_[1];
  state.sec_timing2 = secondary_timing_regs_[2];
  state.sec_timing3 = secondary_timing_regs_[3];
  state.sec_status = secondary_timing_regs_[4] | secondary_status_runtime_;
  state.bridge_config = bridge_config_;
  state.drive_head = drive_head_;
  state.device_control = device_control_;
  state.status = status_;
  state.active_command = active_command_;
  state.write_in_progress = write_in_progress_ ? 1u : 0u;
  state.write_remaining_sectors = write_remaining_sectors_;
  state.data_fifo_words = data_fifo_words_;
  state.data_fifo_index = static_cast<u64>(data_fifo_index_);
  return state;
}

void IdeController::restore(const IdeControllerState& state) {
  error_ = state.error;
  features_ = state.features;
  sector_count_[0] = state.sector_count_lo;
  sector_count_[1] = state.sector_count_hi;
  lba_low_[0] = state.lba_low_lo;
  lba_low_[1] = state.lba_low_hi;
  lba_mid_[0] = state.lba_mid_lo;
  lba_mid_[1] = state.lba_mid_hi;
  lba_high_[0] = state.lba_high_lo;
  lba_high_[1] = state.lba_high_hi;
  secondary_timing_regs_[0] = state.sec_timing0;
  secondary_timing_regs_[1] = state.sec_timing1;
  secondary_timing_regs_[2] = state.sec_timing2;
  secondary_timing_regs_[3] = state.sec_timing3;
  secondary_timing_regs_[4] = state.sec_status;
  bridge_config_ = state.bridge_config;
  secondary_status_runtime_ = state.sec_status & (kSecStatusReady | kSecStatusBusy);
  secondary_busy_ticks_ = (secondary_status_runtime_ & kSecStatusBusy) != 0u ? 16u : 0u;
  drive_head_ = state.drive_head;
  device_control_ = state.device_control;
  status_ = state.status;
  active_command_ = state.active_command;
  write_in_progress_ = state.write_in_progress != 0;
  write_remaining_sectors_ = state.write_remaining_sectors;
  ata_busy_ticks_ = 0;
  ata_reset_asserted_ = false;
  data_fifo_words_ = state.data_fifo_words;
  data_fifo_index_ = static_cast<std::size_t>(state.data_fifo_index);
  if (data_fifo_index_ > data_fifo_words_.size()) {
    data_fifo_index_ = data_fifo_words_.size();
  }
  disk_stream_.close();
  disk_stream_.clear();
  if (!disk_path_.empty()) {
    disk_stream_.open(disk_path_, std::ios::binary | std::ios::in | std::ios::out);
    if (!disk_stream_) {
      disk_stream_.clear();
      disk_stream_.open(disk_path_, std::ios::binary | std::ios::in);
    }
  }
}

IdeRuntimeStats IdeController::runtime_stats() const {
  IdeRuntimeStats stats;
  stats.command_writes = command_writes_;
  stats.identify_commands = identify_commands_;
  stats.read_commands = read_commands_;
  stats.read_ext_commands = read_ext_commands_;
  stats.write_commands = write_commands_;
  stats.write_ext_commands = write_ext_commands_;
  stats.status_reads = status_reads_;
  stats.data_reads = data_reads_;
  stats.sectors_read = sectors_read_;
  stats.max_read_lba = max_read_lba_;
  stats.mbr_sector_reads = mbr_sector_reads_;
  stats.partition_table_reads = partition_table_reads_;
  stats.partition_start_reads = partition_start_reads_;
  stats.fs_header_reads = fs_header_reads_;
  stats.deep_volume_reads = deep_volume_reads_;
  return stats;
}

} // namespace ipodemu
