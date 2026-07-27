#pragma once

#include "ipodemu/mmio_device.h"
#include "ipodemu/types.h"

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace ipodemu {

struct Bcm2722LcdState {
  u32 wr_addr = 0;
  u32 rd_addr = 0;
  u32 control = 0x12;
  u32 alt_control = 0x40;
  u32 data_latch = 0;
  u32 command_reg = 0;
  u32 command_busy_reads = 0;
  u32 write_half_latch = 0;
  u32 read_half_latch = 0;
  u32 half_transfer_flags = 0;
  u64 frame_counter = 0;
  std::vector<u32> framebuffer_rgba;
  std::vector<u8> cmdparam_bytes;
  std::vector<std::pair<u32, u32>> bcma_words;
};

struct Bcm2722LcdRuntimeStats {
  u64 mmio_control_reads = 0;
  u64 mmio_data_writes = 0;
  u64 bcma_command_writes = 0;
  u64 bcma_cmdparam_writes = 0;
  u64 command_exec_count = 0;
};

class Bcm2722Lcd : public MmioDevice {
public:
  static constexpr u32 kWidth = 320;
  static constexpr u32 kHeight = 240;

  Bcm2722Lcd();

  u32 read32(u32 offset) override;
  void write32(u32 offset, u32 value) override;
  u64 read(u32 offset, unsigned size) override;
  void write(u32 offset, unsigned size, u64 value) override;
  void tick(u32 cpu_instructions) override;

  const std::vector<u32>& framebuffer_rgba() const { return framebuffer_rgba_; }
  u64 frame_counter() const { return frame_counter_; }
  bool had_content() const { return had_content_; }
  u64 mmio_access_count() const { return mmio_access_count_; }
  Bcm2722LcdRuntimeStats runtime_stats() const;

  Bcm2722LcdState snapshot() const;
  void restore(const Bcm2722LcdState& state);

private:
  static u32 rgb565_to_rgba8888(u16 pixel);
  static bool in_range(u32 value, u32 base, u32 size);

  u32 read_bcma_word(u32 address) const;
  void write_bcma_word(u32 address, u32 value);
  void execute_bcm_command();
  void refresh_framebuffer_from_cmdparam();
  void refresh_rect_from_cmdparam();
  void clear_framebuffer_from_cmdparam();
  void set_ready_bits();

  u32 wr_addr_ = 0;
  u32 rd_addr_ = 0;
  u32 control_ = 0x12;
  u32 alt_control_ = 0x40;
  u32 data_latch_ = 0;
  u32 command_reg_ = 0;
  u32 command_busy_reads_ = 0;
  u32 write_half_latch_ = 0;
  u32 read_half_latch_ = 0;
  bool write_half_pending_ = false;
  bool read_half_pending_ = false;
  u64 frame_counter_ = 0;
  bool had_content_ = false;
  u64 mmio_access_count_ = 0;
  u64 mmio_control_reads_ = 0;
  u64 mmio_data_writes_ = 0;
  u64 bcma_command_writes_ = 0;
  u64 bcma_cmdparam_writes_ = 0;
  u64 command_exec_count_ = 0;

  std::vector<u32> framebuffer_rgba_;
  std::vector<u8> cmdparam_bytes_;
  std::vector<std::pair<u32, u32>> bcma_words_;
};

} // namespace ipodemu
