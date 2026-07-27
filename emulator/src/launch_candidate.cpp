#include "ipodemu/launch_candidate.h"

#include <cctype>
#include <filesystem>
#include <string>

namespace ipodemu {
namespace {

std::string to_lower_ascii(std::string value) {
  for (char& c : value) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return value;
}

} // namespace

int launch_candidate_score(const std::filesystem::path& rel_path) {
  const std::string ext = to_lower_ascii(rel_path.extension().string());
  const std::string name = to_lower_ascii(rel_path.filename().string());

  int score = 0;
  if (ext == ".mi4" || ext == ".elf" || ext == ".bin" || ext == ".app" ||
      ext == ".axf") {
    score += 100;
  } else if (ext == ".ipg") {
    score += 40;
  }

  if (name.find("main") != std::string::npos) {
    score += 25;
  }
  if (name.find("game") != std::string::npos) {
    score += 20;
  }
  if (name.find("boot") != std::string::npos) {
    score += 15;
  }

  return score == 0 ? 1 : score;
}

std::filesystem::path find_launch_candidate_rel(const std::filesystem::path& root) {
  if (!std::filesystem::exists(root)) {
    return {};
  }

  int best_score = -1;
  std::filesystem::path best_rel;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
    if (!entry.is_regular_file()) {
      continue;
    }

    std::error_code ec;
    std::filesystem::path rel = std::filesystem::relative(entry.path(), root, ec);
    if (ec || rel.empty()) {
      rel = entry.path().filename();
    }

    const int score = launch_candidate_score(rel);
    if (score > best_score) {
      best_score = score;
      best_rel = rel;
    }
  }

  return best_rel;
}

} // namespace ipodemu
