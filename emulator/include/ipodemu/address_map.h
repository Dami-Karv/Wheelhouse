#pragma once

#include "ipodemu/types.h"

namespace ipodemu {

constexpr u32 kRomBase = 0x00000000;
constexpr u32 kRomWindowSize = 0x00200000;

/*
 * PP5022 SDRAM: 64 MB mapped at two addresses.
 *   0x00000000 = cached alias  (Rockbox runs here after bootloader copies it)
 *   0x10000000 = uncached alias (bootloader loads firmware here first)
 * Both windows are separate in the emulator; the bootloader explicitly copies
 * the loaded binary from 0x10000000 to 0x00000000 before jumping.
 */
constexpr u32 kRamCachedBase = 0x00000000;
constexpr u32 kRamCachedSize = 0x04000000;  // 64 MiB
constexpr u32 kRamBase = 0x10000000;
constexpr u32 kRamSize = 0x04000000;        // 64 MiB (was 32 MiB)
constexpr u32 kFirmwareBase = kRamBase;
constexpr u32 kFirmwareWindowSize = kRamSize;

/* Rockbox SDRAM init MRS commands at 0x12000000 (bank 1) and 0x14000000 (bank 2).
 * With 64MB RAM covering 0x10000000–0x13FFFFFF, bank-1 writes land in mapped RAM.
 * The MMAP shadow copy for AliasB writes 64MB starting at 0x14000000, so this
 * stub must also cover 64MB (0x14000000–0x17FFFFFF). */
constexpr u32 kSdramBankAliasBase = 0x14000000;
constexpr u32 kSdramBankAliasSize = 0x04000000;  // 0x14000000–0x17FFFFFF

/* PP5022 physical/uncached SDRAM window at 0x20000000 (cache maintenance, physical
 * address operations). Rockbox flushes caches by writing through this range. */
constexpr u32 kSdramPhysBase = 0x20000000;
constexpr u32 kSdramPhysSize = 0x04000000;  // 64 MiB — matches DRAM size

/* PP5022 SDRAM alias bands across 0x00000000..0x24000000. */
constexpr u32 kSdramAlias04Base = 0x04000000;
constexpr u32 kSdramAlias04Size = 0x04000000;
constexpr u32 kSdramAlias08Base = 0x08000000;
constexpr u32 kSdramAlias08Size = 0x04000000;
constexpr u32 kSdramAlias0CBase = 0x0C000000;
constexpr u32 kSdramAlias0CSize = 0x04000000;
constexpr u32 kSdramAlias18Base = 0x18000000;
constexpr u32 kSdramAlias18Size = 0x04000000;
constexpr u32 kSdramAlias1CBase = 0x1C000000;
constexpr u32 kSdramAlias1CSize = 0x04000000;

/*
 * PP5022 on-chip SRAM/IRAM window.
 * Some early boot paths branch into the upper 0x4004xxxx range, so keep this
 * window large enough to cover those stubs while remaining local SRAM-backed.
 */
constexpr u32 kIramBase = 0x40000000;
constexpr u32 kIramSize = 0x00080000;

/* Broadcom-style LCD bridge window on iPod Video (currently RAZ/WI placeholder). */
constexpr u32 kBcmStubBase = 0x30000000;
constexpr u32 kBcmStubSize = 0x00100000;

/*
 * Rough PP502x SoC peripheral window below 0x60000000 (RAZ/WI stub until decoded).
 * Stops spurious data aborts when firmware probes this band.
 */
constexpr u32 kSocPeriphBandBase = 0x50000000;
constexpr u32 kSocPeriphBandSize = 0x01000000;

/* PP502x: early SoC registers before the IRQ block (PROC_ID at 0x60000000, etc.). */
constexpr u32 kPp502xLoBase = 0x60000000;
constexpr u32 kPp502xLoSize = 0x00004000;

constexpr u32 kIrqBase = 0x60004000;
constexpr u32 kIrqSize = 0x00001000;

constexpr u32 kTimerBase = 0x60005000;
constexpr u32 kTimerSize = 0x00001000;

/* PP502x: device enable / I2C / ATA glue (0x600060xx) and COP_CTL at 0x60007004. */
constexpr u32 kPp502xDevBase = 0x60006000;
constexpr u32 kPp502xDevSize = 0x00002000;

/* 0x60008000..0x6000C000 : uncategorized PP502x (RAZ/WI). */
constexpr u32 kPp502xGapBase = 0x60008000;
constexpr u32 kPp502xGapSize = 0x00004000;

/* CACHE_CTL + friends (pp5020.h CACHE_CTL at 0x6000C000). */
constexpr u32 kPp502xCacheCtlBase = 0x6000C000;
constexpr u32 kPp502xCacheCtlSize = 0x00001000;

/* PP SoC GPIO block at 0x6000D000 (GPIO_BASE_ADDR in pp5020.h). */
constexpr u32 kPp502xSocGpioBase = 0x6000D000;
constexpr u32 kPp502xSocGpioSize = 0x00001000;

/* Remainder of 0x6000.... peripheral window until 0x61000000 (vectors @ 0x6000f100). */
constexpr u32 kPp502xGap2Base = 0x6000E000;
/* To 0x61000000 exclusive (covers INT_VECTOR_ENTRY @ 0x6000f100, etc.). */
constexpr u32 kPp502xGap2Size = 0x00FF2000;

/* Bridge uncached probes from 0x72...... and 0xC0...... toward IDE (RAZ/WI). */
constexpr u32 kMmioBridge720Base = 0x72000000;
constexpr u32 kMmioBridge720Size = 0x01000000;
constexpr u32 kMmioBridgeC0Base = 0xC0000000;
constexpr u32 kMmioBridgeC0Size = 0x03000000;
constexpr u32 kMmioBridgeCFBase = 0xCF000000;
constexpr u32 kMmioBridgeCFSize = 0x01000000;

/* 0x70000000 SoC window: GPIO sub-range + Hw700Stub catch-all to 0x71000000. */
constexpr u32 kHw700Base = 0x70000000;
constexpr u32 kHw700Size = 0x01000000;

constexpr u32 kGpioBase = 0x7000C000;
constexpr u32 kGpioSize = 0x00001000;

/* OF / PortalPlayer: registers still hit 0x71...... during init on some builds. */
constexpr u32 kPeriph71StubBase = 0x71000000;
constexpr u32 kPeriph71StubSize = 0x01000000;

constexpr u32 kIdeBase = 0xC3000000;
constexpr u32 kIdeSize = 0x00001000;

/*
 * PortalPlayer / PP502x high control region (cache maintenance MMIO, etc.).
 * Rockbox crt0 and system code probes this band; RAZ/WI until decoded.
 */
constexpr u32 kSocHighRegsBase = 0xF0000000;
constexpr u32 kSocHighRegsSize = 0x00100000;

} // namespace ipodemu
