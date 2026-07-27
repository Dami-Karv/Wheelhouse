#include "ipodemu/address_map.h"
#include "ipodemu/bcm2722_lcd.h"
#include "ipodemu/cache_ctl_stub.h"
#include "ipodemu/cf_bridge_stub.h"
#include "ipodemu/gpio_wheel.h"
#include "ipodemu/ide_controller.h"
#include "ipodemu/irq_controller.h"
#include "ipodemu/pp502x_reg_stub.h"
#include "ipodemu/pp502x_vector_stub.h"
#include "ipodemu/soc_high_regs_stub.h"
#include "ipodemu/timer_block.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

bool expect_true(bool condition, const std::string& message) {
  if (!condition) {
    std::cerr << "[FAIL] " << message << "\n";
    return false;
  }
  return true;
}

bool test_irq_ack_behavior() {
  ipodemu::IrqController irq;
  const ipodemu::u32 lines = (1u << 3) | (1u << 5);
  irq.raise(3);
  irq.raise(5);

  const ipodemu::u32 pending_before = irq.read32(0x10);
  if (!expect_true((pending_before & (1u << 3)) != 0 &&
                       (pending_before & (1u << 5)) != 0,
                   "IRQ pending bits should contain both raised lines")) {
    return false;
  }
  if (!expect_true(!irq.irq_asserted(),
                   "IRQ should not assert until line is enabled for CPU")) {
    return false;
  }
  irq.write32(0x24, lines);
  if (!expect_true(irq.irq_asserted(),
                   "IRQ should assert once pending line is enabled for CPU")) {
    return false;
  }

  irq.clear(3);
  const ipodemu::u32 pending_after_first_ack = irq.read32(0x10);
  if (!expect_true((pending_after_first_ack & (1u << 3)) == 0,
                   "IRQ clear should clear only selected low bit")) {
    return false;
  }
  if (!expect_true((pending_after_first_ack & (1u << 5)) != 0,
                   "IRQ clear must not implicitly clear sibling pending bits")) {
    return false;
  }

  irq.clear(5);
  return expect_true(!irq.irq_asserted(),
                     "IRQ should deassert after explicit source clear");
}

bool test_timer_channels_and_masking() {
  ipodemu::IrqController irq;
  // Use one peripheral tick per test instruction; production uses fractional timing.
  ipodemu::TimerBlock timer(irq, 64);
  irq.write32(0x24, (1u << 0) | (1u << 1));

  // Channel 0: compare=3, enabled with IRQ.
  timer.write32(0x00, 0xC0000003u);

  // Channel 1: compare=5, enabled with IRQ.
  timer.write32(0x08, 0xC0000005u);

  timer.tick(2);
  if (!expect_true(!irq.irq_asserted(),
                   "Timer should not fire before compare threshold")) {
    return false;
  }

  timer.tick(1);
  if (!expect_true((irq.read32(0x10) & (1u << 0)) != 0,
                   "Timer channel 0 should raise IRQ line 0")) {
    return false;
  }

  (void)timer.read32(0x04);  // TIMER1_VAL acknowledges channel 0.
  timer.tick(2);
  if (!expect_true((irq.read32(0x10) & (1u << 1)) != 0,
                   "Timer channel 1 should raise IRQ line 1")) {
    return false;
  }

  const ipodemu::u32 usec = timer.read32(0x10);
  if (!expect_true(usec >= 5, "USEC counter should advance with timer ticks")) {
    return false;
  }

  // Mask both timer lines; pending may still set, but IRQ assertion must drop.
  irq.write32(0x28, (1u << 0) | (1u << 1));
  irq.clear(0);
  irq.clear(1);
  timer.tick(10);
  return expect_true(!irq.irq_asserted(),
                     "Masked timer IRQs should not assert CPU IRQ line");
}

bool test_bcm_lcd_framebuffer_update() {
  ipodemu::Bcm2722Lcd lcd;

  // Write two RGB565 pixels into BCM cmdparam area.
  lcd.write32(0x10000, 0xE0000);
  lcd.write32(0x00000, 0x07E0F800u); // red + green

  // Queue BCM LCD update command and execute through control register.
  lcd.write32(0x10000, 0x1F8);
  lcd.write32(0x00000, 0xFFFF0000u);
  lcd.write32(0x30000, 0x31);

  const auto& framebuffer = lcd.framebuffer_rgba();
  if (!expect_true(!framebuffer.empty(), "LCD framebuffer should be allocated")) {
    return false;
  }
  if (!expect_true(framebuffer[0] != 0xFF000000u,
                   "BCM LCD update should write visible non-black pixel")) {
    return false;
  }
  if (!expect_true(lcd.frame_counter() >= 1,
                   "BCM LCD update should advance frame counter")) {
    return false;
  }
  if (!expect_true(lcd.had_content(),
                   "BCM LCD should report visual content after non-black update")) {
    return false;
  }

  // iPodLoader2 uses paired 16-bit transfers. They must form one 32-bit
  // BCM word and advance the data address only after the second half.
  ipodemu::Bcm2722Lcd halfword_lcd;
  halfword_lcd.write(0x10000, 2, 0x0000u);
  halfword_lcd.write(0x10000, 2, 0x000Eu);
  halfword_lcd.write(0x00000, 2, 0xF800u);
  halfword_lcd.write(0x00000, 2, 0x07E0u);
  halfword_lcd.write(0x10000, 2, 0x01F8u);
  halfword_lcd.write(0x10000, 2, 0x0000u);
  halfword_lcd.write(0x00000, 2, 0x0000u);
  halfword_lcd.write(0x00000, 2, 0xFFFFu);
  halfword_lcd.write32(0x30000, 0x31u);
  if (!expect_true(halfword_lcd.framebuffer_rgba()[0] == 0xFFFF0000u &&
                   halfword_lcd.framebuffer_rgba()[1] == 0xFF00FF00u,
                   "paired BCM halfwords should produce adjacent RGB565 pixels")) {
    return false;
  }

  // Rectangle update family path.
  lcd.write32(0x10000, 0xE0000);
  lcd.write32(0x00000, 0x00000034u); // command
  lcd.write32(0x00000, 0x00000000u); // start_horiz
  lcd.write32(0x00000, 0x00000000u); // start_vert
  lcd.write32(0x00000, 0x00000000u); // max_horiz
  lcd.write32(0x00000, 0x00000000u); // max_vert
  lcd.write32(0x00000, 0x00000002u); // byte count
  lcd.write32(0x00000, 0x00000002u);
  lcd.write32(0x00000, 0x00000000u);
  lcd.write32(0x00000, 0x0000001Fu); // blue pixel at E0020
  lcd.write32(0x10000, 0x1F8);
  lcd.write32(0x00000, 0xFFFA0005u);
  lcd.write32(0x30000, 0x31u);
  if (!expect_true(framebuffer[0] == 0xFF0000FFu,
                   "BCM rect update should update requested pixel")) {
    return false;
  }

  // Clear/fill family path.
  lcd.write32(0x10000, 0xE0000);
  lcd.write32(0x00000, 0x000007E0u); // green
  lcd.write32(0x10000, 0x1F8);
  lcd.write32(0x00000, 0xFFF90001u);
  lcd.write32(0x30000, 0x31u);
  return expect_true(framebuffer[10] == 0xFF00FF00u,
                     "BCM clear command should fill framebuffer");
}

bool test_clickwheel_packet_stream() {
  ipodemu::GpioWheel wheel;
  wheel.set_buttons(ipodemu::kButtonMenu);
  wheel.enqueue_wheel_delta(3);
  wheel.set_buttons(ipodemu::kButtonMenu | ipodemu::kButtonSelect);

  ipodemu::GpioWheelState queued = wheel.snapshot();
  if (!expect_true(queued.packet_queue.size() >= 5,
                   "Wheel should queue a packet stream for deltas + button edges")) {
    return false;
  }

  bool saw_touch = false;
  bool saw_select = false;
  const std::size_t drain = queued.packet_queue.size();
  for (std::size_t i = 0; i < drain; ++i) {
    const ipodemu::u32 packet = wheel.read32(0x140);
    if ((packet & 0x40000000u) != 0) {
      saw_touch = true;
    }
    if ((packet & 0x00000100u) != 0) {
      saw_select = true;
    }
  }

  if (!expect_true(saw_touch, "Wheel packet stream should contain touch-active packets")) {
    return false;
  }
  return expect_true(saw_select, "Wheel packet stream should contain select edge packets");
}

bool test_clickwheel_acceleration_stream() {
  ipodemu::GpioWheel wheel;
  wheel.enqueue_wheel_delta(12);
  const ipodemu::GpioWheelState state = wheel.snapshot();
  if (!expect_true(state.packet_queue.size() >= 13,
                   "Wheel acceleration should queue touch-start + per-step packets")) {
    return false;
  }

  std::vector<ipodemu::u32> seqs;
  seqs.reserve(state.packet_queue.size());
  for (std::size_t i = 0; i < state.packet_queue.size(); ++i) {
    const ipodemu::u32 packet = wheel.read32(0x140);
    seqs.push_back((packet >> 24u) & 0x3Fu);
  }

  bool sequence_moves = false;
  for (std::size_t i = 1; i < seqs.size(); ++i) {
    if (seqs[i] != seqs[i - 1]) {
      sequence_moves = true;
      break;
    }
  }
  return expect_true(sequence_moves,
                     "Wheel packet sequence number should advance across packets");
}

bool test_clickwheel_button_ready_and_irq() {
  ipodemu::IrqController irq;
  irq.write32(0x124, 1u << 8);  // IRQ 40 is high-bank bit 8.
  ipodemu::GpioWheel wheel;
  wheel.set_irq_controller(&irq);
  wheel.set_buttons(ipodemu::kButtonSelect);

  if (!expect_true((wheel.read32(0x104) & 0x04000000u) != 0,
                   "button-only clickwheel event must set packet-ready")) {
    return false;
  }
  if (!expect_true(irq.irq_asserted(),
                   "queued clickwheel packet must raise I2C IRQ 40")) {
    return false;
  }
  (void)wheel.read32(0x140);
  return expect_true(!irq.irq_asserted() &&
                         (wheel.read32(0x104) & 0x04000000u) == 0,
                     "draining final clickwheel packet must clear ready and IRQ");
}

bool create_test_disk(const std::filesystem::path& path, std::size_t sectors) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return false;
  }
  std::vector<char> zeros(512, 0);
  for (std::size_t i = 0; i < sectors; ++i) {
    out.write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
  }
  return static_cast<bool>(out);
}

bool write_test_disk_sector(const std::filesystem::path& path,
                            std::size_t lba,
                            const std::vector<char>& sector_bytes) {
  if (sector_bytes.size() != 512) {
    return false;
  }
  std::fstream io(path, std::ios::binary | std::ios::in | std::ios::out);
  if (!io) {
    return false;
  }
  io.seekp(static_cast<std::streamoff>(lba * 512), std::ios::beg);
  io.write(sector_bytes.data(), static_cast<std::streamsize>(sector_bytes.size()));
  io.flush();
  return static_cast<bool>(io);
}

std::string decode_identify_ascii(const std::vector<ipodemu::u16>& words,
                                  std::size_t base_word,
                                  std::size_t word_count) {
  std::string out;
  out.reserve(word_count * 2);
  for (std::size_t i = 0; i < word_count; ++i) {
    const ipodemu::u16 w = words[base_word + i];
    out.push_back(static_cast<char>(w & 0xFFu));
    out.push_back(static_cast<char>((w >> 8u) & 0xFFu));
  }
  while (!out.empty() && out.back() == ' ') {
    out.pop_back();
  }
  return out;
}

bool issue_lba28_read(ipodemu::IdeController* ide, ipodemu::u32 lba) {
  if (ide == nullptr) {
    return false;
  }
  ide->write32(0x08, 1);
  ide->write32(0x0C, lba & 0xFFu);
  ide->write32(0x10, (lba >> 8u) & 0xFFu);
  ide->write32(0x14, (lba >> 16u) & 0xFFu);
  ide->write32(0x18, 0xE0u | ((lba >> 24u) & 0x0Fu));
  ide->write32(0x1C, 0x20);
  return true;
}

bool test_ide_identify_profile_and_mount_signals() {
  const std::filesystem::path disk_path = std::filesystem::temp_directory_path() /
                                          "ipodemu_phase_regression_identify.img";
  std::error_code ec;
  std::filesystem::remove(disk_path, ec);
  if (!create_test_disk(disk_path, 4096)) {
    return expect_true(false, "failed to create temporary IDE identify test disk");
  }

  std::vector<char> mbr(512, 0);
  // Partition 0 starts at LBA 0x80 and spans 0x1000 sectors.
  const std::size_t entry0 = 446;
  mbr[entry0 + 4] = static_cast<char>(0x0Bu);   // FAT32 type marker (arbitrary)
  mbr[entry0 + 8] = static_cast<char>(0x80u);   // start LBA
  mbr[entry0 + 9] = 0;
  mbr[entry0 + 10] = 0;
  mbr[entry0 + 11] = 0;
  mbr[entry0 + 12] = 0;
  mbr[entry0 + 13] = static_cast<char>(0x10u);  // 0x1000 sectors total
  mbr[entry0 + 14] = 0;
  mbr[entry0 + 15] = 0;
  mbr[510] = static_cast<char>(0x55u);
  mbr[511] = static_cast<char>(0xAAu);
  if (!write_test_disk_sector(disk_path, 0, mbr)) {
    std::filesystem::remove(disk_path, ec);
    return expect_true(false, "failed to write MBR sector for IDE identify test");
  }

  ipodemu::IrqController irq;
  ipodemu::IdeController ide(irq);
  std::string attach_error;
  if (!ide.attach_disk(disk_path, &attach_error)) {
    std::filesystem::remove(disk_path, ec);
    return expect_true(false, "failed to attach IDE identify test disk: " + attach_error);
  }

  ide.write32(0x1C, 0xEC);
  std::vector<ipodemu::u16> identify_words;
  identify_words.reserve(256);
  for (std::size_t i = 0; i < 256; ++i) {
    identify_words.push_back(static_cast<ipodemu::u16>(ide.read32(0x00) & 0xFFFFu));
  }

  if (!expect_true((identify_words[49] & 0x0200u) != 0,
                   "IDENTIFY should advertise LBA support")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }
  if (!expect_true((identify_words[49] & 0x0100u) != 0,
                   "IDENTIFY should advertise DMA support")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }
  if (!expect_true((identify_words[83] & (1u << 10)) != 0,
                   "IDENTIFY should advertise LBA48 support")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }
  if (!expect_true((identify_words[47] & 0x00FFu) == 16u,
                   "IDENTIFY should expose 16-sector multiple mode")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }
  const ipodemu::u32 sectors28 =
      static_cast<ipodemu::u32>(identify_words[60]) |
      (static_cast<ipodemu::u32>(identify_words[61]) << 16u);
  if (!expect_true(sectors28 == 4096u,
                   "IDENTIFY LBA28 sector count should match attached disk")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }
  const std::string model = decode_identify_ascii(identify_words, 27, 20);
  if (!expect_true(model.find("TOSHIBA MK3008GAL") != std::string::npos,
                   "IDENTIFY model string should use iPod Video-era Toshiba profile")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }

  // Drive explicit filesystem-mount/launcher-like read markers.
  issue_lba28_read(&ide, 0);      // MBR
  issue_lba28_read(&ide, 1);      // partition map metadata
  issue_lba28_read(&ide, 0x80);   // partition start
  issue_lba28_read(&ide, 0x82);   // volume header (+2)
  issue_lba28_read(&ide, 0x400);  // deeper data zone

  const ipodemu::IdeRuntimeStats stats = ide.runtime_stats();
  if (!expect_true(stats.mbr_sector_reads >= 1, "IDE runtime stats should mark MBR reads")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }
  if (!expect_true(stats.partition_table_reads >= 1,
                   "IDE runtime stats should mark partition metadata reads")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }
  if (!expect_true(stats.partition_start_reads >= 1,
                   "IDE runtime stats should mark partition-start reads")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }
  if (!expect_true(stats.fs_header_reads >= 1,
                   "IDE runtime stats should mark filesystem header reads")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }
  if (!expect_true(stats.deep_volume_reads >= 1,
                   "IDE runtime stats should mark deeper volume reads")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }

  std::filesystem::remove(disk_path, ec);
  return true;
}

bool test_cf_bridge_status_semantics() {
  ipodemu::CfBridgeStub bridge;
  bridge.write32(0x4024, 0x0);
  const ipodemu::u32 status = bridge.read32(0x4024);
  if (!expect_true((status & 0x1u) != 0,
                   "CF bridge status should expose ready bit")) {
    return false;
  }
  bridge.write32(0x4000, 0x1);
  const ipodemu::u32 busy = bridge.read32(0x4024);
  if (!expect_true((busy & 0x1u) == 0,
                   "CF bridge status should clear ready bit while transition is active")) {
    return false;
  }
  bridge.tick(64);
  const ipodemu::u32 ready = bridge.read32(0x4024);
  if (!expect_true((ready & 0x1u) != 0,
                   "CF bridge status should restore ready bit after transition")) {
    return false;
  }
  const ipodemu::u32 signature = bridge.read32(0x4004);
  return expect_true(signature == 0x43504642u,
                     "CF bridge should expose stable non-zero signature");
}

bool test_vector_remap_stub_updates_cache_ctl() {
  ipodemu::CacheCtlStub cache;
  ipodemu::Pp502xVectorStub vectors(cache);

  vectors.write32(0xF104, 0xFFFF0000u);
  if (!expect_true(cache.vector_base() == 0xFFFF0000u,
                   "vector base override should accept high vector base")) {
    return false;
  }
  if (!expect_true(cache.vector_remap_enabled(),
                   "vector remap should be enabled for high vector base")) {
    return false;
  }

  vectors.write32(0xF108, 0x0u);
  return expect_true(!cache.vector_remap_enabled(),
                     "vector control clear should disable remap");
}

bool test_soc_high_sequence_status() {
  ipodemu::SocHighRegsStub regs;
  regs.write32(0xF000, 0x3BF0u);
  regs.write32(0xF004, 0x3A88u);
  regs.write32(0xF008, 0x3A00u);
  regs.write32(0xF00C, 0x10000F84u);
  regs.write32(0xF010, 0x20003800u);
  regs.write32(0xF014, 0x3F88u);

  const ipodemu::u32 status = regs.read32(0xFF00);
  if (!expect_true((status & 0x1u) != 0,
                   "SOC high regs should mark committed MMAP windows")) {
    return false;
  }
  return expect_true((status & 0x2u) != 0,
                     "SOC high regs should report matched boot sequence tuple");
}

bool test_pp502x_dev_pll_and_cop_status() {
  ipodemu::Pp502xRegStub dev(ipodemu::kPp502xDevSize,
                             ipodemu::Pp502xRegStub::Kind::DevController);
  ipodemu::seed_pp502x_dev_defaults(&dev);

  const ipodemu::u32 cop = dev.read32(0x1004);
  if (!expect_true((cop & 0x80000000u) != 0,
                   "PP502x COP_CTL should report sleeping by default")) {
    return false;
  }

  dev.write32(0x1004, 0u);
  if (!expect_true((dev.read32(0x1004) & 0x80000000u) == 0,
                   "PP502x COP_CTL should report awake immediately after wake")) {
    return false;
  }
  dev.tick(63u);
  if (!expect_true((dev.read32(0x1004) & 0x80000000u) == 0,
                   "PP502x COP_CTL should remain awake for its wake latency")) {
    return false;
  }
  dev.tick(1u);
  if (!expect_true((dev.read32(0x1004) & 0x80000000u) != 0,
                   "PP502x COP_CTL should return to sleep after acknowledgement")) {
    return false;
  }

  dev.write32(0x34, 0x8A220501u);
  const ipodemu::u32 pll_before = dev.read32(0x3C);
  if (!expect_true((pll_before & 0x80000000u) == 0,
                   "PP502x PLL_STATUS should clear lock while relocking")) {
    return false;
  }
  dev.tick(64);
  const ipodemu::u32 pll_after = dev.read32(0x3C);
  return expect_true((pll_after & 0x80000000u) != 0,
                     "PP502x PLL_STATUS should set lock after tick progression");
}

bool test_pp502x_gap_clock_dma_ready() {
  ipodemu::Pp502xRegStub gap(ipodemu::kPp502xGapSize,
                             ipodemu::Pp502xRegStub::Kind::GapClockDma);

  gap.write32(0x1000, 0x00000000u);
  const ipodemu::u32 status_before = gap.read32(0x1004);
  if (!expect_true((status_before & 0x1u) != 0,
                   "PP502x gap status should expose ready bit to unblock polls")) {
    return false;
  }

  gap.write32(0x30A0, 0x12345678u);
  gap.tick(32);
  const ipodemu::u32 status_after = gap.read32(0x30A4);
  return expect_true((status_after & 0x1u) != 0,
                     "PP502x gap DMA channel status should return ready after tick");
}

bool test_cf_bridge_pp5002_decode() {
  ipodemu::CfBridgeStub bridge;
  // Test PP5002 cache control (write 0x3 = INIT|RUN)
  bridge.write32(0x4024, 0x3);
  const ipodemu::u32 during_init = bridge.read32(0x4024);
  if (!expect_true((during_init & 0x2u) != 0 && (during_init & 0x1u) == 0,
                   "CF bridge CACHE_CTL during init should report INIT set and RUN clear")) {
    return false;
  }
  bridge.tick(32);
  const ipodemu::u32 after_init = bridge.read32(0x4024);
  if (!expect_true((after_init & 0x1u) != 0 && (after_init & 0x2u) == 0,
                   "CF bridge CACHE_CTL after init should report RUN set and INIT clear")) {
    return false;
  }

  // Test PP_VER1..4 non-zero IDs
  if (!expect_true(bridge.read32(0x4030) != 0 && bridge.read32(0x4034) != 0 &&
                   bridge.read32(0x4038) != 0 && bridge.read32(0x403C) != 0,
                   "CF bridge PP_VER1..4 should return non-zero version IDs")) {
    return false;
  }

  // Test PROC_STAT
  const ipodemu::u32 proc_stat = bridge.read32(0x4050);
  if (!expect_true((proc_stat & 0x4000u) != 0,
                   "CF bridge PROC_STAT should report COP sleeping by default")) {
    return false;
  }

  return true;
}

bool test_vector_table_write_read() {
  ipodemu::CacheCtlStub cache;
  ipodemu::Pp502xVectorStub vectors(cache);

  // Write vector handlers to INT_VECTOR_ENTRY table at offset 0x1100..0x117C
  vectors.write32(0x1100, 0x10000020u); // Vector 0 (Timer 1)
  vectors.write32(0x1104, 0x10000040u); // Vector 1 (Timer 2)

  if (!expect_true(vectors.read32(0x1100) == 0x10000020u,
                   "INT_VECTOR_ENTRY(0) should return written handler address")) {
    return false;
  }
  if (!expect_true(vectors.read32(0x1104) == 0x10000040u,
                   "INT_VECTOR_ENTRY(1) should return written handler address")) {
    return false;
  }
  return true;
}

bool test_soc_high_cache_operation_flush() {
  ipodemu::CacheCtlStub cache;
  ipodemu::SocHighRegsStub soc_high;
  soc_high.set_cache_ctl(&cache);

  // Trigger CACHE_OP_FLUSH (0x2)
  soc_high.write32(0xF044, 0x2);
  if (!expect_true(cache.is_busy(),
                   "CacheCtlStub should be marked busy during cache operation")) {
    return false;
  }
  if (!expect_true((cache.read32(0) & 0x8000u) != 0,
                   "CacheCtlStub read32(0) should return BUSY (0x8000) during cache operation")) {
    return false;
  }

  soc_high.tick(16);
  if (!expect_true(!cache.is_busy(),
                   "CacheCtlStub should be marked ready after cache operation ticks complete")) {
    return false;
  }
  if (!expect_true((cache.read32(0) & 0x4000u) != 0,
                   "CacheCtlStub read32(0) should return READY (0x4000) after cache operation")) {
    return false;
  }

  // Check cache status bank readback
  const ipodemu::u32 cpu_status = soc_high.read32(0x4000);
  if (!expect_true((cpu_status & 0x00800000u) != 0,
                   "SoC high cache status read should return valid line flag")) {
    return false;
  }

  return true;
}

bool test_phase5_osos_partition_and_boot_checkpoints() {
  const std::filesystem::path disk_path =
      std::filesystem::temp_directory_path() / "ipodemu_phase5_test.img";
  std::error_code ec;
  std::filesystem::remove(disk_path, ec);
  if (!create_test_disk(disk_path, 4096)) {
    return expect_true(false, "failed to create temporary test disk for Phase 5");
  }

  ipodemu::IrqController irq;
  ipodemu::IdeController ide(irq);
  std::string attach_error;
  if (!ide.attach_disk(disk_path, &attach_error)) {
    std::filesystem::remove(disk_path, ec);
    return expect_true(false, "failed to attach IDE test disk for Phase 5: " + attach_error);
  }

  // Drive ATA read commands for MBR (LBA 0), partition table metadata (LBA 1), and deep volume zone (LBA 2048)
  issue_lba28_read(&ide, 0);     // MBR (LBA 0)
  issue_lba28_read(&ide, 1);     // partition table metadata (LBA 1..63)
  issue_lba28_read(&ide, 2048);  // deep volume zone (LBA >= 2048)

  const ipodemu::IdeRuntimeStats stats = ide.runtime_stats();

  if (!expect_true(stats.mbr_sector_reads >= 1, "Phase 5: mbr_sector_reads should be >= 1 after LBA 0 read")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }
  if (!expect_true(stats.partition_table_reads >= 1, "Phase 5: partition_table_reads should be >= 1 after metadata read")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }
  if (!expect_true(stats.deep_volume_reads >= 1, "Phase 5: deep_volume_reads should be >= 1 after deep volume read")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }

  std::filesystem::remove(disk_path, ec);
  return true;
}

bool test_phase6_bcm_display_driver_handshake() {
  ipodemu::Bcm2722Lcd lcd;

  // Set read address to kBcmaStatus (0x1FC)
  lcd.write32(0x20000, 0x1FC);
  const ipodemu::u32 status_init = lcd.read32(0x0000);
  if (!expect_true((status_init & 0x01u) != 0, "Phase 6: BCM status should report ready by default")) {
    return false;
  }

  // Write panel init command (0xFFFE0001) to command register 0x1F8
  lcd.write32(0x10000, 0x1F8);
  lcd.write32(0x00000, 0xFFFE0001u);

  const ipodemu::Bcm2722LcdRuntimeStats stats_after_cmd = lcd.runtime_stats();
  if (!expect_true(stats_after_cmd.bcma_command_writes >= 1, "Phase 6: BCM command write count should advance")) {
    return false;
  }

  // Issue LCD frame update via control register execution
  lcd.write32(0x10000, 0x1F8);
  lcd.write32(0x00000, 0xFFFF0000u);
  lcd.write32(0x30000, 0x31);

  const ipodemu::Bcm2722LcdRuntimeStats stats_final = lcd.runtime_stats();
  if (!expect_true(stats_final.command_exec_count >= 1, "Phase 6: BCM command execution count should advance")) {
    return false;
  }

  return true;
}

bool test_ide_write_and_lba48() {
  const std::filesystem::path disk_path = std::filesystem::temp_directory_path() /
                                          "ipodemu_phase_regression_ide.img";
  std::error_code ec;
  std::filesystem::remove(disk_path, ec);
  if (!create_test_disk(disk_path, 8)) {
    return expect_true(false, "failed to create temporary IDE test disk");
  }

  ipodemu::IrqController irq;
  ipodemu::IdeController ide(irq);
  std::string attach_error;
  if (!ide.attach_disk(disk_path, &attach_error)) {
    std::filesystem::remove(disk_path, ec);
    return expect_true(false, "failed to attach IDE test disk: " + attach_error);
  }

  // Verify HOB banked register visibility (used for LBA48 register banking in this model).
  ide.write32(0x20, 0x80);
  ide.write32(0x0C, 0x12);
  if (!expect_true(ide.read32(0x0C) == 0x12,
                   "IDE HOB-enabled register read should return high bank")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }
  ide.write32(0x20, 0x00);

  // Legacy LBA28 write/read on sector 1.
  ide.write32(0x08, 1);
  ide.write32(0x0C, 1);
  ide.write32(0x10, 0);
  ide.write32(0x14, 0);
  ide.write32(0x18, 0xE0);
  ide.write32(0x1C, 0x30);
  for (ipodemu::u32 i = 0; i < 256; ++i) {
    ide.write32(0x00, 0xA000u + i);
  }
  if (!expect_true((ide.read32(0x1C) & 0x01u) == 0,
                   "IDE LBA28 write should complete without error bit")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }

  ide.write32(0x08, 1);
  ide.write32(0x0C, 1);
  ide.write32(0x10, 0);
  ide.write32(0x14, 0);
  ide.write32(0x18, 0xE0);
  ide.write32(0x1C, 0x20);
  if (!expect_true(ide.read32(0x00) == 0xA000u,
                   "IDE LBA28 read should return first written word")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }

  ide.write32(0x400, 0x11223344u);
  ide.write32(0x404, 0x55667788u);
  ide.write32(0x408, 0xA5A5A5A5u);
  ide.write32(0x40C, 0x5A5A5A5Au);
  ide.write32(0x410, 0x00000000u);
  if (!expect_true(ide.read32(0x400) == 0x11223344u,
                   "IDE secondary timing register 0 should latch")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }
  if (!expect_true((ide.read32(0x410) & 0x1u) != 0,
                   "IDE secondary status register should expose ready bit")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }

  // LBA48 write/read on sector 2.
  ide.write32(0x20, 0x80); // high bank
  ide.write32(0x08, 0);
  ide.write32(0x0C, 0);
  ide.write32(0x10, 0);
  ide.write32(0x14, 0);
  ide.write32(0x20, 0x00); // low bank
  ide.write32(0x08, 1);
  ide.write32(0x0C, 2);
  ide.write32(0x10, 0);
  ide.write32(0x14, 0);
  ide.write32(0x18, 0xE0);
  ide.write32(0x1C, 0x34);
  for (ipodemu::u32 i = 0; i < 256; ++i) {
    ide.write32(0x00, 0xB000u + i);
  }
  if (!expect_true((ide.read32(0x1C) & 0x01u) == 0,
                   "IDE LBA48 write should complete without error bit")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }

  ide.write32(0x20, 0x80); // high bank
  ide.write32(0x08, 0);
  ide.write32(0x0C, 0);
  ide.write32(0x10, 0);
  ide.write32(0x14, 0);
  ide.write32(0x20, 0x00); // low bank
  ide.write32(0x08, 1);
  ide.write32(0x0C, 2);
  ide.write32(0x10, 0);
  ide.write32(0x14, 0);
  ide.write32(0x18, 0xE0);
  ide.write32(0x1C, 0x24);
  if (!expect_true(ide.read32(0x00) == 0xB000u,
                   "IDE LBA48 read should return first written word")) {
    std::filesystem::remove(disk_path, ec);
    return false;
  }

  std::filesystem::remove(disk_path, ec);
  return true;
}

} // namespace

int main() {
  bool ok = true;
  ok &= test_irq_ack_behavior();
  ok &= test_timer_channels_and_masking();
  ok &= test_bcm_lcd_framebuffer_update();
  ok &= test_clickwheel_packet_stream();
  ok &= test_clickwheel_acceleration_stream();
  ok &= test_clickwheel_button_ready_and_irq();
  ok &= test_ide_write_and_lba48();
  ok &= test_ide_identify_profile_and_mount_signals();
  ok &= test_cf_bridge_status_semantics();
  ok &= test_vector_remap_stub_updates_cache_ctl();
  ok &= test_soc_high_sequence_status();
  ok &= test_pp502x_dev_pll_and_cop_status();
  ok &= test_pp502x_gap_clock_dma_ready();
  ok &= test_cf_bridge_pp5002_decode();
  ok &= test_vector_table_write_read();
  ok &= test_soc_high_cache_operation_flush();
  ok &= test_phase5_osos_partition_and_boot_checkpoints();
  ok &= test_phase6_bcm_display_driver_handshake();

  if (ok) {
    std::cout << "phase_regression_tests: PASS\n";
    return 0;
  }

  std::cerr << "phase_regression_tests: FAIL\n";
  return 1;
}
