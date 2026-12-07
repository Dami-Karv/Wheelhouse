#include "ipodemu/boot_config.h"
#include "ipodemu/compat_tests.h"
#include "ipodemu/frontend_win32.h"
#include "ipodemu/ipg_ingest.h"
#include "ipodemu/machine.h"
#include "ipodemu/trace_remediation.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {

enum class FrontendMode { cli, win32 };

void print_usage(const char* argv0) {
  const char* prog = (argv0 != nullptr && argv0[0] != '\0') ? argv0 : "ipodemu";
  std::cout << "Usage: " << prog << " [options]\n\n";
  std::cout << "Boot / media:\n";
  std::cout << "  --rom <path>          low-window ROM image (optional)\n";
  std::cout << "  --firmware <path>     firmware payload at 0x10000000 (required)\n";
  std::cout << "  --disk <path>         IDE disk image backing store\n";
  std::cout << "  --fs-root <path>      emulated filesystem root (IPG ingest, compat)\n";
  std::cout << "  --assets-root <dir>   folder with firmware.bin, disk.img, emulated_fs/\n";
  std::cout << "  --timer-ticks-per-insn <n>  timer ticks advanced per CPU instruction "
               "(default: 8)\n";
  std::cout << "  --ui-fastlane               force known early-boot poll loops to progress\n";
  std::cout << "  --machine-profile loader2-video  seed PP5022/iPod Video sysinfo for iPodLoader2\n";
  std::cout << "  --machine-profile apple-of-5g    seed PP5022/iPod Video ROM handoff for Apple OF\n";
  std::cout << "  --boot-entry dram|vectors   reset PC at DRAM_START or low vectors (default: dram)\n";
  std::cout << "  --load-state-at-start <p>   restore save-state before running trace/frontend\n";
  std::cout << "  --menu-fastpath             start from cached/generated post-ATA state\n";
  std::cout << "  --menu-fastpath-state <p>   override menu-fastpath state file path\n";
  std::cout << "  --menu-fastpath-regen       regenerate menu-fastpath state even if cached\n";
  std::cout << "  --save-state-on-ui-progress <p> save once first UI progress is reached\n";
  std::cout << "  --assert-first-bcm-access   fail run unless BCM MMIO is reached\n";
  std::cout << "  --assert-first-lcd-frame    fail run unless LCD frame counter advances\n";
  std::cout << "  --boot-checkpoints         print staged boot checkpoint transitions\n";
  std::cout << "\nRun modes:\n";
  std::cout << "  --frontend cli|win32  default: cli\n";
  std::cout << "  --trace-until-event   single-step until fault or PC stall\n";
  std::cout << "  --auto-trace          implies --trace-until-event; raises step budget\n";
  std::cout << "  --trace-max-steps <n> max single-steps for trace mode\n";
  std::cout << "  --trace-batch-insn <n> instructions per trace iteration (default 1)\n";
  std::cout << "  --trace-stall-threshold <n>  consecutive steps same PC => stall\n";
  std::cout << "  --trace-ignore-swi     continue trace after software interrupt traps\n";
  std::cout << "  --mmio-trace <path>   write MMIO R/W trace to file\n";
  std::cout << "  --mmio-trace-limit <n> max trace lines (0 = unlimited)\n";
  std::cout << "  --pc-trace <path>     write executed PC samples (trace mode)\n";
  std::cout << "  --pc-trace-limit <n>  max PC samples (0 = unlimited)\n";
  std::cout << "  --dump-iram <path>    dump IRAM bytes on trace exit\n";
  std::cout << "\nTrace workflow: --auto-trace [--assets-root ...] -> first fault prints\n";
  std::cout << "  registers + which source file to extend; fix; repeat until FW idles.\n";
  std::cout << "  --run-compat-tests    IPG manifest smoke tests\n";
  std::cout << "  --ingest-only         exit after IPG ingest (with ingest flags)\n";
  std::cout << "\n  -h, --help            show this help\n";
}

void print_cli_help() {
  std::cout << "Commands:\n";
  std::cout << "  step <n>   - run n instructions\n";
  std::cout << "  wheel <v>  - set wheel sample (0..127)\n";
  std::cout << "  touch <0|1>- set wheel touch flag\n";
  std::cout << "  btn <mask> - set button bitmask\n";
  std::cout << "  status     - show PC and executed instruction count\n";
  std::cout << "  savestate [path] - save emulator state\n";
  std::cout << "  loadstate [path] - load emulator state\n";
  std::cout << "  reset      - reset CPU to boot vector\n";
  std::cout << "  quit       - exit\n";
}

bool parse_u32(const std::string& token, unsigned* out) {
  try {
    *out = static_cast<unsigned>(std::stoul(token, nullptr, 0));
    return true;
  } catch (...) {
    return false;
  }
}

bool parse_u64(const std::string& token, std::uint64_t* out) {
  try {
    *out = static_cast<std::uint64_t>(std::stoull(token, nullptr, 0));
    return true;
  } catch (...) {
    return false;
  }
}

std::string trim_ascii(std::string value) {
  std::size_t start = 0;
  while (start < value.size() &&
         (value[start] == ' ' || value[start] == '\t' || value[start] == '\r')) {
    ++start;
  }
  std::size_t end = value.size();
  while (end > start &&
         (value[end - 1] == ' ' || value[end - 1] == '\t' || value[end - 1] == '\r')) {
    --end;
  }
  return value.substr(start, end - start);
}

std::string format_boot_checkpoint_summary(const ipodemu::BootCheckpointProgress& cp) {
  std::vector<std::string> names;
  if (cp.saw_firmware_pc) names.push_back("firmware-pc");
  if (cp.saw_runtime_ram_pc) names.push_back("runtime-ram");
  if (cp.saw_irq_asserted) names.push_back("irq-asserted");
  if (cp.saw_bcm_mmio) names.push_back("bcm-mmio");
  if (cp.saw_bcm_cmdparam_write) names.push_back("bcm-cmdparam-write");
  if (cp.saw_bcm_command_write) names.push_back("bcm-command-write");
  if (cp.saw_bcm_command_exec) names.push_back("bcm-command-exec");
  if (cp.saw_bcm_control_poll) names.push_back("bcm-control-poll");
  if (cp.saw_bcm_data_write) names.push_back("bcm-data-write");
  if (cp.saw_lcd_frame) names.push_back("lcd-frame");
  if (cp.saw_ide_command) names.push_back("ide-command");
  if (cp.saw_ide_identify) names.push_back("ide-identify");
  if (cp.saw_ide_read) names.push_back("ide-read");
  if (cp.saw_ide_status_poll) names.push_back("ide-status-poll");
  if (cp.saw_ide_mbr) names.push_back("ide-mbr");
  if (cp.saw_partition_metadata) names.push_back("partition-meta");
  if (cp.saw_fs_header) names.push_back("fs-header");
  if (cp.saw_deep_volume) names.push_back("deep-volume");
  if (cp.saw_filesystem_mount_path) names.push_back("filesystem-mount-path");
  if (cp.osos_signature_portalplayer) names.push_back("osos-sig-portalplayer");
  if (cp.osos_signature_rockbox) names.push_back("osos-sig-rockbox");
  if (cp.bootloader_main_entered_inferred) names.push_back("bootloader-main-entered(inferred)");
  if (cp.system_init_done_inferred) names.push_back("system-init-done(inferred)");
  if (cp.lcd_init_entered_inferred) names.push_back("lcd-init-entered(inferred)");
  if (cp.lcd_init_exited_inferred) names.push_back("lcd-init-exited(inferred)");
  if (cp.ata_init_entered_inferred) names.push_back("ata-init-entered(inferred)");
  if (cp.ata_init_exited_inferred) names.push_back("ata-init-exited(inferred)");
  if (cp.ata_get_identify) names.push_back("ata-get-identify");
  if (cp.disk_mount_all_inferred) names.push_back("disk-mount-all(inferred)");
  if (cp.load_firmware_inferred) names.push_back("load-firmware(inferred)");

  if (names.empty()) {
    return "none";
  }

  std::ostringstream out;
  for (std::size_t i = 0; i < names.size(); ++i) {
    if (i != 0) {
      out << ",";
    }
    out << names[i];
  }
  return out.str();
}

void print_boot_checkpoint_transition(const char* name,
                                     bool before,
                                     bool after,
                                     const ipodemu::BootCheckpointProgress& cp) {
  if (before || !after || name == nullptr) {
    return;
  }
  std::cout << "trace: checkpoint " << name << " reached at pc=0x" << std::hex << cp.pc
            << std::dec << " instructions=" << cp.instructions << "\n";
}

void print_boot_checkpoint_deltas(const ipodemu::BootCheckpointProgress& before,
                                  const ipodemu::BootCheckpointProgress& after) {
  print_boot_checkpoint_transition("firmware-pc", before.saw_firmware_pc,
                                   after.saw_firmware_pc, after);
  print_boot_checkpoint_transition("runtime-ram", before.saw_runtime_ram_pc,
                                   after.saw_runtime_ram_pc, after);
  print_boot_checkpoint_transition("irq-asserted", before.saw_irq_asserted,
                                   after.saw_irq_asserted, after);
  print_boot_checkpoint_transition("bcm-mmio", before.saw_bcm_mmio,
                                   after.saw_bcm_mmio, after);
  print_boot_checkpoint_transition("bcm-cmdparam-write", before.saw_bcm_cmdparam_write,
                                   after.saw_bcm_cmdparam_write, after);
  print_boot_checkpoint_transition("bcm-command-write", before.saw_bcm_command_write,
                                   after.saw_bcm_command_write, after);
  print_boot_checkpoint_transition("bcm-command-exec", before.saw_bcm_command_exec,
                                   after.saw_bcm_command_exec, after);
  print_boot_checkpoint_transition("bcm-control-poll", before.saw_bcm_control_poll,
                                   after.saw_bcm_control_poll, after);
  print_boot_checkpoint_transition("bcm-data-write", before.saw_bcm_data_write,
                                   after.saw_bcm_data_write, after);
  print_boot_checkpoint_transition("lcd-frame", before.saw_lcd_frame,
                                   after.saw_lcd_frame, after);
  print_boot_checkpoint_transition("ide-command", before.saw_ide_command,
                                   after.saw_ide_command, after);
  print_boot_checkpoint_transition("ide-identify", before.saw_ide_identify,
                                   after.saw_ide_identify, after);
  print_boot_checkpoint_transition("ide-read", before.saw_ide_read,
                                   after.saw_ide_read, after);
  print_boot_checkpoint_transition("ide-status-poll", before.saw_ide_status_poll,
                                   after.saw_ide_status_poll, after);
  print_boot_checkpoint_transition("ide-mbr", before.saw_ide_mbr,
                                   after.saw_ide_mbr, after);
  print_boot_checkpoint_transition("partition-meta", before.saw_partition_metadata,
                                   after.saw_partition_metadata, after);
  print_boot_checkpoint_transition("fs-header", before.saw_fs_header,
                                   after.saw_fs_header, after);
  print_boot_checkpoint_transition("deep-volume", before.saw_deep_volume,
                                   after.saw_deep_volume, after);
  print_boot_checkpoint_transition("filesystem-mount-path",
                                   before.saw_filesystem_mount_path,
                                   after.saw_filesystem_mount_path, after);
  print_boot_checkpoint_transition("bootloader-main-entered(inferred)",
                                   before.bootloader_main_entered_inferred,
                                   after.bootloader_main_entered_inferred, after);
  print_boot_checkpoint_transition("system-init-done(inferred)",
                                   before.system_init_done_inferred,
                                   after.system_init_done_inferred, after);
  print_boot_checkpoint_transition("lcd-init-entered(inferred)",
                                   before.lcd_init_entered_inferred,
                                   after.lcd_init_entered_inferred, after);
  print_boot_checkpoint_transition("lcd-init-exited(inferred)",
                                   before.lcd_init_exited_inferred,
                                   after.lcd_init_exited_inferred, after);
  print_boot_checkpoint_transition("ata-init-entered(inferred)",
                                   before.ata_init_entered_inferred,
                                   after.ata_init_entered_inferred, after);
  print_boot_checkpoint_transition("ata-init-exited(inferred)",
                                   before.ata_init_exited_inferred,
                                   after.ata_init_exited_inferred, after);
  print_boot_checkpoint_transition("ata-get-identify",
                                   before.ata_get_identify,
                                   after.ata_get_identify, after);
  print_boot_checkpoint_transition("disk-mount-all(inferred)",
                                   before.disk_mount_all_inferred,
                                   after.disk_mount_all_inferred, after);
  print_boot_checkpoint_transition("load-firmware(inferred)",
                                   before.load_firmware_inferred,
                                   after.load_firmware_inferred, after);
}

int run_cli(ipodemu::Machine& machine, const std::string& default_state_file,
            bool boot_checkpoints) {
  print_cli_help();

  std::string cmd;
  while (true) {
    std::cout << "> ";
    if (!(std::cin >> cmd)) {
      break;
    }

    if (cmd == "quit") {
      break;
    }

    if (cmd == "step") {
      std::string token;
      std::cin >> token;
      unsigned steps = 0;
      if (!parse_u32(token, &steps)) {
        std::cout << "invalid step count\n";
        continue;
      }

      const ipodemu::CpuRunResult result = machine.run_for_instructions(steps);
      if (!result.ok) {
        std::cout << "run failed: " << result.message << "\n";
      } else if (result.trapped) {
        std::cout << "trap handled: " << result.message << "\n";
      } else {
        std::cout << "ran " << steps << " instructions\n";
      }
      continue;
    }

    if (cmd == "wheel") {
      std::string token;
      std::cin >> token;
      unsigned value = 0;
      if (!parse_u32(token, &value)) {
        std::cout << "invalid wheel value\n";
        continue;
      }
      machine.input().set_wheel_value(value);
      std::cout << "wheel=" << (value & 0x7fU) << "\n";
      continue;
    }

    if (cmd == "touch") {
      std::string token;
      std::cin >> token;
      unsigned value = 0;
      if (!parse_u32(token, &value)) {
        std::cout << "invalid touch value\n";
        continue;
      }
      machine.input().set_wheel_touched(value != 0);
      std::cout << "touch=" << (value != 0 ? 1 : 0) << "\n";
      continue;
    }

    if (cmd == "btn") {
      std::string token;
      std::cin >> token;
      unsigned mask = 0;
      if (!parse_u32(token, &mask)) {
        std::cout << "invalid button mask\n";
        continue;
      }
      machine.input().set_buttons(mask);
      std::cout << "buttons=0x" << std::hex << mask << std::dec << "\n";
      continue;
    }

    if (cmd == "status") {
      const ipodemu::UiProgress ui = machine.ui_progress();
      std::cout << "pc=0x" << std::hex << machine.pc() << std::dec
                << " instructions=" << machine.instructions()
                << " lcd_frames=" << machine.lcd().frame_counter()
                << " lcd_content=" << (machine.lcd().had_content() ? 1 : 0)
                << " bcm_access=" << ui.bcm_access_count << "\n";
      if (boot_checkpoints) {
        const ipodemu::BootCheckpointProgress cp = machine.boot_checkpoints();
        std::cout << "checkpoints: " << format_boot_checkpoint_summary(cp) << "\n";
      }
      continue;
    }

    if (cmd == "savestate") {
      std::string remainder;
      std::getline(std::cin, remainder);
      std::string path = trim_ascii(remainder);
      if (path.empty()) {
        path = default_state_file;
      }
      std::string state_error;
      if (machine.save_state(path, &state_error)) {
        std::cout << "state saved: " << path << "\n";
      } else {
        std::cout << "state save failed: " << state_error << "\n";
      }
      continue;
    }

    if (cmd == "loadstate") {
      std::string remainder;
      std::getline(std::cin, remainder);
      std::string path = trim_ascii(remainder);
      if (path.empty()) {
        path = default_state_file;
      }
      std::string state_error;
      if (machine.load_state(path, &state_error)) {
        std::cout << "state loaded: " << path << "\n";
      } else {
        std::cout << "state load failed: " << state_error << "\n";
      }
      continue;
    }

    if (cmd == "reset") {
      machine.reset();
      std::cout << "reset\n";
      continue;
    }

    print_cli_help();
  }

  return 0;
}

constexpr unsigned kMenuFastpathWarmupMaxInstructions = 20000000u;
constexpr unsigned kMenuFastpathWarmupBatch = 256u;
constexpr unsigned kMenuFastpathStableInstructions = 8192u;
constexpr unsigned kMenuFastpathResumeProbeMaxInstructions = 16384u;
constexpr unsigned kMenuFastpathResumeProbeBatch = 64u;
constexpr unsigned kMenuFastpathBcmGateMaxInstructions = 1000000u;
constexpr unsigned kMenuFastpathBcmGateBatch = 128u;

std::uint64_t fnv1a64_bytes(const std::string& text) {
  std::uint64_t h = 0xcbf29ce484222325ull;
  for (unsigned char c : text) {
    h ^= static_cast<std::uint64_t>(c);
    h *= 0x100000001b3ull;
  }
  return h;
}

std::string hex64(std::uint64_t value) {
  char out[17] = {};
  std::snprintf(out, sizeof(out), "%016llx",
                static_cast<unsigned long long>(value));
  return std::string(out);
}

std::string file_identity_token(const std::filesystem::path& path) {
  if (path.empty()) {
    return "none";
  }

  std::error_code ec;
  const std::filesystem::path abs = std::filesystem::absolute(path, ec);
  const std::filesystem::path normalized =
      ec ? path.lexically_normal() : abs.lexically_normal();

  std::ostringstream payload;
  payload << normalized.string();

  ec.clear();
  const bool exists = std::filesystem::exists(path, ec) && !ec;
  if (exists) {
    ec.clear();
    const auto size = std::filesystem::file_size(path, ec);
    payload << "|size=" << (ec ? 0ull : static_cast<unsigned long long>(size));
    ec.clear();
    const auto mtime = std::filesystem::last_write_time(path, ec);
    const auto ticks = ec ? 0ll : mtime.time_since_epoch().count();
    payload << "|mtime=" << static_cast<long long>(ticks);
  } else {
    payload << "|missing";
  }

  return hex64(fnv1a64_bytes(payload.str()));
}

std::filesystem::path default_menu_fastpath_state_path(
    const ipodemu::BootConfig& config) {
  const std::string fw_token = file_identity_token(config.firmware_path);
  const std::string disk_token = file_identity_token(config.disk_path);
  return std::filesystem::path("assets") / "cache" /
         ("menu_fastpath_postata_fw_" + fw_token + "_disk_" + disk_token + ".bin");
}

bool is_post_ata_ready(const ipodemu::BootCheckpointProgress& cp) {
  return cp.ata_get_identify && cp.saw_ide_read && cp.saw_partition_metadata;
}

bool is_boot_stub_pc(std::uint32_t pc) {
  return pc >= ipodemu::kFirmwareBase &&
         pc < (ipodemu::kFirmwareBase + 0x2000u);
}

bool is_runtime_resume_pc(std::uint32_t pc) {
  const bool in_ram = pc >= ipodemu::kRamBase &&
                      pc < (ipodemu::kRamBase + ipodemu::kRamSize);
  const bool in_iram = pc >= ipodemu::kIramBase &&
                       pc < (ipodemu::kIramBase + ipodemu::kIramSize);
  return (in_ram || in_iram) && !is_boot_stub_pc(pc);
}

bool ensure_state_parent_directory(const std::filesystem::path& state_path,
                                   std::string* error_message) {
  const std::filesystem::path parent = state_path.parent_path();
  if (parent.empty()) {
    return true;
  }
  std::error_code ec;
  std::filesystem::create_directories(parent, ec);
  if (ec) {
    if (error_message != nullptr) {
      *error_message = "failed creating parent directory: " + parent.string();
    }
    return false;
  }
  return true;
}

bool generate_menu_fastpath_state(ipodemu::Machine& machine,
                                  const std::filesystem::path& state_path,
                                  bool boot_checkpoints,
                                  std::string* error_message) {
  unsigned stepped = 0;
  unsigned stable_runtime_window = 0;
  while (stepped < kMenuFastpathWarmupMaxInstructions) {
    const ipodemu::BootCheckpointProgress cp = machine.boot_checkpoints();
    const bool stable_now =
        is_post_ata_ready(cp) && is_runtime_resume_pc(machine.pc());
    if (stable_now) {
      stable_runtime_window += kMenuFastpathWarmupBatch;
    } else {
      stable_runtime_window = 0;
    }

    if (stable_runtime_window >= kMenuFastpathStableInstructions) {
      if (!machine.save_state(state_path, error_message)) {
        return false;
      }
      std::cout << "menu-fastpath: checkpoint reached at pc=0x" << std::hex << cp.pc
                << std::dec << " instructions=" << cp.instructions
                << " stable_window_insn=" << stable_runtime_window << "\n";
      return true;
    }

    const unsigned batch =
        std::min(kMenuFastpathWarmupBatch,
                 kMenuFastpathWarmupMaxInstructions - stepped);
    const ipodemu::CpuRunResult slice = machine.run_for_instructions(batch);
    if (!slice.ok) {
      if (error_message != nullptr) {
        *error_message = "warmup run failed: " + slice.message;
      }
      return false;
    }
    if (slice.trapped) {
      if (error_message != nullptr) {
        *error_message = "warmup trap before post-ATA checkpoint: " + slice.message;
      }
      return false;
    }
    stepped += batch;
  }

  const ipodemu::BootCheckpointProgress cp = machine.boot_checkpoints();
  if (error_message != nullptr) {
    *error_message = "post-ATA checkpoint not reached within warmup budget (pc=0x" +
                     [&]() {
                       std::ostringstream out;
                       out << std::hex << cp.pc;
                       return out.str();
                     }() +
                     ", instructions=" + std::to_string(cp.instructions) + ")";
    if (boot_checkpoints) {
      *error_message += " checkpoints=" + format_boot_checkpoint_summary(cp);
    }
  }
  return false;
}

bool validate_menu_fastpath_runtime_resume(ipodemu::Machine& machine,
                                           std::string* error_message) {
  unsigned stepped = 0;
  while (stepped < kMenuFastpathResumeProbeMaxInstructions) {
    const std::uint32_t pc = machine.pc();
    if (is_boot_stub_pc(pc)) {
      if (error_message != nullptr) {
        *error_message = "resume probe entered boot stub at pc=0x" + [&]() {
          std::ostringstream out;
          out << std::hex << pc;
          return out.str();
        }();
      }
      return false;
    }

    const unsigned batch =
        std::min(kMenuFastpathResumeProbeBatch,
                 kMenuFastpathResumeProbeMaxInstructions - stepped);
    const ipodemu::CpuRunResult slice = machine.run_for_instructions(batch);
    if (!slice.ok) {
      if (error_message != nullptr) {
        *error_message = "resume probe run failed: " + slice.message;
      }
      return false;
    }
    if (slice.trapped) {
      if (error_message != nullptr) {
        *error_message = "resume probe trapped: " + slice.message;
      }
      return false;
    }
    stepped += batch;
  }
  return true;
}

bool validate_menu_fastpath_bcm_gate(ipodemu::Machine& machine,
                                     std::string* error_message) {
  const ipodemu::UiProgress start = machine.ui_progress();
  if (start.first_bcm_access) {
    return true;
  }

  unsigned stepped = 0;
  while (stepped < kMenuFastpathBcmGateMaxInstructions) {
    const unsigned batch =
        std::min(kMenuFastpathBcmGateBatch,
                 kMenuFastpathBcmGateMaxInstructions - stepped);
    const ipodemu::CpuRunResult slice = machine.run_for_instructions(batch);
    if (!slice.ok) {
      if (error_message != nullptr) {
        *error_message = "BCM gate run failed: " + slice.message;
      }
      return false;
    }
    if (slice.trapped) {
      if (error_message != nullptr) {
        *error_message = "BCM gate trapped before first BCM MMIO: " +
                         slice.message;
      }
      return false;
    }
    stepped += batch;
    if (machine.ui_progress().first_bcm_access) {
      return true;
    }
  }

  if (error_message != nullptr) {
    *error_message = "BCM gate timeout: no BCM MMIO within " +
                     std::to_string(kMenuFastpathBcmGateMaxInstructions) +
                     " instructions";
  }
  return false;
}

bool validate_menu_fastpath_state_file(const ipodemu::BootConfig& config,
                                       const std::filesystem::path& state_path,
                                       std::string* error_message) {
  ipodemu::Machine probe_machine(config);
  std::string init_error;
  if (!probe_machine.initialize(&init_error)) {
    if (error_message != nullptr) {
      *error_message = "probe init failed: " + init_error;
    }
    return false;
  }

  std::string load_error;
  if (!probe_machine.load_state(state_path, &load_error)) {
    if (error_message != nullptr) {
      *error_message = "state load failed: " + load_error;
    }
    return false;
  }

  std::string resume_error;
  if (!validate_menu_fastpath_runtime_resume(probe_machine, &resume_error)) {
    if (error_message != nullptr) {
      *error_message = resume_error;
    }
    return false;
  }

  std::string bcm_error;
  if (!validate_menu_fastpath_bcm_gate(probe_machine, &bcm_error)) {
    if (error_message != nullptr) {
      *error_message = bcm_error;
    }
    return false;
  }

  return true;
}

} // namespace

int main(int argc, char** argv) {
  ipodemu::BootConfig config = ipodemu::BootConfig::defaults();
  FrontendMode frontend_mode = FrontendMode::cli;
  ipodemu::FrontendOptions frontend_options;

  std::vector<std::filesystem::path> ingest_ipg_files;
  std::filesystem::path ingest_ipg_dir;
  bool ingest_only = false;

  bool run_compat = false;
  std::filesystem::path compat_manifest_path;
  unsigned compat_steps = 10000;

  bool trace_until_event = false;
  bool auto_trace = false;
  unsigned trace_max_steps = 500000;
  unsigned trace_batch_insn = 1;
  unsigned trace_stall_threshold = 4096;
  bool trace_ignore_swi = false;
  bool assert_first_bcm_access = false;
  bool assert_first_lcd_frame = false;
  bool boot_checkpoints = false;
  std::filesystem::path pc_trace_path;
  std::uint64_t pc_trace_limit = 0;
  std::filesystem::path dump_iram_path;
  std::filesystem::path load_state_at_start;
  bool menu_fastpath = false;
  bool menu_fastpath_regen = false;
  std::filesystem::path menu_fastpath_state_override;
  std::filesystem::path save_state_on_ui_progress;

  std::filesystem::path assets_root;
  ipodemu::BootPathOverrides path_overrides;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "-h" || arg == "--help") {
      print_usage(argv[0]);
      return 0;
    }
    if (arg == "--assets-root" && i + 1 < argc) {
      assets_root = argv[++i];
      continue;
    }
    if (arg == "--timer-ticks-per-insn" && i + 1 < argc) {
      unsigned parsed = 0;
      if (parse_u32(argv[++i], &parsed)) {
        config.timer_ticks_per_instruction = parsed == 0 ? 1u : parsed;
      }
      continue;
    }
    if (arg == "--ui-fastlane") {
      config.ui_fastlane = true;
      continue;
    }
    if (arg == "--machine-profile" && i + 1 < argc) {
      const std::string profile = argv[++i];
      if (profile == "loader2-video") {
        config.ipodloader2_video_profile = true;
      } else if (profile == "apple-of-5g") {
        config.apple_of_5g_profile = true;
      } else {
        std::cerr << "unknown machine profile: " << profile << "\n";
        return 1;
      }
      continue;
    }
    if (arg == "--boot-entry" && i + 1 < argc) {
      const std::string mode = argv[++i];
      config.boot_entry_dram = (mode != "vectors");
      continue;
    }
    if (arg == "--firmware" && i + 1 < argc) {
      config.firmware_path = argv[++i];
      path_overrides.firmware = true;
      continue;
    }
    if (arg == "--rom" && i + 1 < argc) {
      config.rom_path = argv[++i];
      path_overrides.rom = true;
      continue;
    }
    if (arg == "--disk" && i + 1 < argc) {
      config.disk_path = argv[++i];
      path_overrides.disk = true;
      continue;
    }
    if (arg == "--fs-root" && i + 1 < argc) {
      config.fs_root = argv[++i];
      path_overrides.fs_root = true;
      continue;
    }
    if (arg == "--frontend" && i + 1 < argc) {
      const std::string mode = argv[++i];
      frontend_mode = (mode == "win32") ? FrontendMode::win32 : FrontendMode::cli;
      continue;
    }
    if (arg == "--replay-file" && i + 1 < argc) {
      frontend_options.replay_file = argv[++i];
      continue;
    }
    if (arg == "--state-file" && i + 1 < argc) {
      frontend_options.state_file = argv[++i];
      continue;
    }
    if (arg == "--ingest-ipg" && i + 1 < argc) {
      ingest_ipg_files.push_back(argv[++i]);
      continue;
    }
    if (arg == "--ingest-ipg-dir" && i + 1 < argc) {
      ingest_ipg_dir = argv[++i];
      continue;
    }
    if (arg == "--ingest-only") {
      ingest_only = true;
      continue;
    }
    if (arg == "--run-compat-tests") {
      run_compat = true;
      continue;
    }
    if (arg == "--compat-manifest" && i + 1 < argc) {
      compat_manifest_path = argv[++i];
      continue;
    }
    if (arg == "--compat-steps" && i + 1 < argc) {
      unsigned parsed = 0;
      if (parse_u32(argv[++i], &parsed)) {
        compat_steps = parsed;
      }
      continue;
    }
    if (arg == "--trace-until-event") {
      trace_until_event = true;
      continue;
    }
    if (arg == "--auto-trace") {
      auto_trace = true;
      trace_until_event = true;
      continue;
    }
    if (arg == "--trace-max-steps" && i + 1 < argc) {
      unsigned parsed = 0;
      if (parse_u32(argv[++i], &parsed)) {
        trace_max_steps = parsed;
      }
      continue;
    }
    if (arg == "--trace-batch-insn" && i + 1 < argc) {
      unsigned parsed = 0;
      if (parse_u32(argv[++i], &parsed)) {
        trace_batch_insn = std::max(1u, parsed);
      }
      continue;
    }
    if (arg == "--trace-stall-threshold" && i + 1 < argc) {
      unsigned parsed = 0;
      if (parse_u32(argv[++i], &parsed)) {
        trace_stall_threshold = parsed;
      }
      continue;
    }
    if (arg == "--trace-ignore-swi") {
      trace_ignore_swi = true;
      continue;
    }
    if (arg == "--assert-first-bcm-access") {
      assert_first_bcm_access = true;
      continue;
    }
    if (arg == "--assert-first-lcd-frame") {
      assert_first_lcd_frame = true;
      continue;
    }
    if (arg == "--boot-checkpoints") {
      boot_checkpoints = true;
      continue;
    }
    if (arg == "--pc-trace" && i + 1 < argc) {
      pc_trace_path = argv[++i];
      continue;
    }
    if (arg == "--pc-trace-limit" && i + 1 < argc) {
      std::uint64_t parsed = 0;
      if (parse_u64(argv[++i], &parsed)) {
        pc_trace_limit = parsed;
      }
      continue;
    }
    if (arg == "--dump-iram" && i + 1 < argc) {
      dump_iram_path = argv[++i];
      continue;
    }
    if (arg == "--load-state-at-start" && i + 1 < argc) {
      load_state_at_start = argv[++i];
      continue;
    }
    if (arg == "--menu-fastpath") {
      menu_fastpath = true;
      continue;
    }
    if (arg == "--menu-fastpath-state" && i + 1 < argc) {
      menu_fastpath_state_override = argv[++i];
      menu_fastpath = true;
      continue;
    }
    if (arg == "--menu-fastpath-regen") {
      menu_fastpath_regen = true;
      menu_fastpath = true;
      continue;
    }
    if (arg == "--save-state-on-ui-progress" && i + 1 < argc) {
      save_state_on_ui_progress = argv[++i];
      continue;
    }
    if (arg == "--mmio-trace" && i + 1 < argc) {
      config.mmio_trace_path = argv[++i];
      continue;
    }
    if (arg == "--mmio-trace-limit" && i + 1 < argc) {
      std::uint64_t parsed = 0;
      if (parse_u64(argv[++i], &parsed)) {
        config.mmio_trace_limit = parsed;
      }
      continue;
    }
  }

  if (!assets_root.empty()) {
    ipodemu::apply_assets_root_directory(assets_root, &config, path_overrides);
  }

  if (!ingest_ipg_dir.empty() && std::filesystem::exists(ingest_ipg_dir)) {
    for (const auto& entry : std::filesystem::directory_iterator(ingest_ipg_dir)) {
      if (entry.is_regular_file() && entry.path().extension() == ".ipg") {
        ingest_ipg_files.push_back(entry.path());
      }
    }
  }

  int ingest_failures = 0;
  if (!ingest_ipg_files.empty()) {
    ipodemu::IpgIngestOptions ingest_options;
    ingest_options.fs_root = config.fs_root;

    std::cout << "IPG ingest target fs root: " << config.fs_root.string() << "\n";
    for (const auto& ipg : ingest_ipg_files) {
      const ipodemu::IpgIngestResult ingest_result =
          ipodemu::ingest_ipg_file(ipg, ingest_options);
      if (!ingest_result.ok) {
        ++ingest_failures;
        std::cout << "[FAIL] " << ipg.string() << " :: " << ingest_result.message
                  << "\n";
      } else {
        std::cout << "[OK] " << ingest_result.record.title_id << " -> "
                  << ingest_result.record.games_ro_dir.string() << " ("
                  << ingest_result.record.mode << ")\n";
      }
    }
  }

  if (ingest_only) {
    return ingest_failures == 0 ? 0 : 1;
  }

  if (auto_trace) {
    trace_max_steps = std::max(trace_max_steps, 2000000u);
  }

  ipodemu::Machine machine(config);
  std::string init_error;
  if (!machine.initialize(&init_error)) {
    std::cerr << "Initialization failed: " << init_error << "\n";
    std::cerr << "Expected files:\n";
    if (!config.rom_path.empty()) {
      std::cerr << "  rom.bin      : " << config.rom_path.string()
                << " (optional when provided)\n";
    }
    std::cerr << "  firmware.bin : " << config.firmware_path.string() << " (required)\n";
    std::cerr << "  disk.img     : " << config.disk_path.string() << " (recommended)\n";
    std::cerr << "Tip: put firmware.bin + disk.img in one directory and run "
                  "--assets-root <dir> [--auto-trace].\n";
    return 1;
  }

  if (!load_state_at_start.empty()) {
    if (menu_fastpath) {
      std::cout << "menu-fastpath: ignored because --load-state-at-start is set\n";
    }
    std::string state_error;
    if (!machine.load_state(load_state_at_start, &state_error)) {
      std::cerr << "load-state-at-start failed: " << state_error << "\n";
      return 1;
    }
  } else if (menu_fastpath) {
    const std::filesystem::path fastpath_state_path =
        menu_fastpath_state_override.empty()
            ? default_menu_fastpath_state_path(config)
            : menu_fastpath_state_override;
    const bool cache_exists = std::filesystem::exists(fastpath_state_path);
    bool need_generate = menu_fastpath_regen || !cache_exists;
    bool fastpath_ready = false;

    std::cout << "menu-fastpath: state file " << fastpath_state_path.string()
              << (menu_fastpath_regen ? " (regen requested)" : "") << "\n";

    if (!need_generate) {
      std::cout << "menu-fastpath: validating cached state\n";
      std::string validate_error;
      if (!validate_menu_fastpath_state_file(config, fastpath_state_path,
                                             &validate_error)) {
        std::cout << "menu-fastpath: cached state validation failed: "
                  << validate_error << "\n";
        std::cout << "menu-fastpath: regenerating from full boot\n";
        need_generate = true;
      } else {
        std::string load_error;
        if (!machine.load_state(fastpath_state_path, &load_error)) {
          std::cout << "menu-fastpath: cached state load failed: " << load_error
                    << "\n";
          std::cout << "menu-fastpath: regenerating from full boot\n";
          need_generate = true;
        } else {
          std::cout << "menu-fastpath: loaded cached state\n";
          fastpath_ready = true;
        }
      }
    }

    if (need_generate) {
      std::string dir_error;
      if (!ensure_state_parent_directory(fastpath_state_path, &dir_error)) {
        std::cout << "menu-fastpath: " << dir_error << "\n";
        std::cout << "menu-fastpath: fallback to full boot\n";
      } else {
        std::cout << "menu-fastpath: generating post-ATA state\n";
        ipodemu::Machine warmup_machine(config);
        std::string warmup_error;
        if (!warmup_machine.initialize(&warmup_error)) {
          std::cout << "menu-fastpath: warmup machine init failed: "
                    << warmup_error << "\n";
          std::cout << "menu-fastpath: fallback to full boot\n";
        } else {
          std::string gen_error;
          if (!generate_menu_fastpath_state(warmup_machine, fastpath_state_path,
                                            boot_checkpoints, &gen_error)) {
            std::cout << "menu-fastpath: generation failed: " << gen_error << "\n";
            std::cout << "menu-fastpath: fallback to full boot\n";
          } else {
            std::cout << "menu-fastpath: validating generated state\n";
            std::string validate_error;
            if (!validate_menu_fastpath_state_file(config, fastpath_state_path,
                                                   &validate_error)) {
              std::cout << "menu-fastpath: generated state validation failed: "
                        << validate_error << "\n";
              std::cout << "menu-fastpath: fallback to full boot\n";
            } else {
              std::string load_error;
              if (!machine.load_state(fastpath_state_path, &load_error)) {
                std::cout << "menu-fastpath: generated state load failed: "
                          << load_error << "\n";
                std::cout << "menu-fastpath: fallback to full boot\n";
              } else {
                std::cout << "menu-fastpath: generated and loaded state\n";
                fastpath_ready = true;
              }
            }
          }
        }
      }
    }

    if (!fastpath_ready) {
      std::cout << "menu-fastpath: disabled for this run (using full boot path)\n";
    }
  }

  auto print_ui_progress = [&machine]() {
    const ipodemu::UiProgress ui = machine.ui_progress();
    std::cout << "trace: ui-progress bcm_access_count=" << ui.bcm_access_count
              << " lcd_frames=" << ui.lcd_frames
              << " lcd_content=" << (ui.lcd_has_content ? 1 : 0) << "\n";
  };

  auto print_boot_checkpoint_summary_once = [&machine]() {
    const ipodemu::BootCheckpointProgress cp = machine.boot_checkpoints();
    std::cout << "trace: boot-checkpoints " << format_boot_checkpoint_summary(cp)
              << " ide_cmd=" << cp.ide_command_writes
              << " ide_identify=" << cp.ide_identify_commands
              << " ide_read=" << cp.ide_read_commands
              << " ide_status_reads=" << cp.ide_status_reads
              << " bcm_mmio=" << cp.bcm_access_count
              << " lcd_frames=" << cp.lcd_frames << "\n";
  };

  auto enforce_ui_assertions = [&machine, assert_first_bcm_access,
                                assert_first_lcd_frame]() -> int {
    const ipodemu::UiProgress ui = machine.ui_progress();
    if (assert_first_bcm_access && !ui.first_bcm_access) {
      std::cerr << "assertion failed: first_bcm_access not reached\n";
      return 2;
    }
    if (assert_first_lcd_frame && !ui.first_lcd_frame) {
      std::cerr << "assertion failed: first_lcd_frame not reached\n";
      return 2;
    }
    return 0;
  };

  auto maybe_save_on_ui_progress = [&machine, &save_state_on_ui_progress]() {
    if (save_state_on_ui_progress.empty()) {
      return;
    }
    const ipodemu::UiProgress ui = machine.ui_progress();
    if (!ui.first_bcm_access && !ui.first_lcd_frame) {
      return;
    }
    std::string state_error;
    if (!machine.save_state(save_state_on_ui_progress, &state_error)) {
      std::cerr << "save-state-on-ui-progress failed: " << state_error << "\n";
      return;
    }
    std::cout << "trace: saved ui-progress state to "
              << save_state_on_ui_progress.string() << "\n";
    save_state_on_ui_progress.clear();
  };

  auto maybe_dump_iram = [&machine, &dump_iram_path]() -> bool {
    if (dump_iram_path.empty()) {
      return true;
    }
    std::string dump_error;
    if (!machine.dump_iram(dump_iram_path, &dump_error)) {
      std::cerr << "dump-iram failed: " << dump_error << "\n";
      return false;
    }
    std::cout << "trace: dumped iram to " << dump_iram_path.string() << "\n";
    return true;
  };

  if (trace_until_event) {
    if (auto_trace) {
      std::cout << "auto-trace: stepping after init (max " << trace_max_steps
                << " instructions, batch=" << trace_batch_insn
                << "). Use --trace-max-steps / --trace-batch-insn to tune.\n";
    }
    std::ofstream pc_trace_stream;
    std::uint64_t pc_trace_count = 0;
    if (!pc_trace_path.empty()) {
      pc_trace_stream.open(pc_trace_path, std::ios::out | std::ios::trunc);
      if (!pc_trace_stream) {
        std::cerr << "failed to open pc trace file: " << pc_trace_path.string() << "\n";
        return 1;
      }
    }
    auto last_pc = machine.pc();
    ipodemu::BootCheckpointProgress last_checkpoints = machine.boot_checkpoints();
    if (boot_checkpoints) {
      std::cout << "trace: boot-checkpoints start "
                << format_boot_checkpoint_summary(last_checkpoints) << "\n";
    }
    unsigned stall = 0;
    unsigned step_index = 0;
    while (step_index < trace_max_steps) {
      const auto before_pc = machine.pc();
      if (pc_trace_stream &&
          (pc_trace_limit == 0 || pc_trace_count < pc_trace_limit)) {
        pc_trace_stream << pc_trace_count << " step=" << step_index
                        << " pc=0x" << std::hex << before_pc << std::dec << "\n";
        ++pc_trace_count;
      }
      const unsigned batch =
          std::min(trace_batch_insn, trace_max_steps - step_index);
      const ipodemu::CpuRunResult slice = machine.run_for_instructions(batch);
      if (!slice.ok) {
        std::cout << "trace: run failed: " << slice.message << "\n";
        if (!maybe_dump_iram()) {
          return 1;
        }
        return 1;
      }
      if (boot_checkpoints) {
        const ipodemu::BootCheckpointProgress next_cp = machine.boot_checkpoints();
        print_boot_checkpoint_deltas(last_checkpoints, next_cp);
        last_checkpoints = next_cp;
      }
      maybe_save_on_ui_progress();

      if (slice.trapped) {
        if (trace_ignore_swi &&
            slice.trap_type == ipodemu::ExceptionType::software_interrupt) {
          step_index += batch;
          continue;
        }
        std::cout << "trace: first fault near step " << step_index
                  << " (instructions=" << machine.instructions() << "): "
                  << slice.message << "\n";
        std::cout << "trace: pc after exception delivery: 0x" << std::hex
                  << machine.pc() << std::dec << "\n";
        std::uint32_t fault_addr = 0;
        if (ipodemu::try_parse_abort_address_from_message(slice.message, &fault_addr)) {
          std::cout << ipodemu::trace_remediation_for_fault_address(fault_addr);
        } else {
          std::cout << "trace: (no VA parsed from message; see text above)\n";
        }
        std::cout << machine.format_cpu_registers_for_trace();
        print_ui_progress();
        if (boot_checkpoints) {
          print_boot_checkpoint_summary_once();
        }
        const int assert_code = enforce_ui_assertions();
        if (!maybe_dump_iram()) {
          return 1;
        }
        return assert_code == 0 ? 0 : assert_code;
      }

      const auto now_pc = machine.pc();
      // A batched trace can return at the same PC after making real progress
      // through a short loop (for example the OSOS startup memcpy loop). Only
      // diagnose a stalled PC when each observation represents exactly one
      // instruction; otherwise this is a periodic sampling alias, not a hang.
      if (batch == 1 && now_pc == last_pc) {
        stall += batch;
        if (stall >= trace_stall_threshold) {
          std::cout << "trace: stuck loop at pc=0x" << std::hex << now_pc << std::dec
                    << " after " << stall
                    << " single-instruction steps with no PC change\n";
          std::cout << ipodemu::trace_remediation_for_fault_address(now_pc);
          std::cout << machine.format_cpu_registers_for_trace();
          std::cout << "trace: if PC is in RAM, check Thumb bit, MMIO poll target, or "
                       "raise --trace-stall-threshold / timer scaling (timer_block.cpp).\n";
          print_ui_progress();
          if (boot_checkpoints) {
            print_boot_checkpoint_summary_once();
          }
          const int assert_code = enforce_ui_assertions();
          if (!maybe_dump_iram()) {
            return 1;
          }
          return assert_code == 0 ? 0 : assert_code;
        }
      } else {
        stall = 0;
        last_pc = now_pc;
      }
      step_index += batch;
    }

    std::cout << "trace: no fault or stall within " << trace_max_steps << " steps\n";
    std::cout << "trace: final pc=0x" << std::hex << machine.pc() << std::dec
              << " instructions=" << machine.instructions() << "\n";
    std::cout << machine.format_cpu_registers_for_trace();
    print_ui_progress();
    if (boot_checkpoints) {
      print_boot_checkpoint_summary_once();
    }
    std::cout.flush();
    std::cerr.flush();
    const int assert_code = enforce_ui_assertions();
    if (!maybe_dump_iram()) {
      std::fflush(stdout);
      std::fflush(stderr);
#ifdef _WIN32
      ::TerminateProcess(::GetCurrentProcess(), 1);
#else
      std::_Exit(1);
#endif
    }
    const int exit_code = (assert_code == 0 ? 0 : assert_code);
    std::fflush(stdout);
    std::fflush(stderr);
#ifdef _WIN32
    ::TerminateProcess(::GetCurrentProcess(), exit_code);
#else
    std::_Exit(exit_code);
#endif
  }

  if (run_compat) {
    const std::filesystem::path manifest =
        compat_manifest_path.empty()
            ? ipodemu::default_compat_manifest_path(config.fs_root)
            : compat_manifest_path;

    std::string compat_error;
    const ipodemu::CompatRunResult compat =
        ipodemu::run_compat_tests(machine, manifest, compat_steps, &compat_error);

    if (!compat_error.empty()) {
      std::cerr << "compat error: " << compat_error << "\n";
      return 1;
    }

    for (const auto& c : compat.cases) {
      std::cout << (c.passed ? "[PASS] " : "[FAIL] ") << c.title_id << " :: "
                << c.message << "\n";
    }
    std::cout << "compat summary: passed=" << compat.passed
              << " failed=" << compat.failed << "\n";

    return (compat.failed == 0 && ingest_failures == 0) ? 0 : 1;
  }

  std::cout << "ipodemu core initialized\n";
  if (!config.rom_path.empty()) {
    std::cout << "rom.bin: " << config.rom_path.string() << "\n";
  }
  std::cout << "firmware.bin: " << config.firmware_path.string() << "\n";
  std::cout << "disk.img: " << config.disk_path.string() << "\n";
  std::cout << "fs root: " << config.fs_root.string() << "\n";
  std::cout << "timer ticks/insn: " << config.timer_ticks_per_instruction << "\n";
  std::cout << "ui fastlane: " << (config.ui_fastlane ? "on" : "off") << "\n";
  std::cout << "boot entry: " << (config.boot_entry_dram ? "dram" : "vectors") << "\n";
  if (menu_fastpath) {
    const std::filesystem::path fastpath_state_path =
        menu_fastpath_state_override.empty()
            ? default_menu_fastpath_state_path(config)
            : menu_fastpath_state_override;
    std::cout << "menu fastpath: on (" << fastpath_state_path.string() << ")\n";
  }
  if (!config.mmio_trace_path.empty()) {
    std::cout << "mmio trace: " << config.mmio_trace_path.string()
              << " (limit=" << config.mmio_trace_limit << ")\n";
  }

  if (frontend_mode == FrontendMode::win32) {
    std::string frontend_error;
    const int code =
        ipodemu::run_frontend_win32(machine, frontend_options, &frontend_error);
    if (code != 0 && !frontend_error.empty()) {
      std::cerr << frontend_error << "\n";
    }
    return code;
  }

  return run_cli(machine, frontend_options.state_file.string(), boot_checkpoints);
}
