#include "ipodemu/compat_tests.h"

#include "ipodemu/address_map.h"
#include "ipodemu/ipg_ingest.h"
#include "ipodemu/launch_candidate.h"

#include <algorithm>
#include <filesystem>
#include <sstream>
#include <vector>

namespace ipodemu {
namespace {

bool directory_has_files(const std::filesystem::path& path) {
  if (!std::filesystem::exists(path)) {
    return false;
  }

  for (const auto& entry : std::filesystem::recursive_directory_iterator(path)) {
    if (entry.is_regular_file()) {
      return true;
    }
  }

  return false;
}

bool pc_in_firmware_window(u32 pc) {
  return pc >= kFirmwareBase && pc < (kFirmwareBase + kFirmwareWindowSize);
}

bool pc_in_runtime_ram(u32 pc) {
  return (pc >= kRamBase && pc < (kRamBase + kRamSize)) ||
         (pc >= kIramBase && pc < (kIramBase + kIramSize));
}

std::string summarize_checkpoints(bool firmware_checkpoint,
                                  bool ram_exec_checkpoint,
                                  bool lcd_checkpoint,
                                  bool ide_identify_checkpoint,
                                  bool ide_read_checkpoint,
                                  bool ide_status_poll_checkpoint,
                                  bool filesystem_mount_checkpoint,
                                  bool launcher_attempt_checkpoint,
                                  bool game_launch_attempted_checkpoint,
                                  bool menu_reached_checkpoint) {
  std::vector<std::string> names;
  if (firmware_checkpoint) {
    names.push_back("firmware-pc");
  }
  if (ram_exec_checkpoint) {
    names.push_back("ram-exec");
  }
  if (lcd_checkpoint) {
    names.push_back("lcd-frame");
  }
  if (ide_identify_checkpoint) {
    names.push_back("of-ide-identify");
  }
  if (ide_read_checkpoint) {
    names.push_back("of-ide-read");
  }
  if (ide_status_poll_checkpoint) {
    names.push_back("of-ide-status-poll");
  }
  if (filesystem_mount_checkpoint) {
    names.push_back("filesystem-mount");
  }
  if (launcher_attempt_checkpoint) {
    names.push_back("launcher-attempt");
  }
  if (game_launch_attempted_checkpoint) {
    names.push_back("game-launch-attempted");
  }
  if (menu_reached_checkpoint) {
    names.push_back("menu-reached");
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

} // namespace

CompatRunResult run_compat_tests(Machine& machine,
                                 const std::filesystem::path& manifest_path,
                                 u32 instruction_budget_per_title,
                                 std::string* error_message) {
  CompatRunResult summary;

  std::string read_error;
  const std::vector<IpgIngestRecord> records =
      read_compat_manifest(manifest_path, &read_error);
  if (!read_error.empty()) {
    if (error_message != nullptr) {
      *error_message = read_error;
    }
    return summary;
  }

  if (records.empty()) {
    if (error_message != nullptr) {
      *error_message = "no titles in compatibility manifest: " + manifest_path.string();
    }
    return summary;
  }

  for (const IpgIngestRecord& record : records) {
    CompatCaseResult case_result;
    case_result.title_id = record.title_id;

    if (!std::filesystem::exists(record.games_ro_dir) ||
        !directory_has_files(record.games_ro_dir)) {
      case_result.passed = false;
      case_result.message = "missing staged game files in " +
                            record.games_ro_dir.string();
      ++summary.failed;
      summary.cases.push_back(std::move(case_result));
      continue;
    }

    std::filesystem::path entrypoint_rel = record.entrypoint_rel;
    if (entrypoint_rel.empty()) {
      entrypoint_rel = find_launch_candidate_rel(record.games_ro_dir);
    }
    if (entrypoint_rel.empty()) {
      case_result.passed = false;
      case_result.message = "no launch candidate found in " +
                            record.games_ro_dir.string();
      ++summary.failed;
      summary.cases.push_back(std::move(case_result));
      continue;
    }

    const std::filesystem::path entrypoint = record.games_ro_dir / entrypoint_rel;
    if (!std::filesystem::exists(entrypoint) ||
        !std::filesystem::is_regular_file(entrypoint)) {
      case_result.passed = false;
      case_result.message = "launch candidate missing: " + entrypoint.string();
      ++summary.failed;
      summary.cases.push_back(std::move(case_result));
      continue;
    }

    std::error_code ec;
    const auto entrypoint_size = std::filesystem::file_size(entrypoint, ec);
    if (ec || entrypoint_size == 0) {
      case_result.passed = false;
      case_result.message = "launch candidate is unreadable/empty: " +
                            entrypoint.string();
      ++summary.failed;
      summary.cases.push_back(std::move(case_result));
      continue;
    }

    machine.reset();
    const u32 pc_before = machine.pc();
    const u64 lcd_before = machine.lcd().frame_counter();
    CpuRunResult last_run;
    std::string trap_message;
    bool firmware_checkpoint = false;
    bool ram_exec_checkpoint = false;
    bool lcd_checkpoint = false;
    bool ide_identify_checkpoint = false;
    bool ide_read_checkpoint = false;
    bool ide_status_poll_checkpoint = false;
    bool filesystem_mount_checkpoint = false;
    bool launcher_attempt_checkpoint = false;
    bool game_launch_attempted_checkpoint = false;
    bool menu_reached_checkpoint = false;
    bool trapped = false;
    bool stalled = false;
    u32 last_pc = pc_before;
    u32 same_pc_budget = 0;
    u32 remaining = instruction_budget_per_title;
    constexpr u32 kSlice = 256;
    while (remaining > 0) {
      const u32 slice = std::min(remaining, kSlice);
      last_run = machine.run_for_instructions(slice);
      if (!last_run.ok) {
        break;
      }
      if (last_run.trapped) {
        trapped = true;
        trap_message = last_run.message;
        break;
      }
      const u32 pc_now = machine.pc();
      firmware_checkpoint =
          firmware_checkpoint || (pc_in_firmware_window(pc_now) &&
                                  pc_now != pc_before &&
                                  pc_now >= (kFirmwareBase + 0x100u));
      ram_exec_checkpoint = ram_exec_checkpoint || pc_in_runtime_ram(pc_now);
      lcd_checkpoint =
          lcd_checkpoint || (machine.lcd().frame_counter() > lcd_before);
      const BootCheckpointProgress cp_now = machine.boot_checkpoints();
      firmware_checkpoint = firmware_checkpoint || cp_now.saw_firmware_pc;
      ram_exec_checkpoint = ram_exec_checkpoint || cp_now.saw_runtime_ram_pc;
      lcd_checkpoint = lcd_checkpoint || cp_now.saw_lcd_frame;
      ide_identify_checkpoint = ide_identify_checkpoint || cp_now.saw_ide_identify;
      ide_read_checkpoint = ide_read_checkpoint || cp_now.saw_ide_read;
      ide_status_poll_checkpoint =
          ide_status_poll_checkpoint || cp_now.saw_ide_status_poll;
      filesystem_mount_checkpoint =
          filesystem_mount_checkpoint || cp_now.disk_mount_all_inferred;
      launcher_attempt_checkpoint =
          launcher_attempt_checkpoint || cp_now.load_firmware_inferred ||
          cp_now.saw_deep_volume;
      game_launch_attempted_checkpoint =
          game_launch_attempted_checkpoint ||
          (launcher_attempt_checkpoint && ram_exec_checkpoint);
      menu_reached_checkpoint =
          menu_reached_checkpoint ||
          ((firmware_checkpoint && filesystem_mount_checkpoint && lcd_checkpoint) ||
           launcher_attempt_checkpoint);

      if (pc_now == last_pc) {
        same_pc_budget += slice;
      } else {
        same_pc_budget = 0;
        last_pc = pc_now;
      }
      if (same_pc_budget >= instruction_budget_per_title / 2) {
        stalled = true;
        break;
      }
      remaining -= slice;
    }

    if (!last_run.ok) {
      case_result.passed = false;
      case_result.message = "boot/runtime failure: " + last_run.message;
      ++summary.failed;
      summary.cases.push_back(std::move(case_result));
      continue;
    }

    if (trapped) {
      case_result.passed = false;
      case_result.message =
          "runtime trap: " + trap_message + " checkpoints=[" +
          summarize_checkpoints(firmware_checkpoint, ram_exec_checkpoint,
                                lcd_checkpoint, ide_identify_checkpoint,
                                ide_read_checkpoint, ide_status_poll_checkpoint,
                                filesystem_mount_checkpoint, launcher_attempt_checkpoint,
                                game_launch_attempted_checkpoint,
                                menu_reached_checkpoint) +
          "]";
      ++summary.failed;
      summary.cases.push_back(std::move(case_result));
      continue;
    }

    if (!firmware_checkpoint && !ram_exec_checkpoint && !lcd_checkpoint) {
      case_result.passed = false;
      case_result.message =
          "no compatibility checkpoint reached (need firmware-pc, ram-exec, or lcd-frame) "
          "checkpoints=[" +
          summarize_checkpoints(firmware_checkpoint, ram_exec_checkpoint,
                                lcd_checkpoint, ide_identify_checkpoint,
                                ide_read_checkpoint, ide_status_poll_checkpoint,
                                filesystem_mount_checkpoint, launcher_attempt_checkpoint,
                                game_launch_attempted_checkpoint,
                                menu_reached_checkpoint) +
          "]";
      ++summary.failed;
      summary.cases.push_back(std::move(case_result));
      continue;
    }

    if (!ide_identify_checkpoint && !ide_read_checkpoint &&
        !ide_status_poll_checkpoint && !filesystem_mount_checkpoint &&
        !launcher_attempt_checkpoint && !lcd_checkpoint) {
      case_result.passed = false;
      case_result.message =
          "no bootloader IO checkpoint reached (need ATA/LCD/filesystem activity) "
          "checkpoints=[" +
          summarize_checkpoints(firmware_checkpoint, ram_exec_checkpoint,
                                lcd_checkpoint, ide_identify_checkpoint,
                                ide_read_checkpoint, ide_status_poll_checkpoint,
                                filesystem_mount_checkpoint, launcher_attempt_checkpoint,
                                game_launch_attempted_checkpoint,
                                menu_reached_checkpoint) +
          "]";
      ++summary.failed;
      summary.cases.push_back(std::move(case_result));
      continue;
    }

    if (!menu_reached_checkpoint) {
      case_result.passed = false;
      case_result.message =
          "menu-reached checkpoint not satisfied checkpoints=[" +
          summarize_checkpoints(firmware_checkpoint, ram_exec_checkpoint,
                                lcd_checkpoint, ide_identify_checkpoint,
                                ide_read_checkpoint, ide_status_poll_checkpoint,
                                filesystem_mount_checkpoint, launcher_attempt_checkpoint,
                                game_launch_attempted_checkpoint,
                                menu_reached_checkpoint) +
          "]";
      ++summary.failed;
      summary.cases.push_back(std::move(case_result));
      continue;
    }

    if (stalled && !lcd_checkpoint && !ide_read_checkpoint) {
      case_result.passed = false;
      case_result.message =
          "stalled without LCD or IDE read progress before completing budget checkpoints=[" +
          summarize_checkpoints(firmware_checkpoint, ram_exec_checkpoint,
                                lcd_checkpoint, ide_identify_checkpoint,
                                ide_read_checkpoint, ide_status_poll_checkpoint,
                                filesystem_mount_checkpoint, launcher_attempt_checkpoint,
                                game_launch_attempted_checkpoint,
                                menu_reached_checkpoint) +
          "]";
      ++summary.failed;
      summary.cases.push_back(std::move(case_result));
      continue;
    }

    case_result.passed = true;
    case_result.message = "title preflight pass: " + entrypoint_rel.string() +
                          " checkpoints=[" +
                          summarize_checkpoints(firmware_checkpoint,
                                                ram_exec_checkpoint,
                                                lcd_checkpoint,
                                                ide_identify_checkpoint,
                                                ide_read_checkpoint,
                                                ide_status_poll_checkpoint,
                                                filesystem_mount_checkpoint,
                                                launcher_attempt_checkpoint,
                                                game_launch_attempted_checkpoint,
                                                menu_reached_checkpoint) +
                          "]";
    ++summary.passed;
    summary.cases.push_back(std::move(case_result));
  }

  return summary;
}

} // namespace ipodemu
