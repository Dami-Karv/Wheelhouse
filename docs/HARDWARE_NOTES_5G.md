# Hardware Notes (5G Focus)

This document is a working notebook, not a finalized spec.

## CPU / SoC

- Target family for 5G-era devices is PP502x-class ARM-based hardware.
- Confirm exact CPU core behavior and exception semantics before implementing timing-sensitive features.

## MMIO Clues from Existing Code

From `references/ipodloader2/interrupts.c`:

- Primary interrupt controller block references include:
  - `0x60004024`, `0x60004028`
  - `0x60004124`, `0x60004128`
- Older generation references include `0xcf0010xx` (do not assume for 5G runtime).

## Input

From `references/rockbox/.../button-clickwheel.c`:

- Wheel logic is touch + rotational delta, not just discrete buttons.
- Internal behavior includes:
  - wraparound handling across wheel boundary
  - velocity smoothing
  - repeat timing

## LCD / Display

Model-specific LCD drivers vary across iPod generations.

Action items:

1. Identify the exact 5G LCD path in Rockbox target code.
2. Record pixel format, command/data protocol, and refresh semantics.
3. Validate menu rendering against real-device captures.

## Storage

- Boot + runtime behavior depends on expected partition/filesystem layout.
- Model your disk image path early because firmware boot flow often assumes specific partitioning.
