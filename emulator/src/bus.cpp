#include "ipodemu/bus.h"

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <vector>

namespace ipodemu {
namespace {
inline u32 byte_mask_for(unsigned bytes_in_word) {
  if (bytes_in_word >= 4) {
    return 0xFFFFFFFFu;
  }
  return (1u << (bytes_in_word * 8u)) - 1u;
}

} // namespace

u64 MmioDevice::read(u32 local, unsigned size) {
  u64 value = 0;
  unsigned bytes_left = std::min<unsigned>(size, 8);
  unsigned out_shift = 0;
  while (bytes_left > 0) {
    const u32 word_addr = local & ~0x3u;
    const unsigned byte_off = local & 0x3u;
    const unsigned bytes_in_word = std::min<unsigned>(bytes_left, 4u - byte_off);
    const u32 word = read32(word_addr);
    const u32 piece = (word >> (byte_off * 8u)) & byte_mask_for(bytes_in_word);
    value |= static_cast<u64>(piece) << out_shift;
    out_shift += bytes_in_word * 8u;
    local += bytes_in_word;
    bytes_left -= bytes_in_word;
  }
  return value;
}

void MmioDevice::write(u32 local, unsigned size, u64 value) {
  unsigned bytes_left = std::min<unsigned>(size, 8);
  unsigned in_shift = 0;
  while (bytes_left > 0) {
    const u32 word_addr = local & ~0x3u;
    const unsigned byte_off = local & 0x3u;
    const unsigned bytes_in_word =
        std::min<unsigned>(bytes_left, 4u - byte_off);
    const u32 piece =
        static_cast<u32>((value >> in_shift) & byte_mask_for(bytes_in_word));

    if (bytes_in_word == 4u) {
      write32(word_addr, piece);
    } else {
      const u32 old = read32(word_addr);
      const u32 mask = byte_mask_for(bytes_in_word) << (byte_off * 8u);
      const u32 updated = (old & ~mask) | (piece << (byte_off * 8u));
      write32(word_addr, updated);
    }

    in_shift += bytes_in_word * 8u;
    local += bytes_in_word;
    bytes_left -= bytes_in_word;
  }
}

void Bus::register_device(u32 base, u32 size, MmioDevice& device) {
  regions_.push_back(MmioRegion{base, size, &device});
}

bool Bus::enable_trace(const std::filesystem::path& trace_path,
                       u64 max_entries,
                       std::string* error_message) {
  disable_trace();
  trace_stream_.open(trace_path, std::ios::out | std::ios::trunc);
  if (!trace_stream_) {
    if (error_message != nullptr) {
      *error_message =
          "failed to open MMIO trace file: " + trace_path.string();
    }
    return false;
  }
  trace_enabled_ = true;
  trace_max_entries_ = max_entries;
  trace_entry_count_ = 0;
  trace_cpu_pc_valid_ = false;
  return true;
}

void Bus::disable_trace() {
  trace_enabled_ = false;
  trace_max_entries_ = 0;
  trace_entry_count_ = 0;
  trace_cpu_pc_valid_ = false;
  if (trace_stream_.is_open()) {
    trace_stream_.flush();
    trace_stream_.close();
  }
}

void Bus::set_trace_cpu_pc(u32 pc) {
  trace_cpu_pc_ = pc;
  trace_cpu_pc_valid_ = true;
}

const MmioRegion* Bus::find_entry(u32 addr) const {
  for (const auto& e : regions_) {
    if (addr >= e.base && addr < e.base + e.size) {
      return &e;
    }
  }
  return nullptr;
}

u64 Bus::read(u32 addr, unsigned size) {
  if (size == 0) {
    return 0;
  }
  const MmioRegion* e = find_entry(addr);
  if (e == nullptr) {
    trace_read(addr, size, 0, nullptr);
    return 0;
  }
  const u64 value = e->device->read(addr - e->base, size);
  trace_read(addr, size, value, e);
  return value;
}

void Bus::write(u32 addr, unsigned size, u64 value) {
  if (size == 0) {
    return;
  }
  const MmioRegion* e = find_entry(addr);
  trace_write(addr, size, value, e);
  if (e == nullptr) {
    return;
  }
  e->device->write(addr - e->base, size, value);
}

void Bus::tick(u32 cpu_instructions) {
  std::vector<MmioDevice*> seen;
  seen.reserve(regions_.size());
  for (const auto& region : regions_) {
    MmioDevice* device = region.device;
    if (device == nullptr ||
        std::find(seen.begin(), seen.end(), device) != seen.end()) {
      continue;
    }
    device->tick(cpu_instructions);
    seen.push_back(device);
  }
}

void Bus::trace_read(u32 addr, unsigned size, u64 value, const MmioRegion* region) {
  trace_line("R", addr, size, value, region);
}

void Bus::trace_write(u32 addr, unsigned size, u64 value, const MmioRegion* region) {
  trace_line("W", addr, size, value, region);
}

void Bus::trace_line(const char* op, u32 addr, unsigned size, u64 value,
                     const MmioRegion* region) {
  if (!trace_enabled_) {
    return;
  }
  if (trace_max_entries_ != 0 && trace_entry_count_ >= trace_max_entries_) {
    return;
  }

  std::ostringstream line;
  line << trace_entry_count_ << " " << op << " addr=0x" << std::hex
       << std::setw(8) << std::setfill('0') << addr << " size=" << std::dec << size
       << " value=0x" << std::hex << value;
  if (trace_cpu_pc_valid_) {
    line << " pc=0x" << std::setw(8) << std::setfill('0') << trace_cpu_pc_;
  }
  if (region == nullptr) {
    line << " region=unmapped";
  } else {
    line << " region=0x" << std::setw(8) << std::setfill('0') << region->base << "+"
         << std::dec << region->size;
  }
  trace_stream_ << line.str() << "\n";
  ++trace_entry_count_;
}

} // namespace ipodemu
