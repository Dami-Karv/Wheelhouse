#include "ipodemu/trace_remediation.h"

#include "ipodemu/address_map.h"

#include <cctype>
#include <cstdio>
#include <sstream>
#include <string>

namespace ipodemu {
namespace {

bool parse_hex_u32_after_prefix(const std::string& msg, const std::string& key, u32* out) {
  const std::size_t p = msg.find(key);
  if (p == std::string::npos) {
    return false;
  }
  std::size_t i = p + key.size();
  while (i < msg.size() && msg[i] == ' ') {
    ++i;
  }
  if (i + 2 >= msg.size() || msg[i] != '0' ||
      (msg[i + 1] != 'x' && msg[i + 1] != 'X')) {
    return false;
  }
  i += 2;
  std::size_t end = i;
  while (end < msg.size() &&
         std::isxdigit(static_cast<unsigned char>(msg[end])) != 0) {
    ++end;
  }
  if (end == i) {
    return false;
  }
  try {
    *out = static_cast<u32>(
        std::stoul(msg.substr(i, end - i), nullptr, 16));
    return true;
  } catch (...) {
    return false;
  }
}

auto in_range = [](u32 a, u32 base, u32 size) {
  return a >= base && a < base + size;
};

} // namespace

bool try_parse_abort_address_from_message(const std::string& trap_message, u32* addr_out) {
  if (addr_out == nullptr) {
    return false;
  }
  if (parse_hex_u32_after_prefix(trap_message, std::string("data abort accessing "),
                                 addr_out)) {
    return true;
  }
  return parse_hex_u32_after_prefix(trap_message, std::string("prefetch abort at "),
                                    addr_out);
}

std::string trace_remediation_for_fault_address(u32 addr) {
  std::ostringstream lines;
  lines << "trace: fix loop: edit the code this points at, rebuild, re-run --auto-trace.\n";

  if (in_range(addr, kHw700Base, kHw700Size)) {
    if (in_range(addr, kGpioBase, kGpioSize)) {
      lines << "  -> GPIO / wheel: gpio_wheel.cpp (offset 0x" << std::hex
            << (addr - kGpioBase) << ")\n";
    } else {
      lines << "  -> Hw700 catch-all: hw700_stub.cpp read32/write32, offset 0x" << std::hex
            << (addr - kHw700Base) << std::dec << " (phys 0x" << std::hex << addr << std::dec
            << ")\n";
    }
  } else if (in_range(addr, kBcmStubBase, kBcmStubSize)) {
    lines << "  -> BCM2722 LCD bridge: bcm2722_lcd.cpp (offset 0x" << std::hex
          << (addr - kBcmStubBase) << ")\n";
  } else if (in_range(addr, kPp502xLoBase, kPp502xLoSize) ||
             in_range(addr, kPp502xDevBase, kPp502xDevSize)) {
    lines << "  -> PP502x register file: pp502x_reg_stub.cpp (seed_* or wider window)\n";
  } else if (in_range(addr, kPp502xGapBase, kPp502xGapSize) ||
             in_range(addr, kPp502xGap2Base, kPp502xGap2Size)) {
    lines << "  -> PP502x gap RAZ/WI; register a real device instead of RazWiDevice if "
             "firmware needs values.\n";
  } else if (in_range(addr, kPp502xCacheCtlBase, kPp502xCacheCtlSize)) {
    lines << "  -> CACHE_CTL stub: cache_ctl_stub.cpp\n";
  } else if (in_range(addr, kPp502xSocGpioBase, kPp502xSocGpioSize)) {
    lines << "  -> PP SoC GPIO @ 0x6000D000: currently RAZ/WI — replace with decoded GPIO.\n";
  } else if (in_range(addr, kMmioBridge720Base, kMmioBridge720Size) ||
             in_range(addr, kMmioBridgeC0Base, kMmioBridgeC0Size)) {
    lines << "  -> MMIO bridge RAZ/WI band; extend or specialize if logic depends on it.\n";
  } else if (in_range(addr, kIrqBase, kIrqSize)) {
    lines << "  -> IRQ controller: irq_controller.cpp\n";
  } else if (in_range(addr, kTimerBase, kTimerSize)) {
    lines << "  -> Timer: timer_block.cpp\n";
  } else if (in_range(addr, kIdeBase, kIdeSize)) {
    lines << "  -> IDE: ide_controller.cpp\n";
  } else if (in_range(addr, kRamBase, kRamSize) ||
             in_range(addr, kFirmwareBase, kFirmwareWindowSize) ||
             in_range(addr, kIramBase, kIramSize)) {
    lines << "  -> Normal memory: likely bad pointer / stack / image; check ROM entry, SP, "
             "and firmware load.\n";
  } else {
    lines << "  -> Unmapped MMIO: add k*Base/k*Size in address_map.h, register in "
             "machine.cpp Bus setup (RazWiDevice for RAZ/WI) and extend ArmCpu::map_mmio.\n";
    char gap[96];
    std::snprintf(gap, sizeof gap,
                  "     Fault VA: 0x%08X (use Rockbox/OF map for that peripheral).\n", addr);
    lines << gap;
  }

  return lines.str();
}

} // namespace ipodemu
