#pragma once

#include "ipodemu/boot_assets.h"
#include "ipodemu/exception.h"
#include "ipodemu/types.h"

#include <array>
#include <functional>
#include <string>
#include <vector>

struct uc_struct;
typedef struct uc_struct uc_engine;

namespace ipodemu {

class Bus;
class CacheCtlStub;
class SocHighRegsStub;

struct CpuRunResult {
  bool ok = true;
  bool trapped = false;
  u32 instructions_executed = 0;
  ExceptionType trap_type = ExceptionType::undefined_instruction;
  std::string message;
};

/*
 * CP15 shadow register state.  The emulator does not actually enable address
 * translation; instead MCR writes are captured and MRC reads return the
 * stored value.  This lets the firmware believe the MMU is active while all
 * memory accesses stay flat-mapped through Unicorn.
 */
struct Cp15State {
  u32 id          = 0x41069460u;  // ARM946E-S main ID
  u32 cache_type  = 0x0F112112u;  // 4-way 4 KB I+D (ARM946)
  u32 control     = 0x00050078u;  // reset default (MMU off, caches off)
  u32 ttbr0       = 0;
  u32 ttbr1       = 0;
  u32 ttbcr       = 0;
  u32 dacr        = 0;
  u32 dfsr        = 0;
  u32 ifsr        = 0;
  u32 dfar        = 0;
  u32 ifar        = 0;
  u32 fcseidr     = 0;            // FCSE PID
  u32 contextidr  = 0;            // Context ID
  u32 tpidrurw    = 0;            // User R/W Thread ID
  u32 tpidruro    = 0;            // User R/O Thread ID
  u32 tpidrprw    = 0;            // Privileged Thread ID
};

struct ArmCpuState {
  std::array<u32, 16> regs = {};
  u32 cpsr = 0;
  u32 spsr = 0;
  u64 executed_instructions = 0;
  Cp15State cp15;
  std::vector<u8> ram;
  std::vector<u8> iram;
  std::vector<u8> firmware;
};

class ArmCpu {
public:
  ArmCpu();
  ~ArmCpu();

  ArmCpu(const ArmCpu&) = delete;
  ArmCpu& operator=(const ArmCpu&) = delete;

  bool initialize(const BootAssets& assets, Bus& bus, CacheCtlStub& cache_ctl,
                  bool ui_fastlane, bool boot_entry_dram,
                  std::function<bool()> irq_pending,
                  std::string* error_message);

  void reset_to_boot_vector();
  CpuRunResult run_instructions(u32 instruction_count);
  void take_exception(ExceptionType type);
  bool take_irq();

  u32 pc() const;
  u64 executed_instructions() const { return executed_instructions_; }

  /* Multi-line R0..PC, CPSR for --trace-until-event diagnostics. */
  std::string format_cpu_registers_for_trace() const;

  bool snapshot(ArmCpuState* out, std::string* error_message) const;
  bool restore(const ArmCpuState& state, std::string* error_message);
  bool sync_mmap_shadow(const SocHighRegsStub& soc_high, std::string* error_message);
  bool write_memory(u32 address, const void* data, std::size_t size,
                    std::string* error_message);
  bool dump_iram(std::vector<u8>* out, std::string* error_message) const;

private:
  struct UnicornApi;
  struct MmioBinding {
    Bus* bus = nullptr;
    u32 base = 0;
    ArmCpu* cpu = nullptr;
  };

  static uint64_t mmio_read_cb(uc_engine* uc, uint64_t offset, unsigned size,
                               void* user_data);
  static void mmio_write_cb(uc_engine* uc, uint64_t offset, unsigned size,
                            uint64_t value, void* user_data);
  static bool invalid_mem_cb(uc_engine* uc, int type, uint64_t address, int size,
                             int64_t value, void* user_data);
  static void mem_write_hook_cb(uc_engine* uc, int type, uint64_t address, int size,
                                int64_t value, void* user_data);
  static bool invalid_insn_cb(uc_engine* uc, void* user_data);
  static bool is_cp15_instruction(u32 insn);
  bool handle_cp15_instruction(uc_engine* uc, u32 pc, u32 insn);
  static void code_hook_cb(uc_engine* uc, uint64_t address, uint32_t size,
                           void* user_data);
  bool maybe_accelerate_fastlane_boot_loop(uc_engine* uc, u32 pc);

  bool map_ram(std::string* error_message);
  bool map_iram(std::string* error_message);
  bool map_rom_and_firmware(const BootAssets& assets, std::string* error_message);
  bool capture_low_window_boot_image(std::string* error_message);
  bool map_mmio(Bus& bus, std::string* error_message);
  bool apply_low_window_shadow(u32 source_base, std::string* error_message);
  bool restore_low_window_boot_image(std::string* error_message);
  void mirror_write_to_active_aliases(u32 address, unsigned size, u64 value);
  static u32 exception_vector_address(ExceptionType type);
  static u64 page_align_up(u64 size);
  u32 current_vector_base() const;

  UnicornApi* api_ = nullptr;
  uc_engine* uc_ = nullptr;
  CacheCtlStub* cache_ctl_ = nullptr;

  std::vector<u8> low_window_boot_image_;
  bool low_window_shadow_active_ = false;
  u32 low_window_shadow_source_base_ = 0;
  u64 last_mmap_shadow_generation_ = 0;
  bool in_alias_mirror_ = false;
  u64 firmware_mapped_size_ = 0;
  std::vector<u8> sdram_backing_;
  bool ui_fastlane_ = false;
  bool boot_entry_dram_ = true;
  u32 fastlane_waitlist_spin_hits_ = 0;
  u32 fastlane_bytepump_hits_ = 0;
  u32 fastlane_invalid_insn_skips_ = 0;
  u32 fastlane_last_pc_ = 0;
  u32 fastlane_same_pc_hits_ = 0;
  bool auto_skipped_ipod_header_ = false;
  bool handoff_probe_emitted_ = false;

  bool pending_trap_ = false;
  ExceptionType pending_trap_type_ = ExceptionType::undefined_instruction;
  std::string pending_trap_message_;
  std::function<bool()> irq_pending_;
  bool stop_on_pending_irq_ = false;
  u32 run_instruction_count_ = 0;

  u64 executed_instructions_ = 0;
  Cp15State cp15_;

  std::vector<MmioBinding> mmio_bindings_;
};

} // namespace ipodemu
