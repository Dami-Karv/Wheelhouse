cmake_minimum_required(VERSION 3.20)
project(ipodemu LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(UNICORN_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/unicorn-prebuilt")
set(UNICORN_INCLUDE_DIR "${UNICORN_ROOT}/include")
set(UNICORN_DLL "${UNICORN_ROOT}/lib/unicorn.dll")

add_executable(ipodemu
  src/main.cpp
  src/trace_remediation.cpp
  src/cache_ctl_stub.cpp
  src/cf_bridge_stub.cpp
  src/boot_config.cpp
  src/boot_assets.cpp
  src/ipg_ingest.cpp
  src/launch_candidate.cpp
  src/miniz_impl.cpp
  src/compat_tests.cpp
  src/hw700_stub.cpp
  src/pp502x_reg_stub.cpp
  src/bus.cpp
  src/arm_cpu.cpp
  src/irq_controller.cpp
  src/pp502x_vector_stub.cpp
  src/soc_high_regs_stub.cpp
  src/timer_block.cpp
  src/bcm2722_lcd.cpp
  src/gpio_wheel.cpp
  src/ide_controller.cpp
  src/frontend_win32.cpp
  src/machine.cpp
)

target_include_directories(ipodemu PRIVATE include "${UNICORN_INCLUDE_DIR}")

add_custom_command(
  TARGET ipodemu POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${UNICORN_DLL}" "$<TARGET_FILE_DIR:ipodemu>/unicorn.dll"
)

if(MSVC)
  target_compile_options(ipodemu PRIVATE /W4 /permissive-)
else()
  target_compile_options(ipodemu PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(phase_regression_tests
  tests/phase_regression_tests.cpp
  src/bus.cpp
  src/cache_ctl_stub.cpp
  src/cf_bridge_stub.cpp
  src/pp502x_reg_stub.cpp
  src/pp502x_vector_stub.cpp
  src/soc_high_regs_stub.cpp
  src/irq_controller.cpp
  src/timer_block.cpp
  src/bcm2722_lcd.cpp
  src/gpio_wheel.cpp
  src/ide_controller.cpp
)
target_include_directories(phase_regression_tests PRIVATE include)

enable_testing()
set(_ipodemu_firmware_dir "${CMAKE_CURRENT_SOURCE_DIR}/test-assets/firmware")
add_test(
  NAME trace_pp502x_gap_probe_no_60000000_abort
  COMMAND "$<TARGET_FILE:ipodemu>" --firmware
          "${_ipodemu_firmware_dir}/pp502x_gap_probe.bin" --trace-until-event
          --trace-max-steps 40
  WORKING_DIRECTORY "$<TARGET_FILE_DIR:ipodemu>"
)
set_tests_properties(trace_pp502x_gap_probe_no_60000000_abort PROPERTIES
  FAIL_REGULAR_EXPRESSION "data abort accessing 0x60000000"
)
add_test(
  NAME trace_mmio_probe_no_50000000_abort
  COMMAND "$<TARGET_FILE:ipodemu>" --firmware
          "${_ipodemu_firmware_dir}/mmio_probe.bin" --trace-until-event
          --trace-max-steps 40
  WORKING_DIRECTORY "$<TARGET_FILE_DIR:ipodemu>"
)
set_tests_properties(trace_mmio_probe_no_50000000_abort PROPERTIES
  FAIL_REGULAR_EXPRESSION "data abort accessing 0x50000000"
)
add_test(
  NAME phase_regression_tests
  COMMAND "$<TARGET_FILE:phase_regression_tests>"
  WORKING_DIRECTORY "$<TARGET_FILE_DIR:phase_regression_tests>"
)
