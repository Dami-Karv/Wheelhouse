#pragma once

#include "ipodemu/types.h"

#include <string>

namespace ipodemu {

/* Parses "data abort accessing 0x........ :: ..." / "prefetch abort at 0x........ :: ...". */
bool try_parse_abort_address_from_message(const std::string& trap_message, u32* addr_out);

/* Actionable next step for extend-Hw700 / add-MMIO-band workflow. */
std::string trace_remediation_for_fault_address(u32 addr);

} // namespace ipodemu
