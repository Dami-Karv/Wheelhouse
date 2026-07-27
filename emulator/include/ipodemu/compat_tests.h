#pragma once

#include "ipodemu/machine.h"

#include <filesystem>
#include <string>
#include <vector>

namespace ipodemu {

struct CompatCaseResult {
  std::string title_id;
  bool passed = false;
  std::string message;
};

struct CompatRunResult {
  std::size_t passed = 0;
  std::size_t failed = 0;
  std::vector<CompatCaseResult> cases;
};

CompatRunResult run_compat_tests(Machine& machine,
                                 const std::filesystem::path& manifest_path,
                                 u32 instruction_budget_per_title,
                                 std::string* error_message);

} // namespace ipodemu
