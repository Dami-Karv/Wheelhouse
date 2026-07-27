#pragma once

#include <filesystem>

namespace ipodemu {

int launch_candidate_score(const std::filesystem::path& rel_path);
std::filesystem::path find_launch_candidate_rel(const std::filesystem::path& root);

} // namespace ipodemu
