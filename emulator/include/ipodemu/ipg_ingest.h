#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace ipodemu {

struct IpgIngestOptions {
  std::filesystem::path fs_root;
  bool overwrite_existing = true;
};

struct IpgIngestRecord {
  std::string title_id;
  std::filesystem::path source_ipg;
  std::filesystem::path games_ro_dir;
  std::string mode;
  std::filesystem::path entrypoint_rel;
};

struct IpgIngestResult {
  bool ok = false;
  std::string message;
  IpgIngestRecord record;
};

IpgIngestResult ingest_ipg_file(const std::filesystem::path& ipg_path,
                                const IpgIngestOptions& options);

std::vector<IpgIngestRecord> read_compat_manifest(const std::filesystem::path& manifest_path,
                                                  std::string* error_message);

bool write_compat_manifest(const std::filesystem::path& manifest_path,
                           const std::vector<IpgIngestRecord>& records,
                           std::string* error_message);

std::filesystem::path default_compat_manifest_path(const std::filesystem::path& fs_root);

} // namespace ipodemu
