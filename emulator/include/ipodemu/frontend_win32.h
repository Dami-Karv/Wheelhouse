#pragma once

#include <filesystem>
#include <string>

namespace ipodemu {

class Machine;

struct FrontendOptions {
  std::filesystem::path replay_file = "input_replay.txt";
  std::filesystem::path state_file = "save_state.bin";
};

int run_frontend_win32(Machine& machine, const FrontendOptions& options,
                       std::string* error_message);

} // namespace ipodemu
