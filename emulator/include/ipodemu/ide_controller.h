#pragma once

#include "ipodemu/mmio_device.h"
#include "ipodemu/types.h"

#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace ipodemu {

class IrqController;

struct IdeControllerState {
  u8 error = 0;
  u8 features = 0;
  u8 sector_count_lo = 0;
  u8 sector_count_hi = 0;
  u8 lba_low_lo = 0;
  u8 lba_low_hi = 0;
  u8 lba_mid_lo = 0;
  u8 lba_mid_hi = 0;
  u8 lba_high_lo = 0;
  u8 lba_high_hi = 0;
  u32 sec_timing0 = 0;
  u32 sec_timing1 = 0;
  u32 sec_timing2 = 0;
  u32 sec_timing3 = 0;
  u32 sec_status = 0;
  u32 bridge_config = 0;
  u8 drive_head = 0;
  u8 device_control = 0;
  u8 status = 0;
  u8 active_command = 0;
  u8 write_in_progress = 0;
  u32 write_remaining_sectors = 0;
  std::vector<u16> data_fifo_words;
  u64 data_fifo_index = 0;
};

struct IdeRuntimeStats {
  u64 command_writes = 0;
  u64 identify_commands = 0;
  u64 read_commands = 0;
  u64 read_ext_commands = 0;
  u64 write_commands = 0;
  u64 write_ext_commands = 0;
  u64 status_reads = 0;
  u64 data_reads = 0;
  u64 sectors_read = 0;
  u64 max_read_lba = 0;
  u64 mbr_sector_reads = 0;
  u64 partition_table_reads = 0;
  u64 partition_start_reads = 0;
  u64 fs_header_reads = 0;
  u64 deep_volume_reads = 0;
};

class IdeController : public MmioDevice {
public:
  explicit IdeController(IrqController& irq);

  bool attach_disk(const std::filesystem::path& disk_path, std::string* error_message);

  u32 read32(u32 addr) override;
  void write32(u32 addr, u32 value) override;
  void tick(u32 cpu_instructions) override;

  IdeControllerState snapshot() const;
  void restore(const IdeControllerState& state);
  IdeRuntimeStats runtime_stats() const;

private:
  bool load_lba_sector(u32 lba, std::array<u8, 512>& out_sector);
  bool store_lba_sector(u32 lba, const std::array<u8, 512>& sector);
  void begin_read_sector_command(bool lba48);
  void begin_write_sector_command(bool lba48);
  bool flush_write_fifo_to_disk();
  void begin_identify_command();
  void scan_partition_starts_from_mbr();
  void record_read_lba(u32 lba);
  void complete_command_success();
  void raise_irq_if_enabled();
  void apply_device_control(u8 value);
  u64 current_lba(bool lba48) const;
  u32 current_sector_count(bool lba48) const;
  bool hob_enabled() const;

  void reopen_disk_stream_if_needed();

  IrqController& irq_;

  std::filesystem::path disk_path_;
  u64 disk_size_bytes_ = 0;
  std::fstream disk_stream_;

  u8 error_ = 0;
  u8 features_ = 0;
  std::array<u8, 2> sector_count_ = {1, 0};
  std::array<u8, 2> lba_low_ = {0, 0};
  std::array<u8, 2> lba_mid_ = {0, 0};
  std::array<u8, 2> lba_high_ = {0, 0};
  std::array<u32, 5> secondary_timing_regs_ = {0, 0, 0, 0, 0};
  u32 bridge_config_ = 0;
  u32 secondary_status_runtime_ = 1;
  u32 secondary_busy_ticks_ = 0;
  u32 ata_busy_ticks_ = 0;
  bool ata_reset_asserted_ = false;
  u8 drive_head_ = 0xE0;
  u8 device_control_ = 0;
  u8 status_ = 0x40;
  u8 active_command_ = 0;
  bool write_in_progress_ = false;
  u32 write_remaining_sectors_ = 0;

  std::vector<u16> data_fifo_words_;
  std::size_t data_fifo_index_ = 0;

  u64 command_writes_ = 0;
  u64 identify_commands_ = 0;
  u64 read_commands_ = 0;
  u64 read_ext_commands_ = 0;
  u64 write_commands_ = 0;
  u64 write_ext_commands_ = 0;
  u64 status_reads_ = 0;
  u64 data_reads_ = 0;
  u64 sectors_read_ = 0;
  u64 max_read_lba_ = 0;
  u64 mbr_sector_reads_ = 0;
  u64 partition_table_reads_ = 0;
  u64 partition_start_reads_ = 0;
  u64 fs_header_reads_ = 0;
  u64 deep_volume_reads_ = 0;

  std::vector<u32> partition_starts_;
};

} // namespace ipodemu
