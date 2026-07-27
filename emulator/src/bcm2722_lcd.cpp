#include "ipodemu/bcm2722_lcd.h"

#include <algorithm>

namespace ipodemu {
namespace {
constexpr u32 kMmioData = 0x00000;
constexpr u32 kMmioWrAddr = 0x10000;
constexpr u32 kMmioRdAddr = 0x20000;
constexpr u32 kMmioControl = 0x30000;
constexpr u32 kMmioAltData = 0x40000;
constexpr u32 kMmioAltWrAddr = 0x50000;
constexpr u32 kMmioAltRdAddr = 0x60000;
constexpr u32 kMmioAltControl = 0x70000;

constexpr u32 kBcmaCommand = 0x1F8;
constexpr u32 kBcmaStatus = 0x1FC;
constexpr u32 kBcmaCmdParam = 0xE0000;
constexpr u32 kBcmaCmdParamSize = Bcm2722Lcd::kWidth * Bcm2722Lcd::kHeight * 2u;

constexpr u32 kBcmCmdLcdUpdate = 0xFFFF0000u;      // BCM_CMD(0)
constexpr u32 kBcmCmdLcdUpdateRect = 0xFFFA0005u;  // BCM_CMD(5)
constexpr u32 kBcmCmdClear = 0xFFF90001u;          // placeholder family command
constexpr u32 kBcmCmdFamilyFFFF = 0xFFFF0000u;
constexpr u32 kBcmCmdFamilyFFFA = 0xFFFA0000u;
constexpr u32 kBcmCmdFamilyFFF9 = 0xFFF90000u;

/*
 * BCM2722 "register-program" command families used during panel init.
 * These write gamma tables, contrast, orientation, and display-window bounds
 * into the controller's private registers via the cmdparam area — they do NOT
 * transfer a framebuffer image.  We must NOT interpret cmdparam_bytes_ as pixel
 * data when one of these commands fires, or we'd corrupt the last real frame.
 * They complete silently with the normal busy/done handshake.
 */
constexpr u32 kBcmCmdFamilyFFFE = 0xFFFE0000u;  // register-write (init seq)
constexpr u32 kBcmCmdFamilyFFFD = 0xFFFD0000u;  // gamma / LUT load
constexpr u32 kBcmCmdFamilyFFFC = 0xFFFC0000u;  // window / orientation set
constexpr u32 kBcmCmdFamilyFFFB = 0xFFFB0000u;  // contrast / backlight
constexpr u32 kBcmCmdFamilyFFF8 = 0xFFF80000u;  // display on/off
constexpr u32 kBcmCmdFamilyFFF7 = 0xFFF70000u;  // backlight control
constexpr u32 kBcmCmdFamilyFFF6 = 0xFFF60000u;  // power sequence
constexpr u32 kBcmCmdFamilyFFF5 = 0xFFF50000u;  // register read-back
constexpr u32 kBcmCmdFamilyFFF4 = 0xFFF40000u;  // misc config A
constexpr u32 kBcmCmdFamilyFFF3 = 0xFFF30000u;  // misc config B
constexpr u32 kBcmCmdFamilyFFF2 = 0xFFF20000u;  // timing config
constexpr u32 kBcmCmdFamilyFFF1 = 0xFFF10000u;  // interface config
constexpr u32 kBcmCmdFamilyFFF0 = 0xFFF00000u;  // misc config C

/*
 * Status word bits observed in Rockbox lcd-video.c poll loops. After every
 * command kick the controller briefly asserts "busy" (bit 7), then latches
 * "ready + init-done" (bits 0..1) before the next command.
 */
constexpr u32 kBcmaStatusReady = 0x01u;
constexpr u32 kBcmaStatusInitDone = 0x02u;
constexpr u32 kBcmaStatusBusy = 0x80u;
} // namespace

Bcm2722Lcd::Bcm2722Lcd()
    : framebuffer_rgba_(kWidth * kHeight, 0xFF000000u),
      cmdparam_bytes_(kBcmaCmdParamSize, 0) {
  write_bcma_word(kBcmaStatus, kBcmaStatusReady | kBcmaStatusInitDone);
}

bool Bcm2722Lcd::in_range(u32 value, u32 base, u32 size) {
  return value >= base && value < base + size;
}

u32 Bcm2722Lcd::rgb565_to_rgba8888(u16 pixel) {
  const u32 r5 = (pixel >> 11u) & 0x1Fu;
  const u32 g6 = (pixel >> 5u) & 0x3Fu;
  const u32 b5 = pixel & 0x1Fu;
  const u32 r8 = (r5 << 3u) | (r5 >> 2u);
  const u32 g8 = (g6 << 2u) | (g6 >> 4u);
  const u32 b8 = (b5 << 3u) | (b5 >> 2u);
  return 0xFF000000u | (r8 << 16u) | (g8 << 8u) | b8;
}

void Bcm2722Lcd::set_ready_bits() {
  control_ |= 0x12u;      // write-ready (0x2) + read-ready (0x10)
  alt_control_ |= 0x40u;  // bootstrap path polls this bit as ready
}

u32 Bcm2722Lcd::read_bcma_word(u32 address) const {
  if (address == kBcmaCommand) {
    return command_busy_reads_ > 0 ? command_reg_ : 0u;
  }

  if (address == kBcmaStatus) {
    // Controller heartbeat: busy during command retirement, ready otherwise.
    // Rockbox lcd-video.c polls this word waiting for busy to clear.
    if (command_busy_reads_ > 0) {
      return kBcmaStatusBusy | kBcmaStatusInitDone;
    }
    return kBcmaStatusReady | kBcmaStatusInitDone;
  }

  if (in_range(address, kBcmaCmdParam, kBcmaCmdParamSize)) {
    const u32 byte_off = address - kBcmaCmdParam;
    u32 value = 0;
    for (u32 i = 0; i < 4; ++i) {
      const u32 idx = byte_off + i;
      if (idx < cmdparam_bytes_.size()) {
        value |= static_cast<u32>(cmdparam_bytes_[idx]) << (i * 8u);
      }
    }
    return value;
  }

  for (const auto& kv : bcma_words_) {
    if (kv.first == address) {
      return kv.second;
    }
  }
  return 0;
}

void Bcm2722Lcd::write_bcma_word(u32 address, u32 value) {
  if (address == kBcmaCommand) {
    command_reg_ = value;
    command_busy_reads_ = 0;
    ++bcma_command_writes_;
    return;
  }

  if (in_range(address, kBcmaCmdParam, kBcmaCmdParamSize)) {
    ++bcma_cmdparam_writes_;
    const u32 byte_off = address - kBcmaCmdParam;
    for (u32 i = 0; i < 4; ++i) {
      const u32 idx = byte_off + i;
      if (idx < cmdparam_bytes_.size()) {
        cmdparam_bytes_[idx] = static_cast<u8>((value >> (i * 8u)) & 0xFFu);
      }
    }
    return;
  }

  for (auto& kv : bcma_words_) {
    if (kv.first == address) {
      kv.second = value;
      return;
    }
  }
  bcma_words_.push_back({address, value});
}

void Bcm2722Lcd::refresh_framebuffer_from_cmdparam() {
  bool any_non_black = false;
  for (u32 i = 0; i < kWidth * kHeight; ++i) {
    const u32 byte_off = i * 2u;
    if (byte_off + 1u >= cmdparam_bytes_.size()) {
      break;
    }
    const u16 pixel =
        static_cast<u16>(cmdparam_bytes_[byte_off]) |
        (static_cast<u16>(cmdparam_bytes_[byte_off + 1]) << 8u);
    const u32 rgba = rgb565_to_rgba8888(pixel);
    framebuffer_rgba_[i] = rgba;
    if (rgba != 0xFF000000u) {
      any_non_black = true;
    }
  }
  had_content_ = had_content_ || any_non_black;
  ++frame_counter_;
}

void Bcm2722Lcd::refresh_rect_from_cmdparam() {
  auto read_u32 = [&](u32 byte_off) -> u32 {
    if (byte_off + 3u >= cmdparam_bytes_.size()) {
      return 0;
    }
    return static_cast<u32>(cmdparam_bytes_[byte_off]) |
           (static_cast<u32>(cmdparam_bytes_[byte_off + 1u]) << 8u) |
           (static_cast<u32>(cmdparam_bytes_[byte_off + 2u]) << 16u) |
           (static_cast<u32>(cmdparam_bytes_[byte_off + 3u]) << 24u);
  };

  /*
   * iPodLoader2's lcd_bcm_setup_rect writes:
   *   cmd, start_horiz, start_vert, max_horiz, max_vert, count, count, 0
   * as 32-bit words at E0000..E001C, then starts RGB565 data at E0020.
   */
  const u32 x = read_u32(0x04);
  const u32 y = read_u32(0x08);
  const u32 max_x = read_u32(0x0C);
  const u32 max_y = read_u32(0x10);
  const u32 w = max_x >= x ? max_x - x + 1u : 0u;
  const u32 h = max_y >= y ? max_y - y + 1u : 0u;
  const u32 clamped_x = std::min<u32>(x, kWidth);
  const u32 clamped_y = std::min<u32>(y, kHeight);
  const u32 max_w = std::min<u32>(w, kWidth - clamped_x);
  const u32 max_h = std::min<u32>(h, kHeight - clamped_y);

  bool any_non_black = false;
  u32 pixel_cursor = 0x20u;
  for (u32 row = 0; row < max_h; ++row) {
    for (u32 col = 0; col < max_w; ++col) {
      if (pixel_cursor + 1u >= cmdparam_bytes_.size()) {
        break;
      }
      const u16 pixel =
          static_cast<u16>(cmdparam_bytes_[pixel_cursor]) |
          (static_cast<u16>(cmdparam_bytes_[pixel_cursor + 1u]) << 8u);
      pixel_cursor += 2u;
      const u32 rgba = rgb565_to_rgba8888(pixel);
      const u64 fb_index = static_cast<u64>(clamped_y + row) * kWidth +
                           static_cast<u64>(clamped_x + col);
      if (fb_index < framebuffer_rgba_.size()) {
        framebuffer_rgba_[static_cast<std::size_t>(fb_index)] = rgba;
      }
      if (rgba != 0xFF000000u) {
        any_non_black = true;
      }
    }
  }
  had_content_ = had_content_ || any_non_black;
  ++frame_counter_;
}

void Bcm2722Lcd::clear_framebuffer_from_cmdparam() {
  // Color comes from first RGB565 word in command parameter space.
  u16 pixel = 0;
  if (cmdparam_bytes_.size() >= 2u) {
    pixel = static_cast<u16>(cmdparam_bytes_[0]) |
            (static_cast<u16>(cmdparam_bytes_[1]) << 8u);
  }
  const u32 rgba = rgb565_to_rgba8888(pixel);
  std::fill(framebuffer_rgba_.begin(), framebuffer_rgba_.end(), rgba);
  had_content_ = had_content_ || (rgba != 0xFF000000u);
  ++frame_counter_;
}

void Bcm2722Lcd::execute_bcm_command() {
  ++command_exec_count_;
  const u32 command = command_reg_;
  const u32 family = command & 0xFFFF0000u;
  if (command == kBcmCmdLcdUpdate || family == kBcmCmdFamilyFFFF) {
    refresh_framebuffer_from_cmdparam();
  } else if (command == kBcmCmdLcdUpdateRect || family == kBcmCmdFamilyFFFA) {
    refresh_rect_from_cmdparam();
  } else if (command == kBcmCmdClear || family == kBcmCmdFamilyFFF9) {
    clear_framebuffer_from_cmdparam();
  } else if (family == kBcmCmdFamilyFFFE || family == kBcmCmdFamilyFFFD ||
             family == kBcmCmdFamilyFFFC || family == kBcmCmdFamilyFFFB ||
             family == kBcmCmdFamilyFFF8 || family == kBcmCmdFamilyFFF7 ||
             family == kBcmCmdFamilyFFF6 || family == kBcmCmdFamilyFFF5 ||
             family == kBcmCmdFamilyFFF4 || family == kBcmCmdFamilyFFF3 ||
             family == kBcmCmdFamilyFFF2 || family == kBcmCmdFamilyFFF1 ||
             family == kBcmCmdFamilyFFF0) {
    /*
     * Panel-init / config commands: gamma, window-set, orientation, contrast,
     * display on/off, backlight, power sequence, register read-back, timing,
     * and interface configuration.
     * These consume cmdparam bytes as register descriptors, NOT as pixel data.
     * Accept them as a pure no-op from the framebuffer's perspective; only
     * the busy/done handshake below matters so firmware's poll loop advances.
     */
    (void)family;
  }
  // All commands (including unknown ones we haven't classified yet) clock the
  // busy/done poll pattern so firmware's status-wait loops can advance.
  command_busy_reads_ = 2;
  write_bcma_word(kBcmaStatus, kBcmaStatusBusy | kBcmaStatusInitDone);
}

u32 Bcm2722Lcd::read32(u32 offset) {
  ++mmio_access_count_;
  set_ready_bits();
  switch (offset) {
  case kMmioData:
  case kMmioAltData:
    data_latch_ = read_bcma_word(rd_addr_);
    return data_latch_;
  case kMmioWrAddr:
  case kMmioAltWrAddr:
    return wr_addr_;
  case kMmioRdAddr:
  case kMmioAltRdAddr:
    return rd_addr_ | 1u;
  case kMmioControl:
    ++mmio_control_reads_;
    return control_;
  case kMmioAltControl:
    ++mmio_control_reads_;
    return alt_control_;
  default:
    return 0;
  }
}

void Bcm2722Lcd::write32(u32 offset, u32 value) {
  ++mmio_access_count_;
  set_ready_bits();
  switch (offset) {
  case kMmioData:
  case kMmioAltData:
    ++mmio_data_writes_;
    write_bcma_word(wr_addr_, value);
    wr_addr_ += 4u;
    break;
  case kMmioWrAddr:
  case kMmioAltWrAddr:
    wr_addr_ = value;
    break;
  case kMmioRdAddr:
  case kMmioAltRdAddr:
    rd_addr_ = value;
    break;
  case kMmioControl:
    control_ = value;
    if (value == 0x31u) {
      execute_bcm_command();
    }
    break;
  case kMmioAltControl:
    alt_control_ = value;
    break;
  default:
    break;
  }
}

u64 Bcm2722Lcd::read(u32 offset, unsigned size) {
  if (size != 2u) {
    return MmioDevice::read(offset, size);
  }

  /*
   * The iPod Video BCM interface transfers a 32-bit word as two consecutive
   * little-endian half-word accesses to DATA.  Advancing on each half-word
   * skips every other pixel; preserve the word until its high half is read.
   */
  if (offset == kMmioData || offset == kMmioAltData) {
    ++mmio_access_count_;
    set_ready_bits();
    if (!read_half_pending_) {
      read_half_latch_ = read_bcma_word(rd_addr_);
      read_half_pending_ = true;
      return read_half_latch_ & 0xFFFFu;
    }
    read_half_pending_ = false;
    rd_addr_ += 4u;
    return (read_half_latch_ >> 16u) & 0xFFFFu;
  }

  return MmioDevice::read(offset, size);
}

void Bcm2722Lcd::write(u32 offset, unsigned size, u64 value) {
  if (size != 2u) {
    MmioDevice::write(offset, size, value);
    return;
  }

  const u32 half = static_cast<u32>(value) & 0xFFFFu;
  if (offset == kMmioData || offset == kMmioAltData) {
    ++mmio_access_count_;
    set_ready_bits();
    if (!write_half_pending_) {
      write_half_latch_ = half;
      write_half_pending_ = true;
      return;
    }
    write_half_pending_ = false;
    ++mmio_data_writes_;
    write_bcma_word(wr_addr_, write_half_latch_ | (half << 16u));
    wr_addr_ += 4u;
    return;
  }

  /* Address registers use the same paired-halfword protocol. */
  if (offset == kMmioWrAddr || offset == kMmioAltWrAddr ||
      offset == kMmioRdAddr || offset == kMmioAltRdAddr) {
    ++mmio_access_count_;
    set_ready_bits();
    if (!write_half_pending_) {
      write_half_latch_ = half;
      write_half_pending_ = true;
      return;
    }
    const u32 address = write_half_latch_ | (half << 16u);
    write_half_pending_ = false;
    if (offset == kMmioWrAddr || offset == kMmioAltWrAddr) {
      wr_addr_ = address;
    } else {
      rd_addr_ = address;
    }
    return;
  }

  MmioDevice::write(offset, size, value);
}

void Bcm2722Lcd::tick(u32 cpu_instructions) {
  if (cpu_instructions == 0) {
    return;
  }
  if (command_busy_reads_ > 0) {
    --command_busy_reads_;
  }
}

Bcm2722LcdState Bcm2722Lcd::snapshot() const {
  Bcm2722LcdState state;
  state.wr_addr = wr_addr_;
  state.rd_addr = rd_addr_;
  state.control = control_;
  state.alt_control = alt_control_;
  state.data_latch = data_latch_;
  state.command_reg = command_reg_;
  state.command_busy_reads = command_busy_reads_;
  state.write_half_latch = write_half_latch_;
  state.read_half_latch = read_half_latch_;
  state.half_transfer_flags = (write_half_pending_ ? 1u : 0u) |
                              (read_half_pending_ ? 2u : 0u);
  state.frame_counter = frame_counter_;
  state.framebuffer_rgba = framebuffer_rgba_;
  state.cmdparam_bytes = cmdparam_bytes_;
  state.bcma_words = bcma_words_;
  return state;
}

void Bcm2722Lcd::restore(const Bcm2722LcdState& state) {
  wr_addr_ = state.wr_addr;
  rd_addr_ = state.rd_addr;
  control_ = state.control;
  alt_control_ = state.alt_control;
  data_latch_ = state.data_latch;
  command_reg_ = state.command_reg;
  command_busy_reads_ = state.command_busy_reads;
  write_half_latch_ = state.write_half_latch;
  read_half_latch_ = state.read_half_latch;
  write_half_pending_ = (state.half_transfer_flags & 1u) != 0;
  read_half_pending_ = (state.half_transfer_flags & 2u) != 0;
  frame_counter_ = state.frame_counter;
  mmio_access_count_ = 0;
  mmio_control_reads_ = 0;
  mmio_data_writes_ = 0;
  bcma_command_writes_ = 0;
  bcma_cmdparam_writes_ = 0;
  command_exec_count_ = 0;
  if (state.framebuffer_rgba.size() == framebuffer_rgba_.size()) {
    framebuffer_rgba_ = state.framebuffer_rgba;
  }
  if (state.cmdparam_bytes.size() == cmdparam_bytes_.size()) {
    cmdparam_bytes_ = state.cmdparam_bytes;
  }
  bcma_words_ = state.bcma_words;

  had_content_ = false;
  for (u32 px : framebuffer_rgba_) {
    if (px != 0xFF000000u) {
      had_content_ = true;
      break;
    }
  }
  set_ready_bits();
}

Bcm2722LcdRuntimeStats Bcm2722Lcd::runtime_stats() const {
  Bcm2722LcdRuntimeStats stats;
  stats.mmio_control_reads = mmio_control_reads_;
  stats.mmio_data_writes = mmio_data_writes_;
  stats.bcma_command_writes = bcma_command_writes_;
  stats.bcma_cmdparam_writes = bcma_cmdparam_writes_;
  stats.command_exec_count = command_exec_count_;
  return stats;
}

} // namespace ipodemu
