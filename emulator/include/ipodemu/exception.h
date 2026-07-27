#pragma once

namespace ipodemu {

enum class ExceptionType {
  reset,
  undefined_instruction,
  software_interrupt,
  prefetch_abort,
  data_abort,
  irq,
  fiq,
};

} // namespace ipodemu
