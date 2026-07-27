#include "ipodemu/ipg_ingest.h"

#include "ipodemu/launch_candidate.h"

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "../../third_party/miniz/miniz.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace ipodemu {
namespace {

std::string sanitize_title_id(const std::string& input) {
  std::string out;
  out.reserve(input.size());

  bool last_underscore = false;
  for (unsigned char ch : input) {
    if (std::isalnum(ch) != 0) {
      out.push_back(static_cast<char>(std::tolower(ch)));
      last_underscore = false;
    } else if (ch == '-' || ch == '_') {
      out.push_back(static_cast<char>(ch));
      last_underscore = false;
    } else if (!last_underscore) {
      out.push_back('_');
      last_underscore = true;
    }
  }

  while (!out.empty() && out.back() == '_') {
    out.pop_back();
  }
  if (out.empty()) {
    out = "untitled_game";
  }

  return out;
}

bool is_zip_like(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return false;
  }

  unsigned char magic[4] = {0, 0, 0, 0};
  file.read(reinterpret_cast<char*>(magic), 4);
  if (!file) {
    return false;
  }

  return magic[0] == 'P' && magic[1] == 'K' &&
         ((magic[2] == 0x03 && magic[3] == 0x04) ||
          (magic[2] == 0x05 && magic[3] == 0x06) ||
          (magic[2] == 0x07 && magic[3] == 0x08));
}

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

bool copy_tree(const std::filesystem::path& from,
               const std::filesystem::path& to,
               bool overwrite,
               std::string* error_message) {
  std::error_code ec;
  std::filesystem::create_directories(to, ec);
  if (ec) {
    if (error_message != nullptr) {
      *error_message = "failed to create destination directory: " + to.string();
    }
    return false;
  }

  auto options = std::filesystem::copy_options::recursive;
  options |= overwrite ? std::filesystem::copy_options::overwrite_existing
                       : std::filesystem::copy_options::skip_existing;

  std::filesystem::copy(from, to, options, ec);
  if (ec) {
    if (error_message != nullptr) {
      *error_message = "copy failed from " + from.string() + " to " + to.string();
    }
    return false;
  }

  return true;
}

bool normalize_archive_rel_path(const std::string& archive_name,
                                std::filesystem::path* out_rel_path) {
  std::string normalized_separators = archive_name;
  std::replace(normalized_separators.begin(), normalized_separators.end(), '\\', '/');
  if (normalized_separators.empty()) {
    return false;
  }

  const std::filesystem::path raw(normalized_separators);
  if (raw.is_absolute()) {
    return false;
  }

  std::filesystem::path clean;
  for (const auto& part : raw) {
    const std::string piece = part.string();
    if (piece.empty() || piece == ".") {
      continue;
    }
    if (piece == ".." || piece.find(':') != std::string::npos) {
      return false;
    }
    clean /= piece;
  }

  if (clean.empty()) {
    return false;
  }

  *out_rel_path = clean;
  return true;
}

bool expand_archive_with_miniz(const std::filesystem::path& zip_path,
                               const std::filesystem::path& dest_path,
                               bool overwrite_existing,
                               std::string* error_message) {
  mz_zip_archive zip_archive = {};
  mz_zip_zero_struct(&zip_archive);

  const std::string zip_file = zip_path.string();
  if (!mz_zip_reader_init_file(&zip_archive, zip_file.c_str(), 0)) {
    if (error_message != nullptr) {
      *error_message = "failed to open zip: " + zip_file;
    }
    return false;
  }

  bool ok = true;
  std::error_code ec;
  const mz_uint file_count = mz_zip_reader_get_num_files(&zip_archive);
  for (mz_uint i = 0; i < file_count; ++i) {
    mz_zip_archive_file_stat stat = {};
    if (!mz_zip_reader_file_stat(&zip_archive, i, &stat)) {
      if (error_message != nullptr) {
        *error_message = std::string("failed to read zip entry metadata: ") +
                         mz_zip_get_error_string(mz_zip_get_last_error(&zip_archive));
      }
      ok = false;
      break;
    }

    std::filesystem::path rel_path;
    if (!normalize_archive_rel_path(stat.m_filename, &rel_path)) {
      if (error_message != nullptr) {
        *error_message = "unsafe zip entry path rejected: " + std::string(stat.m_filename);
      }
      ok = false;
      break;
    }

    const std::filesystem::path out_path = dest_path / rel_path;
    if (mz_zip_reader_is_file_a_directory(&zip_archive, i)) {
      std::filesystem::create_directories(out_path, ec);
      if (ec) {
        if (error_message != nullptr) {
          *error_message = "failed to create extracted directory: " + out_path.string();
        }
        ok = false;
        break;
      }
      continue;
    }

    std::filesystem::create_directories(out_path.parent_path(), ec);
    if (ec) {
      if (error_message != nullptr) {
        *error_message = "failed to create extracted parent directory: " +
                         out_path.parent_path().string();
      }
      ok = false;
      break;
    }

    if (!overwrite_existing && std::filesystem::exists(out_path)) {
      continue;
    }

    const std::string out_file = out_path.string();
    if (!mz_zip_reader_extract_to_file(&zip_archive, i, out_file.c_str(), 0)) {
      if (error_message != nullptr) {
        *error_message = std::string("failed to extract zip entry: ") +
                         stat.m_filename + " (" +
                         mz_zip_get_error_string(mz_zip_get_last_error(&zip_archive)) + ")";
      }
      ok = false;
      break;
    }
  }

  const bool end_ok = mz_zip_reader_end(&zip_archive) != 0;
  if (!end_ok && ok && error_message != nullptr) {
    *error_message = "failed to finalize zip reader";
  }
  return ok && end_ok;
}

std::vector<std::string> split_tab(const std::string& line) {
  std::vector<std::string> cols;
  std::string cur;
  for (char c : line) {
    if (c == '\t') {
      cols.push_back(cur);
      cur.clear();
    } else {
      cur.push_back(c);
    }
  }
  cols.push_back(cur);
  return cols;
}

} // namespace

std::filesystem::path default_compat_manifest_path(const std::filesystem::path& fs_root) {
  return fs_root / "compat" / "titles.tsv";
}

std::vector<IpgIngestRecord> read_compat_manifest(const std::filesystem::path& manifest_path,
                                                  std::string* error_message) {
  std::vector<IpgIngestRecord> records;
  if (!std::filesystem::exists(manifest_path)) {
    return records;
  }

  std::ifstream in(manifest_path);
  if (!in) {
    if (error_message != nullptr) {
      *error_message = "could not open manifest: " + manifest_path.string();
    }
    return records;
  }

  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') {
      continue;
    }
    const std::vector<std::string> cols = split_tab(line);
    if (cols.size() < 4) {
      continue;
    }

    IpgIngestRecord record;
    record.title_id = cols[0];
    record.source_ipg = cols[1];
    record.games_ro_dir = cols[2];
    record.mode = cols[3];
    if (cols.size() >= 5) {
      record.entrypoint_rel = cols[4];
    }
    records.push_back(std::move(record));
  }

  return records;
}

bool write_compat_manifest(const std::filesystem::path& manifest_path,
                           const std::vector<IpgIngestRecord>& records,
                           std::string* error_message) {
  std::error_code ec;
  std::filesystem::create_directories(manifest_path.parent_path(), ec);
  if (ec) {
    if (error_message != nullptr) {
      *error_message = "could not create manifest directory";
    }
    return false;
  }

  std::ofstream out(manifest_path, std::ios::trunc);
  if (!out) {
    if (error_message != nullptr) {
      *error_message = "could not write manifest: " + manifest_path.string();
    }
    return false;
  }

  out << "#title_id\tsource_ipg\tgames_ro_dir\tmode\tentrypoint_rel\n";
  for (const IpgIngestRecord& record : records) {
    out << record.title_id << '\t' << record.source_ipg.string() << '\t'
        << record.games_ro_dir.string() << '\t' << record.mode << '\t'
        << record.entrypoint_rel.string() << '\n';
  }

  return true;
}

IpgIngestResult ingest_ipg_file(const std::filesystem::path& ipg_path,
                                const IpgIngestOptions& options) {
  IpgIngestResult result;

  if (!std::filesystem::exists(ipg_path)) {
    result.message = "ipg file not found: " + ipg_path.string();
    return result;
  }

  const std::filesystem::path fs_root = options.fs_root.empty()
                                            ? std::filesystem::path("assets/emulated_fs")
                                            : options.fs_root;

  const std::string title_id = sanitize_title_id(ipg_path.stem().string());
  const std::filesystem::path ipod_control = fs_root / "iPod_Control";
  const std::filesystem::path games_ro_dir = ipod_control / "Games_RO" / title_id;
  const std::filesystem::path game_data_rw_dir = ipod_control / "GameData_RW" / title_id;
  const std::filesystem::path game_stats_wo_dir = ipod_control / "GameStats_WO" / title_id;
  const std::filesystem::path library_dir = ipod_control / "iTunes" / "IPG_Library";

  std::error_code ec;
  std::filesystem::create_directories(games_ro_dir, ec);
  std::filesystem::create_directories(game_data_rw_dir, ec);
  std::filesystem::create_directories(game_stats_wo_dir, ec);
  std::filesystem::create_directories(library_dir, ec);

  const std::filesystem::path ipg_library_copy = library_dir / ipg_path.filename();
  std::filesystem::copy_file(
      ipg_path, ipg_library_copy,
      options.overwrite_existing ? std::filesystem::copy_options::overwrite_existing
                                 : std::filesystem::copy_options::skip_existing,
      ec);
  if (ec) {
    result.message = "failed to copy ipg into library: " + ipg_library_copy.string();
    return result;
  }

  bool extracted = false;
  if (is_zip_like(ipg_path)) {
    const std::filesystem::path tmp_root = fs_root / ".tmp_ingest" / title_id;
    const std::filesystem::path tmp_extract = tmp_root / "extract";

    std::filesystem::remove_all(tmp_root, ec);
    std::filesystem::create_directories(tmp_root, ec);

    std::string extract_error;
    extracted = expand_archive_with_miniz(ipg_path, tmp_extract, true, &extract_error) &&
                directory_has_files(tmp_extract);

    if (extracted) {
      std::string copy_error;
      if (!copy_tree(tmp_extract, games_ro_dir, options.overwrite_existing, &copy_error)) {
        result.message = copy_error;
        return result;
      }
    } else if (!extract_error.empty()) {
      result.message = extract_error + " (falling back to raw package mode)";
    }

    std::filesystem::remove_all(tmp_root, ec);
  }

  if (!extracted) {
    const std::filesystem::path raw_copy = games_ro_dir / "package.ipg";
    std::filesystem::copy_file(
        ipg_path, raw_copy,
        options.overwrite_existing ? std::filesystem::copy_options::overwrite_existing
                                   : std::filesystem::copy_options::skip_existing,
        ec);
    if (ec) {
      result.message = "failed to stage raw ipg package";
      return result;
    }
  }

  IpgIngestRecord record;
  record.title_id = title_id;
  record.source_ipg = ipg_path;
  record.games_ro_dir = games_ro_dir;
  record.mode = extracted ? "zip_extract" : "raw_package";
  record.entrypoint_rel = find_launch_candidate_rel(games_ro_dir);

  const std::filesystem::path manifest = default_compat_manifest_path(fs_root);
  std::string read_error;
  std::vector<IpgIngestRecord> records = read_compat_manifest(manifest, &read_error);
  if (!read_error.empty()) {
    result.message = read_error;
    return result;
  }

  std::unordered_map<std::string, std::size_t> index;
  for (std::size_t i = 0; i < records.size(); ++i) {
    index[records[i].title_id] = i;
  }

  auto it = index.find(record.title_id);
  if (it == index.end()) {
    records.push_back(record);
  } else {
    records[it->second] = record;
  }

  std::string write_error;
  if (!write_compat_manifest(manifest, records, &write_error)) {
    result.message = write_error;
    return result;
  }

  result.ok = true;
  result.record = std::move(record);
  if (result.message.empty()) {
    result.message = "ingested into " + result.record.games_ro_dir.string();
  }
  return result;
}

} // namespace ipodemu
