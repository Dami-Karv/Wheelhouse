#pragma once

#include "ipodemu/address_map.h"
#include "ipodemu/arm_cpu.h"
#include "ipodemu/boot_assets.h"
#include "ipodemu/boot_config.h"
#include "ipodemu/bus.h"
#include "ipodemu/bcm2722_lcd.h"
#include "ipodemu/cache_ctl_stub.h"
#include "ipodemu/cf_bridge_stub.h"
#include "ipodemu/gpio_wheel.h"
#include "ipodemu/hw700_stub.h"
#include "ipodemu/ide_controller.h"
#include "ipodemu/irq_controller.h"
#include "ipodemu/pp502x_vector_stub.h"
#include "ipodemu/pp502x_reg_stub.h"
#include "ipodemu/raz_wi_device.h"
#include "ipodemu/soc_high_regs_stub.h"
#include "ipodemu/timer_block.h"

#include <filesystem>
#include <string>

namespace ipodemu {

struct UiProgress {
  bool first_bcm_access = false;
  bool first_lcd_frame = false;
  u64 bcm_access_count = 0;
  u64 lcd_frames = 0;
  bool lcd_has_content = false;
};

struct BootCheckpointProgress {
  bool saw_firmware_pc = false;
  bool saw_runtime_ram_pc = false;
  bool saw_irq_asserted = false;

  bool saw_bcm_mmio = false;
  bool saw_bcm_cmdparam_write = false;
  bool saw_bcm_command_write = false;
  bool saw_bcm_command_exec = false;
  bool saw_bcm_control_poll = false;
  bool saw_bcm_data_write = false;
  bool saw_lcd_frame = false;

  bool saw_ide_command = false;
  bool saw_ide_identify = false;
  bool saw_ide_read = false;
  bool saw_ide_status_poll = false;
  bool saw_ide_mbr = false;
  bool saw_partition_metadata = false;
  bool saw_fs_header = false;
  bool saw_deep_volume = false;
  bool saw_filesystem_mount_path = false;

  bool osos_signature_portalplayer = false;
  bool osos_signature_rockbox = false;
  bool bootloader_main_entered_inferred = false;
  bool system_init_done_inferred = false;
  bool lcd_init_entered_inferred = false;
  bool lcd_init_exited_inferred = false;
  bool ata_init_entered_inferred = false;
  bool ata_init_exited_inferred = false;
  bool ata_get_identify = false;
  bool disk_mount_all_inferred = false;
  bool load_firmware_inferred = false;

  u64 instructions = 0;
  u32 pc = 0;
  u64 bcm_access_count = 0;
  u64 lcd_frames = 0;
  u64 ide_command_writes = 0;
  u64 ide_identify_commands = 0;
  u64 ide_read_commands = 0;
  u64 ide_status_reads = 0;
};

class Machine {
public:
  explicit Machine(BootConfig config);

  bool initialize(std::string* error_message);

  CpuRunResult run_for_instructions(u32 instruction_budget);

  void reset();

  bool save_state(const std::filesystem::path& state_path,
                  std::string* error_message) const;
  bool load_state(const std::filesystem::path& state_path,
                  std::string* error_message);
  bool dump_iram(const std::filesystem::path& out_path,
                 std::string* error_message) const;

  GpioWheel& input() { return gpio_; }
  const GpioWheel& input() const { return gpio_; }
  const Bcm2722Lcd& lcd() const { return lcd_; }
  const IdeController& ide() const { return ide_; }
  BootCheckpointProgress boot_checkpoints() const;
  UiProgress ui_progress() const {
    UiProgress p;
    p.bcm_access_count = lcd_.mmio_access_count();
    p.lcd_frames = lcd_.frame_counter();
    p.lcd_has_content = lcd_.had_content();
    p.first_bcm_access = p.bcm_access_count > 0;
    p.first_lcd_frame = p.lcd_frames > 0;
    return p;
  }

  u32 pc() const { return cpu_.pc(); }
  u64 instructions() const { return cpu_.executed_instructions(); }

  std::string format_cpu_registers_for_trace() const {
    return cpu_.format_cpu_registers_for_trace();
  }

private:
  BootConfig config_;

  IrqController irq_;
  TimerBlock timer_;
  Bcm2722Lcd lcd_;
  GpioWheel gpio_;
  IdeController ide_;
  Pp502xRegStub pp502x_lo_{kPp502xLoSize, Pp502xRegStub::Kind::LowWithMailbox};
  Pp502xRegStub pp502x_dev_{kPp502xDevSize, Pp502xRegStub::Kind::DevController};
  Pp502xRegStub pp502x_gap_{kPp502xGapSize, Pp502xRegStub::Kind::GapClockDma};
  CacheCtlStub pp502x_cache_ctl_;
  Pp502xVectorStub pp502x_vector_{pp502x_cache_ctl_};
  Hw700Stub hw700_;
  CfBridgeStub cf_bridge_;
  SocHighRegsStub soc_high_;
  Pp502xRegStub soc_gpio_{kPp502xSocGpioSize, Pp502xRegStub::Kind::Generic};
  Pp502xRegStub soc_periph_{kSocPeriphBandSize, Pp502xRegStub::Kind::Generic};
  RazWiDevice raz_wi_;

  Bus bus_;
  ArmCpu cpu_;

  bool initialized_ = false;
  u64 firmware_fingerprint_ = 0;
  u64 firmware_window_fingerprint_ = 0;

  bool checkpoint_saw_firmware_pc_ = false;
  bool checkpoint_saw_runtime_ram_pc_ = false;
  bool checkpoint_saw_irq_asserted_ = false;
  bool osos_signature_portalplayer_ = false;
  bool osos_signature_rockbox_ = false;
};

} // namespace ipodemu
