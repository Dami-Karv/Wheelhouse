#include "ipodemu/pp502x_vector_stub.h"

namespace ipodemu {
namespace {
constexpr u32 kOffIntVectorEntry = 0xF100u;
constexpr u32 kOffVectorBase = 0xF104u;
constexpr u32 kOffVectorControl = 0xF108u;
constexpr u32 kOffVectorAck = 0xF10Cu;
} // namespace

u32 Pp502xVectorStub::read32(u32 offset) {
  /* INT_VECTOR_ENTRY table: 0x1100..0x117C (0x6000F100..0x6000F17C) */
  if (offset >= kVectorTableBase && offset <= kVectorTableLast &&
      ((offset - kVectorTableBase) & 3u) == 0u) {
    const u32 index = (offset - kVectorTableBase) / 4u;
    return vector_table_[index];
  }

  if (offset == kOffIntVectorEntry) {
    return cache_ctl_.vector_base();
  }
  if (offset == kOffVectorControl) {
    return cache_ctl_.vector_remap_enabled() ? 1u : 0u;
  }
  const auto it = regs_.find(offset);
  if (it != regs_.end()) {
    return it->second;
  }
  return 0;
}

void Pp502xVectorStub::write32(u32 offset, u32 value) {
  /* INT_VECTOR_ENTRY table writes */
  if (offset >= kVectorTableBase && offset <= kVectorTableLast &&
      ((offset - kVectorTableBase) & 3u) == 0u) {
    const u32 index = (offset - kVectorTableBase) / 4u;
    vector_table_[index] = value;
    return;
  }

  regs_[offset] = value;
  apply_vector_control(offset, value);
}

void Pp502xVectorStub::apply_vector_control(u32 offset, u32 value) {
  if (offset == kOffVectorControl) {
    cache_ctl_.set_vector_remap_enabled((value & 1u) != 0);
    return;
  }

  if (offset == kOffVectorBase || offset == kOffIntVectorEntry) {
    if (value == 0xFFFF0000u) {
      cache_ctl_.set_vector_base_override(0xFFFF0000u);
      cache_ctl_.set_vector_remap_enabled(true);
      return;
    }
    if (value == 0x00000000u) {
      cache_ctl_.set_vector_base_override(0x00000000u);
      cache_ctl_.set_vector_remap_enabled(false);
      return;
    }
    /* Keep the literal base for visibility even if unusual. */
    cache_ctl_.set_vector_base_override(value & 0xFFFF0000u);
    cache_ctl_.set_vector_remap_enabled((value & 0xFFFF0000u) == 0xFFFF0000u);
    return;
  }

  if (offset == kOffVectorAck) {
    if ((value & 1u) != 0) {
      cache_ctl_.clear_vector_base_override();
    }
  }
}

} // namespace ipodemu
